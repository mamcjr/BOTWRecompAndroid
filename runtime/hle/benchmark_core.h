// Pure, deterministic core helpers for the built-in benchmark harness.
// Included by runtime/hle/benchmark.c and tools/test_benchmark_core.c.
#pragma once

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BENCH_MAX_SCENES 16
#define BENCH_MAX_REPEATS 10

typedef struct {
    char name[32];
    float pos[3], time, yaw, pitch, pan_deg_per_s;
    int weather;
} BenchScene;

typedef struct {
    int repeats, warmup_s, calm_s, warmup_max_s, window_s;
    int target_fps;
    int thermal_max, thermal_wait_s;
    int dvfs_stable_s;
    double dvfs_stable_pct;
    bool screenshot;
    int nscenes;
    BenchScene scenes[BENCH_MAX_SCENES];
} BenchConfig;

typedef struct {
    double p50, p95, p99;
} BenchWinPct;

static inline int bench_parse_target_fps_str(const char *val, int default_fps) {
    if (!val) return default_fps;
    while (*val && isspace((unsigned char)*val)) val++;
    if (!*val) return default_fps;
    char buf[32];
    size_t len = 0;
    while (val[len] && !isspace((unsigned char)val[len]) && len + 1 < sizeof buf) {
        buf[len] = val[len];
        len++;
    }
    buf[len] = 0;
    for (const char *p = val + len; *p; p++) {
        if (!isspace((unsigned char)*p)) return default_fps;
    }
    if (!strcasecmp(buf, "uncapped")) return 0;
    char *end = NULL;
    errno = 0;
    long v = strtol(buf, &end, 10);
    if (errno || !end || *end) return default_fps;
    if (v == 0) return 0;
    if (v > 0 && v <= 300) return (int)v;
    return default_fps;
}

typedef struct {
    float (*rows)[5];
    float *sort_buf;
    int cap;
    _Atomic int count;
    pthread_mutex_t lock;
} BenchWinBuf;

static inline bool bench_win_init(BenchWinBuf *b, int initial_cap) {
    if (!b) return false;
    if (initial_cap < 128) initial_cap = 128;
    pthread_mutex_init(&b->lock, NULL);
    b->rows = malloc(sizeof(float[5]) * (size_t)initial_cap);
    b->sort_buf = malloc(sizeof(float) * (size_t)initial_cap);
    if (!b->rows || !b->sort_buf) {
        free(b->rows);
        free(b->sort_buf);
        b->rows = NULL;
        b->sort_buf = NULL;
        b->cap = 0;
        atomic_store_explicit(&b->count, 0, memory_order_relaxed);
        pthread_mutex_destroy(&b->lock);
        return false;
    }
    b->cap = initial_cap;
    atomic_store_explicit(&b->count, 0, memory_order_relaxed);
    return true;
}

static inline void bench_win_destroy(BenchWinBuf *b) {
    if (!b) return;
    pthread_mutex_lock(&b->lock);
    free(b->rows);
    free(b->sort_buf);
    b->rows = NULL;
    b->sort_buf = NULL;
    b->cap = 0;
    atomic_store_explicit(&b->count, 0, memory_order_relaxed);
    pthread_mutex_unlock(&b->lock);
    pthread_mutex_destroy(&b->lock);
}

static inline void bench_win_reset(BenchWinBuf *b) {
    if (!b) return;
    pthread_mutex_lock(&b->lock);
    atomic_store_explicit(&b->count, 0, memory_order_release);
    pthread_mutex_unlock(&b->lock);
}

static inline bool bench_win_push(BenchWinBuf *b, float period, float busy, float game, float render, float gpu) {
    if (!b) return false;
    pthread_mutex_lock(&b->lock);
    int n = atomic_load_explicit(&b->count, memory_order_relaxed);
    if (n >= b->cap) {
        int new_cap = b->cap > 0 ? b->cap * 2 : 4096;
        if (new_cap < n + 1) new_cap = n + 1024;
        float (*nr)[5] = realloc(b->rows, sizeof(float[5]) * (size_t)new_cap);
        if (!nr) {
            pthread_mutex_unlock(&b->lock);
            return false;
        }
        b->rows = nr;
        float *ns = realloc(b->sort_buf, sizeof(float) * (size_t)new_cap);
        if (!ns) {
            pthread_mutex_unlock(&b->lock);
            return false;
        }
        b->sort_buf = ns;
        b->cap = new_cap;
    }
    b->rows[n][0] = period;
    b->rows[n][1] = busy;
    b->rows[n][2] = game;
    b->rows[n][3] = render;
    b->rows[n][4] = gpu;
    atomic_store_explicit(&b->count, n + 1, memory_order_release);
    pthread_mutex_unlock(&b->lock);
    return true;
}

static inline int bench_cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static inline BenchWinPct bench_win_percentiles_ex(BenchWinBuf *b, int col, int *out_valid_n,
                                                   double *out_low1, double *out_low01);

static inline BenchWinPct bench_win_percentiles(BenchWinBuf *b, int col, int *out_valid_n) {
    return bench_win_percentiles_ex(b, col, out_valid_n, NULL, NULL);
}

static inline double bench_win_low_fps(const float *sorted, int n, double share) {
    if (!sorted || n <= 0 || share <= 0.0) return 0.0;
    int k = (int)ceil((double)n * share);
    if (k < 1) k = 1;
    if (k > n) k = n;
    double sum = 0.0;
    for (int i = 0; i < k; i++) sum += sorted[n - 1 - i];
    return sum > 0.0 ? 1000.0 * k / sum : 0.0;
}

static inline BenchWinPct bench_win_percentiles_ex(BenchWinBuf *b, int col, int *out_valid_n,
                                                   double *out_low1, double *out_low01) {
    if (out_valid_n) *out_valid_n = 0;
    if (out_low1) *out_low1 = 0.0;
    if (out_low01) *out_low01 = 0.0;
    if (!b || col < 0 || col >= 5) return (BenchWinPct){-1, -1, -1};
    pthread_mutex_lock(&b->lock);
    int tot = atomic_load_explicit(&b->count, memory_order_acquire);
    int n = 0;
    for (int i = 0; i < tot; i++) {
        if (b->rows[i][col] >= 0.0f) b->sort_buf[n++] = b->rows[i][col];
    }
    qsort(b->sort_buf, (size_t)n, sizeof *b->sort_buf, bench_cmp_float);
    BenchWinPct pct = n ? (BenchWinPct){
        b->sort_buf[(n - 1) * 50 / 100],
        b->sort_buf[(n - 1) * 95 / 100],
        b->sort_buf[(n - 1) * 99 / 100]
    } : (BenchWinPct){-1, -1, -1};
    if (out_low1) *out_low1 = bench_win_low_fps(b->sort_buf, n, 0.01);
    if (out_low01) *out_low01 = bench_win_low_fps(b->sort_buf, n, 0.001);
    pthread_mutex_unlock(&b->lock);
    if (out_valid_n) *out_valid_n = n;
    return pct;
}

static inline bool bench_str_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && !strcmp(s + ls - lf, suffix);
}

static inline void bench_count_spirv_dir(const char *dir, int *base_spv, int *fp16_spv, int *smeta) {
    if (base_spv) *base_spv = 0;
    if (fp16_spv) *fp16_spv = 0;
    if (smeta) *smeta = 0;
    if (!dir) return;
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        const char *nm = e->d_name;
        if (nm[0] == '.') continue;
        if (bench_str_ends_with(nm, ".fp16.spv")) {
            if (fp16_spv) (*fp16_spv)++;
        } else if (bench_str_ends_with(nm, ".spv")) {
            if (base_spv) (*base_spv)++;
        } else if (bench_str_ends_with(nm, ".smeta")) {
            if (smeta) (*smeta)++;
        }
    }
    closedir(d);
}

static inline void bench_classify_cache(bool no_spirv, bool no_pcache, int base_spv,
                                        uint64_t spirv_hits, uint64_t spirv_misses,
                                        size_t pcache_loaded_bytes,
                                        const char **out_spirv_state,
                                        const char **out_pcache_state,
                                        const char **out_combined) {
    const char *sp;
    if (no_spirv) {
        sp = "disabled";
    } else if (base_spv <= 0 || (spirv_hits == 0 && spirv_misses > 0) ||
               (spirv_misses > 0 && spirv_hits < spirv_misses)) {
        sp = "cold";
    } else if (spirv_misses == 0 || (spirv_hits >= 20 && spirv_misses * 50 <= spirv_hits + spirv_misses)) {
        sp = "warm";
    } else {
        sp = "partial";
    }
    const char *pc;
    if (no_pcache) pc = "disabled";
    else if (pcache_loaded_bytes >= 65536u) pc = "warm";
    else if (pcache_loaded_bytes > 0u) pc = "partial";
    else pc = "cold";

    const char *comb;
    if (!strcmp(sp, "warm") && !strcmp(pc, "warm")) comb = "warm";
    else if (!strcmp(sp, "cold") || !strcmp(sp, "disabled") || !strcmp(pc, "cold") || !strcmp(pc, "disabled")) comb = "cold";
    else comb = "partial";

    if (out_spirv_state) *out_spirv_state = sp;
    if (out_pcache_state) *out_pcache_state = pc;
    if (out_combined) *out_combined = comb;
}

typedef struct {
    int samples, valid_samples;
    bool usb_confounded;
    double watts_sum;
} BenchPowerAccum;

static inline void bench_power_accum_init(BenchPowerAccum *a) {
    if (a) *a = (BenchPowerAccum){0};
}

static inline void bench_power_accum_sample(BenchPowerAccum *a, int plugged, float watts) {
    if (!a) return;
    a->samples++;
    if (plugged > 0) {
        a->usb_confounded = true;
        return;
    }
    if (plugged == 0 && isfinite(watts) && watts >= 0.0f) {
        a->valid_samples++;
        a->watts_sum += (double)watts;
    }
}

static inline void bench_power_accum_finish(const BenchPowerAccum *a, double duration_s, int frames,
                                            double *out_mean_watts, double *out_energy_j, double *out_mj_per_frame) {
    double mw = NAN, ej = NAN, mpf = NAN;
    if (a && !a->usb_confounded && a->valid_samples > 0) {
        mw = a->watts_sum / (double)a->valid_samples;
        if (duration_s > 0.0) {
            ej = mw * duration_s;
            if (frames > 0) mpf = 1000.0 * ej / (double)frames;
        }
    }
    if (out_mean_watts) *out_mean_watts = mw;
    if (out_energy_j) *out_energy_j = ej;
    if (out_mj_per_frame) *out_mj_per_frame = mpf;
}

typedef struct {
    int stable_s;
    double stable_pct;
    double cur_start_s, cur_sum_ms;
    int cur_n;
    double prev_mean_ms;
    bool has_prev;
    double stable_elapsed_s;
    bool stable;
} BenchDvfsWarmup;

static inline void bench_dvfs_warmup_init(BenchDvfsWarmup *d, int stable_s, double stable_pct) {
    if (!d) return;
    *d = (BenchDvfsWarmup){
        .stable_s = stable_s > 0 ? stable_s : 0,
        .stable_pct = stable_pct > 0.0 ? stable_pct : 3.0,
        .stable = stable_s <= 0,
    };
}

static inline void bench_dvfs_warmup_frame(BenchDvfsWarmup *d, double elapsed_s, double period_ms) {
    if (!d || d->stable_s <= 0 || d->stable) return;
    if (!(period_ms > 0.0 && period_ms < 200.0)) return;
    if (d->cur_n == 0) d->cur_start_s = elapsed_s;
    d->cur_sum_ms += period_ms;
    d->cur_n++;
    double span = elapsed_s - d->cur_start_s;
    if (span >= 5.0 && d->cur_n >= 10) {
        double mean = d->cur_sum_ms / (double)d->cur_n;
        if (d->has_prev && d->prev_mean_ms > 0.0) {
            double pct = fabs(mean - d->prev_mean_ms) / d->prev_mean_ms * 100.0;
            if (pct <= d->stable_pct) d->stable_elapsed_s += span;
            else d->stable_elapsed_s = 0.0;
            if (d->stable_elapsed_s + 5.0 >= (double)d->stable_s) d->stable = true;
        }
        d->prev_mean_ms = mean;
        d->has_prev = true;
        d->cur_start_s = elapsed_s;
        d->cur_sum_ms = 0.0;
        d->cur_n = 0;
    }
}

typedef struct {
    bool ok;
    char status[32];
    char step[24];
    char why[120];
} BenchValidity;

static inline BenchValidity bench_eval_window_validity(
        bool display_timing_on, double hz_start, double hz_end, int refresh_change_count,
        double refresh_min, double refresh_max, double feedback_coverage_pct, int dropped_presents,
        bool angles_ok, float pos_y, float scene_y, double y_tol,
        double moved, double move_tol, float pan_deg_per_s, double cam_err,
        double static_cam_tol, double pan_cam_tol, double time_drift, double time_tol,
        bool world_ok, bool weather_ok) {
    BenchValidity v = {0};
    if (!angles_ok) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "check");
        snprintf(v.why, sizeof v.why, "the camera can't be read");
        return v;
    }
    if (fabs((double)pos_y - (double)scene_y) > y_tol) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "position");
        snprintf(v.why, sizeof v.why, "Link at height %.2f at the window's end, the scene's %.2f (tolerance %.1f): fell, swimming or on something?",
                 pos_y, scene_y, y_tol);
        return v;
    }
    if (moved > move_tol) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "check");
        snprintf(v.why, sizeof v.why, "Link moved in the window");
        return v;
    }
    if (pan_deg_per_s == 0.0f ? (cam_err > static_cam_tol) : (cam_err > pan_cam_tol)) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "check");
        snprintf(v.why, sizeof v.why, pan_deg_per_s == 0.0f ? "the camera drifted in the window" : "camera pan drifted in the window");
        return v;
    }
    if (time_drift > time_tol) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "check");
        snprintf(v.why, sizeof v.why, "the time of day didn't hold");
        return v;
    }
    if (!world_ok || !weather_ok) {
        snprintf(v.status, sizeof v.status, "harness_error");
        snprintf(v.step, sizeof v.step, "check");
        snprintf(v.why, sizeof v.why, "the weather didn't hold");
        return v;
    }
    bool refresh_changed = refresh_change_count > 0 ||
                           (hz_start > 0.0 && hz_end > 0.0 && fabs(hz_end - hz_start) >= 1.5) ||
                           (isfinite(refresh_min) && isfinite(refresh_max) && (refresh_max - refresh_min) >= 1.5);
    if (refresh_changed) {
        snprintf(v.status, sizeof v.status, "invalid_refresh_change");
        snprintf(v.step, sizeof v.step, "refresh");
        snprintf(v.why, sizeof v.why, "display refresh changed during window (%.1f -> %.1f Hz, min %.1f max %.1f, %d changes)",
                 hz_start, hz_end, refresh_min, refresh_max, refresh_change_count);
        return v;
    }
    if (display_timing_on && feedback_coverage_pct < 95.0) {
        snprintf(v.status, sizeof v.status, "low_feedback_coverage");
        snprintf(v.step, sizeof v.step, "presentation");
        snprintf(v.why, sizeof v.why, "presentation feedback coverage %.1f%% < 95.0%% (%d dropped presents)",
                 feedback_coverage_pct, dropped_presents);
        return v;
    }
    v.ok = true;
    snprintf(v.status, sizeof v.status, "ok");
    return v;
}

static inline bool bench_parse_scenes_buf(const char *buf, BenchConfig *cfg, char *err, size_t nerr) {
    if (!buf || !cfg) {
        if (err && nerr) snprintf(err, nerr, "empty scene config");
        return false;
    }
    *cfg = (BenchConfig){
        .repeats = 1,
        .warmup_s = 25,
        .calm_s = 20,
        .warmup_max_s = 180,
        .window_s = 45,
        .target_fps = -1,
        .thermal_max = -1,
        .thermal_wait_s = 300,
        .dvfs_stable_s = 0,
        .dvfs_stable_pct = 3.0,
        .screenshot = false,
    };
    int format = 0, have = 0;
    enum { HAVE_NAME = 1, HAVE_POS = 2, HAVE_TIME = 4, HAVE_WEATHER = 8, HAVE_YAW = 16, HAVE_PITCH = 32, HAVE_ALL = 63 };
    BenchScene *s = NULL;
    bool ok = true;
    const char *cur = buf;
    for (int n = 1; ok && *cur; n++) {
        const char *nl = strchr(cur, '\n');
        size_t len = nl ? (size_t)(nl - cur) : strlen(cur);
        char line[256];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, cur, len);
        line[len] = 0;
        cur = nl ? nl + 1 : cur + len;

        char *c = strchr(line, '#');
        if (c) *c = 0;
        char key[32], val[128];
        val[0] = 0;
        if (sscanf(line, " [%31[a-z]]", key) == 1 && !strcmp(key, "scene")) {
            if (s && have != HAVE_ALL) {
                snprintf(err, nerr, "scene %s: a key is missing (line %d)", s->name, n);
                ok = false;
                break;
            }
            if (cfg->nscenes == BENCH_MAX_SCENES) {
                snprintf(err, nerr, "more than %d scenes", BENCH_MAX_SCENES);
                ok = false;
                break;
            }
            s = &cfg->scenes[cfg->nscenes++];
            memset(s, 0, sizeof *s);
            have = 0;
            continue;
        }
        if (sscanf(line, " %31[a-z_0-9] = %127[^\r\n]", key, val) != 2) {
            char blank[2];
            if (sscanf(line, " %1s", blank) == 1) {
                snprintf(err, nerr, "line %d: not key = value", n);
                ok = false;
            }
            continue;
        }
        for (size_t e = strlen(val); e && (val[e - 1] == ' ' || val[e - 1] == '\t'); e--) val[e - 1] = 0;
        if (!s) {
            if (!strcmp(key, "format")) format = atoi(val);
            else if (!strcmp(key, "target_fps")) {
                if (!strcmp(val, "30") || !strcmp(val, "40") || !strcmp(val, "60") || !strcmp(val, "120") || !strcmp(val, "0"))
                    cfg->target_fps = atoi(val);
                else if (!strcasecmp(val, "uncapped")) cfg->target_fps = 0;
                else {
                    snprintf(err, nerr, "line %d: target_fps must be 0, 30, 40, 60 or 120", n);
                    ok = false;
                }
            }
            else if (!strcmp(key, "repeats")) cfg->repeats = atoi(val);
            else if (!strcmp(key, "warmup_s")) cfg->warmup_s = atoi(val);
            else if (!strcmp(key, "calm_s")) cfg->calm_s = atoi(val);
            else if (!strcmp(key, "warmup_max_s")) cfg->warmup_max_s = atoi(val);
            else if (!strcmp(key, "window_s")) cfg->window_s = atoi(val);
            else if (!strcmp(key, "dvfs_stable_s")) cfg->dvfs_stable_s = atoi(val);
            else if (!strcmp(key, "dvfs_stable_pct")) cfg->dvfs_stable_pct = atof(val);
            else if (!strcmp(key, "screenshot")) cfg->screenshot = atoi(val) != 0;
            else if (!strcmp(key, "thermal_max") || !strcmp(key, "thermal_wait_s")) {
                char *end;
                errno = 0;
                long value = strtol(val, &end, 10);
                if (errno || *end || value < -1 || value > 3600) {
                    snprintf(err, nerr, "line %d: bad %s", n, key);
                    ok = false;
                } else if (!strcmp(key, "thermal_max")) cfg->thermal_max = (int)value;
                else cfg->thermal_wait_s = (int)value;
            } else {
                snprintf(err, nerr, "line %d: unknown key %s", n, key);
                ok = false;
            }
            continue;
        }
        if (!strcmp(key, "name")) {
            ok = sscanf(val, "%31[A-Za-z0-9_-]", s->name) == 1 && !strcmp(s->name, val);
            have |= HAVE_NAME;
        } else if (!strcmp(key, "pos")) {
            ok = sscanf(val, "%f %f %f", &s->pos[0], &s->pos[1], &s->pos[2]) == 3 &&
                 isfinite(s->pos[0]) && isfinite(s->pos[1]) && isfinite(s->pos[2]);
            have |= HAVE_POS;
        } else if (!strcmp(key, "time")) {
            s->time = (float)atof(val);
            ok = s->time >= 0 && s->time < 360;
            have |= HAVE_TIME;
        } else if (!strcmp(key, "weather")) {
            s->weather = atoi(val);
            ok = s->weather >= 0 && s->weather < 9;
            have |= HAVE_WEATHER;
        } else if (!strcmp(key, "yaw")) {
            s->yaw = (float)atof(val);
            ok = fabsf(s->yaw) <= 360;
            have |= HAVE_YAW;
        } else if (!strcmp(key, "pitch")) {
            s->pitch = (float)atof(val);
            ok = fabsf(s->pitch) <= 360;
            have |= HAVE_PITCH;
        } else if (!strcmp(key, "pan_deg_per_s")) {
            char *end = NULL;
            errno = 0;
            double v = strtod(val, &end);
            s->pan_deg_per_s = (float)v;
            ok = !errno && *val && end && !*end && isfinite(s->pan_deg_per_s) && fabsf(s->pan_deg_per_s) <= 180.0f;
        } else {
            ok = false;
        }
        if (!ok && err && nerr) snprintf(err, nerr, "line %d: bad %s", n, key);
    }
    if (!ok) return false;
    if (format != 1) {
        if (err && nerr) snprintf(err, nerr, "format %d: only format = 1 is known", format);
        return false;
    }
    if (!cfg->nscenes || have != HAVE_ALL) {
        if (err && nerr) snprintf(err, nerr, "no scenes, or the last one has a key missing");
        return false;
    }
    if (cfg->repeats < 1 || cfg->repeats > BENCH_MAX_REPEATS || cfg->warmup_s < 0 || cfg->warmup_s > 600 ||
        cfg->calm_s < 0 || cfg->calm_s > 600 || cfg->warmup_max_s < cfg->warmup_s ||
        cfg->warmup_max_s > 1800 || cfg->window_s < 5 || cfg->window_s > 600) {
        if (err && nerr)
            snprintf(err, nerr, "repeats 1-%d, warmup_s and calm_s 0-600, warmup_max_s up to 1800 and not under warmup_s, window_s 5-600",
                     BENCH_MAX_REPEATS);
        return false;
    }
    if (cfg->thermal_max < -1 || cfg->thermal_max > 6 || cfg->thermal_wait_s < 1 || cfg->thermal_wait_s > 3600) {
        if (err && nerr) snprintf(err, nerr, "thermal_max -1 (disabled) or 0-6; thermal_wait_s 1-3600");
        return false;
    }
    if (cfg->dvfs_stable_s < 0 || cfg->dvfs_stable_s > 300 || !isfinite(cfg->dvfs_stable_pct) ||
        cfg->dvfs_stable_pct <= 0.0 || cfg->dvfs_stable_pct > 50.0) {
        if (err && nerr) snprintf(err, nerr, "dvfs_stable_s 0-300, dvfs_stable_pct (0, 50]");
        return false;
    }
    return true;
}

typedef struct {
    bool contaminated;
    int count;
    char entries[16][64];
} BenchEnvDiag;

static inline void bench_collect_env_diag(bool log_file_on, BenchEnvDiag *out) {
    if (!out) return;
    *out = (BenchEnvDiag){0};
    static const struct { const char *name; bool any_nonempty; } vars[] = {
        {"LARECOMP_VK_PROF", false},
        {"LARECOMP_MALI_DIAG", false},
        {"LARECOMP_MALI_TILE_SPLIT", false},
        {"LARECOMP_GPUPROF_AT", true},
        {"LARECOMP_PASS_RING", false},
        {"LARECOMP_LOG_POWER", false},
        {"LARECOMP_VK_VALIDATION", false},
        {"LARECOMP_VK_TRACE", false},
        {"LARECOMP_VK_NO_SPIRV_CACHE", false},
        {"LARECOMP_VK_NO_PIPELINE_CACHE", false},
        {"LARECOMP_NO_ADPF", false},
        {"LARECOMP_CPU_AFFINITY", true},
        {"LARECOMP_MALI_X925_SOLO", false},
        {"LARECOMP_MALI_40FPS_PACER", true},
        {"LARECOMP_VK_PRESENT", true},
    };
    for (size_t i = 0; i < sizeof vars / sizeof vars[0] && out->count < 16; i++) {
        const char *v = getenv(vars[i].name);
        if (!v || !*v) continue;
        if (!vars[i].any_nonempty && !strcmp(v, "0")) continue;
        snprintf(out->entries[out->count++], 64, "%s=%s", vars[i].name, v);
    }
    if (log_file_on && out->count < 16) {
        snprintf(out->entries[out->count++], 64, "settings.log_file=1");
    }
    out->contaminated = out->count > 0;
}
