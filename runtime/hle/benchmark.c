// The built-in benchmark, Android and game version 1.9.0 only. LARECOMP_BENCHMARK=<scene file>: each scene runs from a
// scratch copy of the player's save (position, time, Blood Moon and hearts edited in the copy, then a reboot in place and
// the game's own load), holds its time and weather, turns the camera to its angles with the stick, warms up, measures,
// and <scene file>.out/ gets report.json, report.csv and frames.csv. Without the variable none of this runs.
// tools/benchmark-scenes.txt is a set to start from.
//
// The scene file:
//   format = 1
//   repeats = 3
//   target_fps = 30     (optional, 0, 30, 40, 60 or 120)
//   warmup_s = 25       (at least; default 25 s for unrooted DVFS settle)
//   calm_s = 20         (and until this long without a shader compile or a draw skipped for one: past the load's burst,
//                       whose gaps were up to 12 s; later ones come by ones and twos, a minute or more apart...)
//   warmup_max_s = 180  (... or this long, whichever comes first)
//   window_s = 45
//   [scene]
//   name = plateau
//   pos = -1038 251 1815
//   time = 180
//   weather = 0
//   yaw = 40
//   pitch = 0
#include <errno.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include "../benchmark_perf.h"
#include "../hle.h"
#include "../framepace.h"
#include "../rt.h"
#include "../settings.h"
#include "benchmark_core.h"
#if defined(__has_include)
#if __has_include("benchmark_commit.h")
#include "benchmark_commit.h"
#endif
#endif
#ifndef BENCHMARK_COMMIT
#define BENCHMARK_COMMIT "unknown"
#endif
#ifndef MW_TRANSLATOR_ID
#define MW_TRANSLATOR_ID "unknown"
#endif
#ifndef LARECOMP_BUILD_TYPE
#ifdef NDEBUG
#define LARECOMP_BUILD_TYPE "Release"
#else
#define LARECOMP_BUILD_TYPE "Debug"
#endif
#endif

#define GA(a) ((uint64_t)(a) - 0x7000000000ull + GUEST_LO)
#define RD8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define RD64(a) (*(volatile uint64_t *)(uintptr_t)(a))
#define RDF(a) (*(volatile float *)(uintptr_t)(a))

// 1.9.0's globals and fields, found on the device (step 11a)
#define WORLD_MGR 0x7001e57580ull     // ksys::world::Manager
#define W_WEATHER 0x7d1               // mWeatherType (with the timer and the flags beside it, setWeatherType's writes)
#define W_WEATHER_TIMER 0x794
#define W_WEATHER_7D5 0x7d5
#define W_WEATHER_DEMO 0x7d6
#define W_MAIN_FIELD 0x7d9
#define W_MGRS 0x5c0                  // its sub-managers: {u32 n, cap; ptr *}, the first is the TimeMgr
#define TM_TIME 0xb8                  // mTime, 0..360; mNewTime (-1: none) and mTimeStep after it
#define TM_NEW_TIME 0xc0
#define TM_STEP 0xc4
#define PLAYER_INFO 0x7001e13ed0ull   // uking::act::PlayerInfo
#define PI_POS 0x88
#define CAMERA_MGR 0x7001e39d10ull    // its look-at camera: +0x28+0xd0 an index at +0xc, pointers from +0x10
#define CAM_POS 0x38
#define CAM_AT 0x44

// Flags in game_data.sav: a 12-byte header, then pairs of crc32(name) and value
#define H_POS 0xa40ba103u   // PlayerSavePos (three pairs)
#define H_TIME 0x9c79a188u  // WM_Time
#define H_BTIMER 0x4234e199u  // WM_BloodyMoonTimer
#define H_BDAY 0xcda06bceu    // WM_BloodyDay
#define H_HART 0xbe9bc993u    // CurrentHart
#define H_MAXHART 0x2906f327u // MaxHartValue
#define H_PARAGLIDER 0xfe4d1501u  // IsGet_PlayerStole2

#define TIMEOUT_LOAD_S 240
#define TIMEOUT_ARRIVE_S 15
#define TIMEOUT_CAMERA_S 30      // (counted in the world, not in an event or a load)
#define TIMEOUT_EVENT_S 30
#define SETTLE_S 3             // after the load, before the stick: the camera finishes its own move
#define ARRIVE_TOLERANCE 1.0   // units in X and Z (the probe's error: 0.02)
#define MOVE_TOLERANCE 3.0     // in the window: Link stands still
#define Y_TOLERANCE 2.0        // units: Link at the scene's height (on the ground: not fallen, swimming or on a roof)
#define CAM_TOLERANCE 0.5      // degrees, the stick stops there
#define TIME_TOLERANCE 0.5     // of the time (0..360) before the warm-up: the game took the scene's
#define CAM_DRIFT 2.0          // degrees, the window's end against the target
#define PAN_CAM_DRIFT 5.0      // degrees, panning yaw/pitch tolerance at window end
#define TIME_DRIFT 0.01        // of the held time, at the window's end
static int target_fps = 30;

static int bench_target_fps(void) {
    const char *e = getenv("LARECOMP_TARGET_FPS");
    if (!e || !*e) e = getenv("LARECOMP_FPS");
    return bench_parse_target_fps_str(e, target_fps);
}

bool g_benchmark;

typedef BenchScene Scene;
typedef BenchWinPct Pct;
typedef struct { float batt_temp, batt_pct, watts, soc_temp, headroom; int thermal, plugged, ncluster; uint32_t cluster_mhz[8]; float cpu_pct; uint32_t rss_mb, avail_mb, anon_huge_mb; } Power;
typedef struct {
    int scene, repeat;
    bool ok, warmup_dvfs_stable, usb_confounded;
    char status_str[32], step[24], why[120], screenshot[96];
    double load_s, camera_s, warmup_s, fps, low1, low01, hz_start, hz_end, cam_err, moved;
    double y_settle, y_start, y_end;  // Link's height after the settle, at the window's start and end
    double mean_watts, energy_j, mj_per_frame;
    int power_samples, power_valid_samples;
    Pct frame, gpu, cpu, game, render;
    BenchStats trace;
    double cooling_s;
    int thermal_before, thermal_after;
    int frames, over50, over_1_5x, over_2x;
    float window_cpu_pct;
    uint64_t skipped, compiles, skipped_building;
    Power start, end;
} Result;

static BenchConfig cfg;
static double cooling_s;
static uint64_t cool_poll;
static int thermal_before = -1, thermal_after = -1;
static char out_dir[1024], source[1024];
static Result results[BENCH_MAX_SCENES * BENCH_MAX_REPEATS];
static int nresults;
static int cur_scene, cur_repeat;
static const char *cur_step = "start";

static BenchWinBuf win_buf;
static atomic_bool win_on;
static atomic_bool win_arm;
static uint64_t win_ticks0, win_ticks_ns0;
static bool win_ticks_ok;

static atomic_bool g_suppress_autosave;
bool benchmark_suppress_autosave(void) { return atomic_load_explicit(&g_suppress_autosave, memory_order_acquire); }

// Post-window one-shot screenshot coordination between presenting thread and vk-render thread.
static pthread_mutex_t bench_shot_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int bench_shot_state;  // 0=idle, 1=armed, 2=taken, 3=done
static uint32_t bench_shot_gen;
static uint32_t bench_shot_taken_gen;
static bool bench_shot_ok;
static char bench_shot_path[1200];
static char bench_shot_name[96];

bool benchmark_take_shot_path(char *dst, size_t cap) {
    if (atomic_load_explicit(&bench_shot_state, memory_order_acquire) != 1) return false;
    pthread_mutex_lock(&bench_shot_lock);
    bool take = false;
    if (atomic_load_explicit(&bench_shot_state, memory_order_relaxed) == 1 && bench_shot_path[0]) {
        snprintf(dst, cap, "%s", bench_shot_path);
        bench_shot_taken_gen = bench_shot_gen;
        atomic_store_explicit(&bench_shot_state, 2, memory_order_release);
        take = true;
    }
    pthread_mutex_unlock(&bench_shot_lock);
    return take;
}

void benchmark_shot_done(bool ok) {
    pthread_mutex_lock(&bench_shot_lock);
    if (atomic_load_explicit(&bench_shot_state, memory_order_relaxed) == 2 &&
        bench_shot_taken_gen == bench_shot_gen) {
        bench_shot_ok = ok;
        atomic_store_explicit(&bench_shot_state, 3, memory_order_release);
    }
    pthread_mutex_unlock(&bench_shot_lock);
}

static void bench_shot_reset(void) {
    pthread_mutex_lock(&bench_shot_lock);
    bench_shot_ok = false;
    bench_shot_path[0] = 0;
    bench_shot_name[0] = 0;
    atomic_store_explicit(&bench_shot_state, 0, memory_order_release);
    pthread_mutex_unlock(&bench_shot_lock);
}

// Passport cache snapshot: populated once Vulkan is ready and finalized at the first window start.
typedef struct {
    bool finalized;
    Power power;
    int spirv_base, spirv_fp16, spirv_smeta;
    uint64_t spirv_hits, spirv_misses;
    long pipeline_bytes;
    size_t pipeline_loaded_bytes;
    char pipeline_file[128];
    const char *spirv_state;
    const char *pcache_state;
    const char *combined_state;
} CachePassport;
static CachePassport g_cache_passport = {.spirv_state = "unknown", .pcache_state = "unknown", .combined_state = "unknown"};

static void read_power_full(Power *p);

static void refresh_cache_passport(bool finalize) {
    if (g_cache_passport.finalized) return;
    read_power_full(&g_cache_passport.power);
    bool got_pack_counts = false;
#if defined(__ANDROID__) && defined(__ELF__)
    extern bool vk_shader_pack_counts(int *out_spv, int *out_fp16, int *out_smeta) __attribute__((weak));
    if (vk_shader_pack_counts)
        got_pack_counts = vk_shader_pack_counts(&g_cache_passport.spirv_base, &g_cache_passport.spirv_fp16,
                                                &g_cache_passport.spirv_smeta);
#endif
    if (!got_pack_counts)
        bench_count_spirv_dir("cache/spirv", &g_cache_passport.spirv_base,
                              &g_cache_passport.spirv_fp16, &g_cache_passport.spirv_smeta);
    extern uint64_t vk_spirv_misses(void);
    g_cache_passport.spirv_misses = vk_spirv_misses();
#ifdef __ELF__
    extern uint64_t vk_spirv_hits(void) __attribute__((weak));
    extern size_t vk_pipeline_cache_loaded_bytes(void) __attribute__((weak));
    g_cache_passport.spirv_hits = vk_spirv_hits ? vk_spirv_hits() : 0;
    g_cache_passport.pipeline_loaded_bytes = vk_pipeline_cache_loaded_bytes ? vk_pipeline_cache_loaded_bytes() : 0;
#else
    g_cache_passport.spirv_hits = 0;
    g_cache_passport.pipeline_loaded_bytes = 0;
#endif
    const char *pf = "cache/vk_pipelines.bin";
#ifdef __ANDROID__
    extern const char *vk_pipeline_cache_file(void);
    const char *apf = vk_pipeline_cache_file();
    if (apf && *apf) pf = apf;
#endif
    const char *slash = strrchr(pf, '/');
    snprintf(g_cache_passport.pipeline_file, sizeof g_cache_passport.pipeline_file, "%s", slash ? slash + 1 : pf);
    struct stat sb;
    g_cache_passport.pipeline_bytes = stat(pf, &sb) ? 0 : (long)sb.st_size;
    bool no_spirv = getenv("LARECOMP_VK_NO_SPIRV_CACHE") != NULL;
    bool no_pcache = getenv("LARECOMP_VK_NO_PIPELINE_CACHE") != NULL;
    bench_classify_cache(no_spirv, no_pcache, g_cache_passport.spirv_base,
                         g_cache_passport.spirv_hits, g_cache_passport.spirv_misses,
                         g_cache_passport.pipeline_loaded_bytes,
                         &g_cache_passport.spirv_state, &g_cache_passport.pcache_state,
                         &g_cache_passport.combined_state);
    if (finalize) g_cache_passport.finalized = true;
}

// ------------------------------------------------------------------ the report
static double median(double *v, int n) {
    for (int i = 1; i < n; i++) {
        double x = v[i];
        int j = i;
        for (; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    return n ? (n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2) : 0;
}

static void json_str(FILE *f, const char *key, const char *v, const char *end) {
    fprintf(f, "\"%s\":\"", key);
    for (; v && *v; v++) {
        if (*v == '"' || *v == '\\') fputc('\\', f);
        if ((unsigned char)*v >= 0x20) fputc(*v, f);
    }
    fprintf(f, "\"%s", end);
}

static void json_num_or_null(FILE *f, const char *key, double v, const char *fmt, const char *end) {
    fprintf(f, "\"%s\":", key);
    if (isfinite(v)) fprintf(f, fmt, v);
    else fputs("null", f);
    fputs(end, f);
}

static void read_power(Power *p) {
    PlatDeviceStats s;
    plat_device_stats(&s);
    *p = (Power){.batt_temp = s.batt_temp_c, .batt_pct = s.batt_pct, .watts = s.watts, .soc_temp = s.soc_temp_c,
                 .headroom = s.headroom, .thermal = s.thermal, .plugged = s.plugged, .ncluster = s.ncluster,
                 .cpu_pct = s.cpu_pct, .rss_mb = s.rss_mb, .avail_mb = s.avail_mb, .anon_huge_mb = s.anon_huge_mb};
    for (int i = 0; i < s.ncluster && i < 8; i++) p->cluster_mhz[i] = s.cluster_mhz[i];
}

static void read_power_full(Power *p) {
    read_power(p);
    p->anon_huge_mb = plat_proc_anon_huge_mb();
}

static void json_power(FILE *f, const char *key, const Power *p, const char *end) {
    fprintf(f, "\"%s\":{\"battery_c\":%.1f,\"battery_pct\":%.0f,\"watts\":%.2f,\"soc_c\":%.1f,\"thermal\":%d,\"headroom\":%.2f,\"plugged\":%d,"
               "\"rss_mb\":%u,\"avail_mb\":%u,\"anon_huge_mb\":%u,\"cpu_pct\":%.1f,\"cluster_mhz\":[",
            key, p->batt_temp, p->batt_pct, p->watts, p->soc_temp, p->thermal, p->headroom, p->plugged,
            p->rss_mb, p->avail_mb, p->anon_huge_mb, p->cpu_pct);
    for (int i = 0; i < p->ncluster && i < 8; i++) fprintf(f, "%s%u", i ? "," : "", p->cluster_mhz[i]);
    fprintf(f, "]}%s", end);
}

static void json_pct(FILE *f, const char *key, const Pct *p) {
    fprintf(f, "\"%s\":{\"p50\":%.3f,\"p95\":%.3f,\"p99\":%.3f},", key, p->p50, p->p95, p->p99);
}

static const char *prop(const char *name) {
    static char v[8][PROP_VALUE_MAX];
    static int i;
    char *s = v[i++ & 7];
    s[0] = 0;
    __system_property_get(name, s);
    return s;
}

static const char *bench_build_type(void) {
#ifdef LARECOMP_BUILD_TYPE_IS_DEBUG
    return LARECOMP_BUILD_TYPE_IS_DEBUG ? "Debug" : "Release";
#elif defined(NDEBUG)
    return "Release";
#else
    return "Debug";
#endif
}

// What ran: no serial numbers, no build fingerprint
static void json_passport(FILE *f) {
    extern const char *vk_gpu_desc(void), *vk_driver_desc(void), *launcher_app_version(void);
    if (!g_cache_passport.finalized) refresh_cache_passport(false);
    BenchEnvDiag env_diag;
    bench_collect_env_diag(g_settings.log_file, &env_diag);

    fprintf(f, "\"passport\":{");
    json_str(f, "gpu", vk_gpu_desc(), ",");
    json_str(f, "driver", vk_driver_desc(), ",");
    json_str(f, "android", prop("ro.build.version.release"), ",");
    json_str(f, "android_api", prop("ro.build.version.sdk"), ",");
    json_str(f, "model", prop("ro.product.model"), ",");
    json_str(f, "soc", prop("ro.soc.model"), ",");
    json_str(f, "apk", launcher_app_version(), ",");
    json_str(f, "build_type", bench_build_type(), ",");
    json_str(f, "commit", BENCHMARK_COMMIT, ",");
    json_str(f, "translator_id", MW_TRANSLATOR_ID, ",");
    json_str(f, "game_version", "1.9.0", ",");
    json_str(f, "game_code", native_on() ? "native" : "recompiled", ",");
    fprintf(f, "\"settings\":{\"fps_mode\":%d,\"res_mode\":%d,\"upscaler\":%d,\"out_lines\":%d,\"antialias\":%d,\"aspect\":%d,"
               "\"sync_lag\":%d,\"event_fps_unlock\":%d,\"touch_controls\":%d,\"show_fps\":%d,"
#ifdef LARECOMP_HAS_LATE_LATCH_SETTING
               "\"hdr_mode\":%d,\"hdr_paper_white\":%d,\"hdr_paper_white_auto\":%d,\"hdr_peak_nits\":%d,"
               "\"no_game_fxaa\":%d,\"sgsr_edge_aa\":%d,\"sgsr_sharpness\":%d,\"aniso_override\":%d,"
               "\"shadow_scale\":%d,\"ssao_res\":%d,\"lod_bias_ultra\":%d,\"audio_channels\":%d,\"late_input_latch\":%d,"
#endif
               "\"shadows\":%d,\"motion\":%d,\"thermal_cap\":%d,\"frame_generation\":%d,"
               "\"present_fifo\":%d,\"dyn_render\":%d,\"gpu_heap\":%d,\"inplace_reads\":%d,\"turnip_lrz\":%d,"
               "\"low_ram\":%d,\"shader_int32\":%d,\"pipe_prewarm\":%d,\"heap_file\":%d,\"log_file\":%d,",
            g_settings.fps_mode, g_settings.res_mode, g_settings.upscaler, g_settings.out_lines, g_settings.antialias, g_settings.aspect,
            g_settings.sync_lag, g_settings.event_fps_unlock, g_settings.touch_controls, g_settings.show_fps,
#ifdef LARECOMP_HAS_LATE_LATCH_SETTING
            g_settings.hdr_mode, g_settings.hdr_paper_white, g_settings.hdr_paper_white_auto, g_settings.hdr_peak_nits,
            g_settings.no_game_fxaa, g_settings.sgsr_edge_aa, g_settings.sgsr_sharpness, g_settings.aniso_override,
            g_settings.shadow_scale, g_settings.ssao_res, g_settings.lod_bias_ultra, g_settings.audio_channels, g_settings.late_input_latch,
#endif
            g_settings.shadows, g_settings.motion, g_settings.thermal_cap, g_settings.lsfg,
            g_settings.present_fifo, g_settings.dyn_render, g_settings.gpu_heap, g_settings.inplace_reads, g_settings.turnip_lrz,
            g_settings.low_ram, g_settings.shader_int32, g_settings.pipe_prewarm, g_settings.heap_file, g_settings.log_file);
    json_str(f, "driver_env", g_settings.driver_env, "},");
    json_str(f, "shader_cache_at_start", g_cache_passport.combined_state, ",");
    json_str(f, "spirv_cache_state", g_cache_passport.spirv_state, ",");
    json_str(f, "pipeline_cache_state", g_cache_passport.pcache_state, ",");
    fprintf(f, "\"cache\":{\"spirv_files\":%d,\"spirv_fp16_files\":%d,\"spirv_smeta_files\":%d,"
               "\"spirv_hits_before_window\":%llu,\"spirv_misses_before_window\":%llu,",
            g_cache_passport.spirv_base, g_cache_passport.spirv_fp16, g_cache_passport.spirv_smeta,
            (unsigned long long)g_cache_passport.spirv_hits, (unsigned long long)g_cache_passport.spirv_misses);
    json_str(f, "pipeline_file", g_cache_passport.pipeline_file, ",");
    fprintf(f, "\"pipeline_bytes\":%ld,\"pipeline_loaded_bytes\":%zu},",
            g_cache_passport.pipeline_bytes, g_cache_passport.pipeline_loaded_bytes);
    fprintf(f, "\"env_diag\":{\"contaminated\":%s,\"active\":[", env_diag.contaminated ? "true" : "false");
    for (int i = 0; i < env_diag.count; i++) {
        if (i) fputc(',', f);
        fputc('"', f);
        for (const char *p = env_diag.entries[i]; *p; p++) {
            if (*p == '"' || *p == '\\') fputc('\\', f);
            if ((unsigned char)*p >= 0x20) fputc(*p, f);
        }
        fputc('"', f);
    }
    fprintf(f, "]},");
    json_power(f, "power", &g_cache_passport.power, ",");
    int tfps = bench_target_fps();
    if (tfps > 0) fprintf(f, "\"pass\":\"cap%d\"},\n", tfps);
    else fprintf(f, "\"pass\":\"uncapped\"},\n");
}

static void csv_opt_num(FILE *f, double v, const char *fmt) {
    if (isfinite(v)) fprintf(f, fmt, v);
}

static void write_report(const char *status) {
    char path[1200], tmp[1200];
    snprintf(tmp, sizeof tmp, "%s/report.json.tmp", out_dir);
    FILE *f = fopen(tmp, "w");
    if (!f) { LOG("[benchmark] can't write %s (errno %d)\n", tmp, errno); return; }
    fprintf(f, "{\"report_format\":2,\"scene_format\":1,");
    json_str(f, "status", status, ",");
    if (cfg.nscenes && !strcmp(status, "running")) {
        fprintf(f, "\"at\":{\"scene\":\"%s\",\"repeat\":%d,", cfg.scenes[cur_scene].name, cur_repeat);
        json_str(f, "step", cur_step, "},");
    }
    fprintf(f, "\"repeats\":%d,\"warmup_s\":%d,\"calm_s\":%d,\"warmup_max_s\":%d,\"window_s\":%d,\"dvfs_stable_s\":%d,\"dvfs_stable_pct\":%.1f,\"screenshot\":%s,\n",
            cfg.repeats, cfg.warmup_s, cfg.calm_s, cfg.warmup_max_s, cfg.window_s, cfg.dvfs_stable_s, cfg.dvfs_stable_pct,
            cfg.screenshot ? "true" : "false");
    fprintf(f, "\"thermal_max\":%d,\"thermal_wait_s\":%d,", cfg.thermal_max, cfg.thermal_wait_s);
    if (g_game_version == 190) json_passport(f);
    fprintf(f, "\"results\":[\n");
    for (int i = 0; i < nresults; i++) {
        const Result *r = &results[i];
        const char *rst = r->status_str[0] ? r->status_str : (r->ok ? "ok" : "harness_error");
        fprintf(f, "{\"scene\":\"%s\",\"repeat\":%d,", cfg.scenes[r->scene].name, r->repeat);
        json_str(f, "status", rst, ",");
        fprintf(f, "\"cooling_s\":%.3f,\"thermal_before\":%d,\"thermal_after\":%d,", r->cooling_s, r->thermal_before, r->thermal_after);
        if (!r->ok) {
            json_str(f, "step", r->step, ",");
            json_str(f, "reason", r->why, r->frames ? "," : i + 1 < nresults ? "},\n" : "}\n");
            if (!r->frames) continue;
        }
        fprintf(f, "\"load_s\":%.1f,\"camera_s\":%.1f,\"warmup_s\":%.1f,\"warmup_dvfs_stable\":%s,\"frames\":%d,\"fps\":%.2f,\"low_1pct_fps\":%.2f,\"low_01pct_fps\":%.2f,\"over_50ms\":%d,\"over_1_5x_budget\":%d,\"over_2x_budget\":%d,\"window_cpu_pct\":%.1f,",
                r->load_s, r->camera_s, r->warmup_s, r->warmup_dvfs_stable ? "true" : "false",
                r->frames, r->fps, r->low1, r->low01, r->over50, r->over_1_5x, r->over_2x, r->window_cpu_pct);
        bench_trace_json(f, &r->trace);
        json_pct(f, "game_period_ms", &r->frame);
        json_pct(f, "frame_ms", &r->frame);
        json_pct(f, "gpu_ms", &r->gpu);
        json_pct(f, "cpu_ms", &r->cpu);
        json_pct(f, "game_thread_ms", &r->game);
        json_pct(f, "render_thread_ms", &r->render);
        fprintf(f, "\"skipped_draws\":%llu,\"skipped_building\":%llu,\"shader_compiles\":%llu,\"display_hz_start\":%.1f,\"display_hz_end\":%.1f,\"camera_err_deg\":%.2f,\"moved\":%.2f,\"y_settle\":%.2f,\"y_window_start\":%.2f,\"y_window_end\":%.2f,",
                (unsigned long long)r->skipped, (unsigned long long)r->skipped_building, (unsigned long long)r->compiles, r->hz_start, r->hz_end, r->cam_err, r->moved,
                r->y_settle, r->y_start, r->y_end);
        fprintf(f, "\"power_window\":{\"usb_confounded\":%s,\"samples\":%d,\"valid_samples\":%d,",
                r->usb_confounded ? "true" : "false", r->power_samples, r->power_valid_samples);
        json_num_or_null(f, "mean_watts", r->mean_watts, "%.3f", ",");
        json_num_or_null(f, "energy_j", r->energy_j, "%.3f", ",");
        json_num_or_null(f, "mj_per_frame", r->mj_per_frame, "%.3f", "},");
        if (r->screenshot[0]) json_str(f, "screenshot", r->screenshot, ",");
        else fputs("\"screenshot\":null,", f);
        json_power(f, "power_start", &r->start, ",");
        json_power(f, "power_end", &r->end, "");
        fprintf(f, "}%s\n", i + 1 < nresults ? "," : "");
    }
    fprintf(f, "],\n\"summary\":[\n");
    for (int s = 0; s < cfg.nscenes; s++) {  // (the repeats that ran to their end: median, and the spread as a share of it)
        double gpu[BENCH_MAX_REPEATS], frame[BENCH_MAX_REPEATS], lo = 0, hi = 0;
        int n = 0;
        for (int i = 0; i < nresults; i++) {
            if (results[i].scene != s || !results[i].ok) continue;
            double g = results[i].gpu.p50;
            lo = n && lo < g ? lo : g, hi = n && hi > g ? hi : g;
            frame[n] = results[i].frame.p50;
            gpu[n++] = g;
        }
        double m = median(gpu, n);
        fprintf(f, "{\"scene\":\"%s\",\"ok\":%d,\"gpu_p50_median\":%.3f,\"gpu_p50_spread_pct\":%.2f,\"frame_p50_median\":%.3f}%s\n",
                cfg.scenes[s].name, n, m, m > 0 ? (hi - lo) / m * 100 : 0, median(frame, n), s + 1 < cfg.nscenes ? "," : "");
    }
    fprintf(f, "]}\n");
    fclose(f);
    snprintf(path, sizeof path, "%s/report.json", out_dir);
    rename(tmp, path);

    snprintf(tmp, sizeof tmp, "%s/report.csv.tmp", out_dir);
    if (!(f = fopen(tmp, "w"))) return;
    fprintf(f, "scene,repeat,status,step,frames,fps,frame_p50,frame_p95,frame_p99,low_1pct_fps,low_01pct_fps,over_50ms,budget_ms,over_1_5x_budget,over_2x_budget,window_cpu_pct,gpu_p50,gpu_p95,gpu_p99,"
               "cpu_p50,cpu_p95,cpu_p99,skipped_draws,skipped_building,shader_compiles,warmup_s,cooling_s,display_hz,refresh_hz_min,refresh_hz_max,refresh_change_count,"
               "display_fps,display_p50,display_p95,display_p99,dropped_presents,display_feedback_coverage_pct,vsync_le_1v_pct,vsync_le_2v_pct,vsync_le_3v_pct,headroom_p50,"
               "thermal_start,thermal_end,y_settle,y_window_start,y_window_end,mean_watts,energy_j,mj_per_frame,usb_confounded,screenshot\n");
    for (int i = 0; i < nresults; i++) {
        const Result *r = &results[i];
        const char *rst = r->status_str[0] ? r->status_str : (r->ok ? "ok" : "harness_error");
        fprintf(f, "%s,%d,%s,%s,%d,%.2f,%.3f,%.3f,%.3f,%.2f,%.2f,%d,%.3f,%d,%d,%.1f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%llu,%llu,%llu,%.1f,%.3f,%.1f,",
                cfg.scenes[r->scene].name, r->repeat, rst, r->ok ? "" : r->step, r->frames, r->fps, r->frame.p50, r->frame.p95,
                r->frame.p99, r->low1, r->low01, r->over50, r->trace.budget_ms, r->over_1_5x, r->over_2x, r->window_cpu_pct,
                r->gpu.p50, r->gpu.p95, r->gpu.p99, r->cpu.p50, r->cpu.p95, r->cpu.p99,
                (unsigned long long)r->skipped, (unsigned long long)r->skipped_building, (unsigned long long)r->compiles,
                r->warmup_s, r->cooling_s, r->hz_end);
        csv_opt_num(f, r->trace.refresh_hz_min, "%.2f");
        fputc(',', f);
        csv_opt_num(f, r->trace.refresh_hz_max, "%.2f");
        fprintf(f, ",%d,", r->trace.refresh_change_count);
        csv_opt_num(f, r->trace.display_fps, "%.2f");
        fputc(',', f);
        csv_opt_num(f, r->trace.display.p50, "%.3f");
        fputc(',', f);
        csv_opt_num(f, r->trace.display.p95, "%.3f");
        fputc(',', f);
        csv_opt_num(f, r->trace.display.p99, "%.3f");
        fprintf(f, ",%d,%.2f,", r->trace.dropped_presents, r->trace.display_feedback_coverage_pct);
        csv_opt_num(f, r->trace.display_vsync_le_1v_pct, "%.2f");
        fputc(',', f);
        csv_opt_num(f, r->trace.display_vsync_le_2v_pct, "%.2f");
        fputc(',', f);
        csv_opt_num(f, r->trace.display_vsync_le_3v_pct, "%.2f");
        fputc(',', f);
        csv_opt_num(f, r->trace.headroom.p50, "%.3f");
        fprintf(f, ",%d,%d,%.2f,%.2f,%.2f,", r->start.thermal, r->end.thermal, r->y_settle, r->y_start, r->y_end);
        csv_opt_num(f, r->mean_watts, "%.3f");
        fputc(',', f);
        csv_opt_num(f, r->energy_j, "%.3f");
        fputc(',', f);
        csv_opt_num(f, r->mj_per_frame, "%.3f");
        fprintf(f, ",%d,%s\n", r->usb_confounded ? 1 : 0, r->screenshot);
    }
    fclose(f);
    snprintf(path, sizeof path, "%s/report.csv", out_dir);
    rename(tmp, path);
}

// ------------------------------------------------------------------ the scene file
static bool parse_scenes(const char *path, char *err, size_t nerr) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, nerr, "can't read the scene file %s (errno %d)", path, errno); return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); snprintf(err, nerr, "can't seek scene file"); return false; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 262144 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); snprintf(err, nerr, "bad scene file size"); return false; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); snprintf(err, nerr, "out of memory reading scenes"); return false; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = 0;
    bool ok = bench_parse_scenes_buf(buf, &cfg, err, nerr);
    free(buf);
    if (!ok) return false;
    if (cfg.target_fps >= 0) target_fps = cfg.target_fps;
    const char *e;
    if ((e = getenv("LARECOMP_BENCH_WARMUP_S")) && *e) {
        int v = atoi(e);
        if (v >= 0 && v <= 600) {
            cfg.warmup_s = v;
            if (cfg.warmup_max_s < cfg.warmup_s) cfg.warmup_max_s = cfg.warmup_s;
        }
    }
    if ((e = getenv("LARECOMP_BENCH_CALM_S")) && *e) {
        int v = atoi(e);
        if (v >= 0 && v <= 600) cfg.calm_s = v;
    }
    if ((e = getenv("LARECOMP_BENCH_WINDOW_S")) && *e) {
        int v = atoi(e);
        if (v >= 5 && v <= 600) cfg.window_s = v;
    }
    if ((e = getenv("LARECOMP_BENCH_DVFS_STABLE_S")) && *e) {
        int v = atoi(e);
        if (v >= 0 && v <= 300) cfg.dvfs_stable_s = v;
    }
    if ((e = getenv("LARECOMP_BENCH_DVFS_STABLE_PCT")) && *e) {
        double v = atof(e);
        if (isfinite(v) && v > 0.0 && v <= 50.0) cfg.dvfs_stable_pct = v;
    }
    if ((e = getenv("LARECOMP_BENCH_SCREENSHOT")) && *e) cfg.screenshot = atoi(e) != 0;
    return true;
}

// ------------------------------------------------------------------ the scratch save
extern void copy_tree(const char *src, const char *dst);  // services/fs.c: this only reads the player's save

static bool set_flag(uint8_t *d, size_t n, uint32_t hash, const uint32_t *v, int count) {
    int found = 0;
    for (size_t o = 12; o + 8 <= n && found < count; o += 8)
        if (*(uint32_t *)(d + o) == hash) *(uint32_t *)(d + o + 4) = v[found++];
    return found == count;
}

static bool get_flag(const uint8_t *d, size_t n, uint32_t hash, uint32_t *v) {
    for (size_t o = 12; o + 8 <= n; o += 8)
        if (*(const uint32_t *)(d + o) == hash) { *v = *(const uint32_t *)(d + o + 4); return true; }
    return false;
}

// Every slot of the copy gets the scene (the game continues from whichever is the latest); a flag not found: nothing to
// run (0). A slot from before the paraglider (-1) can't hold a scene: the game takes Link back to the Great Plateau
// and keeps the time it had.
static int edit_slot(const char *path, const Scene *s, char *why, size_t nwhy) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, nwhy, "can't read the copy of game_data.sav"); return 0; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 12 ? malloc((size_t)n) : NULL;
    bool ok = d && fread(d, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    uint32_t zero = 0, hart = 0, glider = 0, pos[3], time;
    if (ok && get_flag(d, (size_t)n, H_PARAGLIDER, &glider) && !glider) { free(d); return -1; }
    memcpy(pos, s->pos, sizeof pos);
    memcpy(&time, &s->time, 4);
    ok = ok && set_flag(d, (size_t)n, H_POS, pos, 3) && set_flag(d, (size_t)n, H_TIME, &time, 1) &&
         set_flag(d, (size_t)n, H_BTIMER, &zero, 1) && set_flag(d, (size_t)n, H_BDAY, &zero, 1) &&
         get_flag(d, (size_t)n, H_MAXHART, &hart) && set_flag(d, (size_t)n, H_HART, &hart, 1);
    if (!ok) snprintf(why, nwhy, "a flag isn't in game_data.sav: not a save of this game's format");
    if (ok) {
        f = fopen(path, "wb");
        ok = f && fwrite(d, 1, (size_t)n, f) == (size_t)n;
        if (f) ok = !fclose(f) && ok;
        if (!ok) snprintf(why, nwhy, "can't write the copy");
    }
    free(d);
    return ok;
}

static bool prepare_save(const Scene *s, char *why, size_t nwhy) {
    char dir[1200], from[1200], path[1300];
    snprintf(dir, sizeof dir, "%s/save", out_dir);
    plat_remove_tree(dir);
    mkdir(dir, 0755);
    snprintf(from, sizeof from, "%s/save_0", source);
    snprintf(path, sizeof path, "%s/save_0", dir);
    copy_tree(from, path);
    DIR *d = opendir(path);
    if (!d) { snprintf(why, nwhy, "no save_0 in %s", source); return false; }
    int slots = 0, early = 0;
    char gone[16][256];  // (the early slots, out of the copy once the listing is done)
    bool ok = true;
    for (struct dirent *e; ok && (e = readdir(d));) {
        char sav[1600];
        struct stat sb;
        snprintf(sav, sizeof sav, "%s/%s/game_data.sav", path, e->d_name);
        if (e->d_name[0] == '.' || stat(sav, &sb)) continue;
        int r = edit_slot(sav, s, why, nwhy);
        if (r < 0 && early < 16) snprintf(gone[early++], sizeof gone[0], "%s", e->d_name);
        else if (r < 0) ok = false, snprintf(why, nwhy, "over 16 slots in %s", from);
        else ok = r, slots++;
    }
    closedir(d);
    for (int i = 0; ok && i < early; i++) {
        char slot[1600];
        snprintf(slot, sizeof slot, "%s/%s", path, gone[i]);
        plat_remove_tree(slot);
    }
    if (ok && !slots && early) {
        snprintf(why, nwhy, "every slot is from before the paraglider: the game would take Link back to the Great Plateau");
        return false;
    }
    if (ok && !slots) { snprintf(why, nwhy, "no game_data.sav in %s", from); return false; }
    if (ok && early) LOG("[benchmark] %d slot(s) from before the paraglider left out of the copy\n", early);
    return ok;
}

// ------------------------------------------------------------------ start, and each boot
static void stop_run(const char *status, const char *message) {
    cfg.nscenes = 0;
    write_report(status);
    FATAL("Benchmark: %s\n", message);
}

static bool under(const char *dir, const char *p) {
    size_t n = strlen(dir);
    return !strncmp(dir, p, n) && (p[n] == '/' || !p[n]);
}

// Before the start screen and anything that opens a save or the settings
void benchmark_init(void) {
    const char *path = getenv("LARECOMP_BENCHMARK");
    if (!path || !*path) return;
    g_benchmark = true;
    const char *from = getenv("LARECOMP_SAVE_DIR");  // (the save this run would have used)
    snprintf(source, sizeof source, "%s", from && *from ? from : "save");
    if (strlen(path) > 900 || strlen(source) > 900) stop_run("bad_output", "a path over 900 characters");
    snprintf(out_dir, sizeof out_dir, "%s.out", path);
    {   // the output beside the scene file, and the save never under one another
        char a[4096], b[4096];  // (>= PATH_MAX: Bionic's fortified realpath checks)
        if (realpath(source, a) && realpath(path, b) && under(a, b)) stop_run("bad_save", "the scene file is inside the save's folder");
    }
    mkdir(out_dir, 0755);
    char err[300] = "", old[1200];
    snprintf(old, sizeof old, "%s/frames.csv", out_dir);  // (a run before this one; it's appended to, scene by scene)
    remove(old);
    if (!parse_scenes(path, err, sizeof err)) stop_run("bad_scene_file", err);
    {
        char a[4096], b[4096];
        if (realpath(source, a) && realpath(out_dir, b) && under(b, a)) stop_run("bad_save", "the save is inside the output folder");
    }
    // The game plays the copy, the settings are a copy too: the player's never change
    static char save_dir[1100], settings[1100];
    snprintf(save_dir, sizeof save_dir, "%s/save", out_dir);
    setenv("LARECOMP_SAVE_DIR", save_dir, 1);
    extern const char *settings_file(void);
    snprintf(settings, sizeof settings, "%s/settings.ini", out_dir);
    FILE *in = fopen(settings_file(), "rb"), *o = fopen(settings, "wb");
    if (!o) stop_run("bad_output", "can't write to the output folder (<scene file>.out)");
    char buf[4096];
    for (size_t n; in && (n = fread(buf, 1, sizeof buf, in)) > 0;) fwrite(buf, 1, n, o);
    if (in) fclose(in);
    int tfps = bench_target_fps();
    char fps_str[16];
    if (tfps > 0) snprintf(fps_str, sizeof fps_str, "%d", tfps);
    else snprintf(fps_str, sizeof fps_str, "auto");
    fprintf(o,
            "\nframe_rate = %s\ntouch_controls = 0\nshow_fps = 0\nmotion = 0\nthermal_cap = 0\n"
            "frame_generation = 0\nhdr_paper_white_auto = 0\nlog_file = 0\naspect_asked = 1\nmenu_tip_seen = 1\n",
            fps_str);
    fclose(o);
    setenv("LARECOMP_SETTINGS", settings, 1);
    setenv("LARECOMP_LAUNCHER_AUTOPLAY", "1", 1);
    write_report("running");
}

static uint64_t time_mgr;
static volatile bool hold_time, hold_weather;
static volatile bool time_written;
static enum { S_COOL, S_TITLE, S_ARRIVE, S_SETTLE, S_CAMERA, S_WARMUP, S_WINDOW, S_MEASURED, S_DONE } state;
static uint64_t boot_t, phase_t, press_t, event_t, warm_t, calm_t, warm_dirty;
static int good;
static uint64_t skipped_t0, compiles_t0, building_t0;
static double hz_start, load_s, camera_s, warm_s;
static float pos0[3];
static double y_settle;
static Power power_start;
static BenchPowerAccum win_power;
static uint64_t win_power_poll_ns;
static pthread_mutex_t dvfs_lock = PTHREAD_MUTEX_INITIALIZER;
static BenchDvfsWarmup dvfs_warmup;
static atomic_bool dvfs_track_active;
static bool win_end_angles;
static double win_end_yaw, win_end_pitch, win_end_since;

// Sample the render thread's scheduled CPU time at the two window edges. Its existing per-frame
// wall time includes blocking and descheduling. Leave the frame pacer and ADPF hints untouched.
static uint64_t render_cpu_start;
static uint64_t render_cpu_ns(void) {
    extern pthread_t g_vk_render_thread;
    extern bool g_vk_render_started;
    clockid_t id;
    struct timespec ts;
    if (!g_vk_render_started || pthread_getcpuclockid(g_vk_render_thread, &id) || clock_gettime(id, &ts)) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void set_step(const char *step) {
    int wn = atomic_load_explicit(&win_buf.count, memory_order_acquire);
    if (!strcmp(step, "drain") && render_cpu_start && wn > 0) {
        uint64_t stop = render_cpu_ns();
        if (stop > render_cpu_start)
            LOG("[benchmark] render thread CPU %llu ns over %d frames\n", (unsigned long long)(stop - render_cpu_start), wn);
    }
    cur_step = step;
    write_report("running");
}

static void next_or_exit(void);
static _Atomic uint64_t reboot_deadline;

// Called by the main thread while guest threads unwind; frame hooks no longer run here.
void benchmark_reboot_poll(void) {
    uint64_t deadline = atomic_load(&reboot_deadline);
    if (!deadline || plat_now_ns() < deadline) return;
    Result *r = &results[nresults++];
    *r = (Result){.scene = cur_scene, .repeat = cur_repeat};
    snprintf(r->status_str, sizeof r->status_str, "harness_error");
    snprintf(r->step, sizeof r->step, "reboot");
    snprintf(r->why, sizeof r->why, "guest threads did not stop within 60 s");
    LOG("[benchmark] harness_error at reboot: %s\n", r->why);
    write_report("harness_error");
    // A live guest thread still owns old game memory: do not reset it or boot another scene.
    exit(EXIT_FAILURE);
}

// In boot(), the game's code loaded, none of it running: the scene's save goes in place
void benchmark_boot(void) {
    if (!g_benchmark) return;
    atomic_store(&reboot_deadline, 0);
    atomic_store_explicit(&g_suppress_autosave, false, memory_order_release);
    atomic_store_explicit(&dvfs_track_active, false, memory_order_release);
    bench_shot_reset();
    if (g_game_version != 190) {
        char m[100];
        snprintf(m, sizeof m, "unsupported version %d.%d.%d: it runs on game version 1.9.0 only", g_game_version / 100, g_game_version / 10 % 10, g_game_version % 10);
        stop_run("unsupported_version", m);
    }
    for (;;) {
        char why[120] = "";
        hold_time = hold_weather = false;
        atomic_store_explicit(&win_arm, false, memory_order_release);
        atomic_store_explicit(&win_on, false, memory_order_release);
        time_mgr = 0, state = cfg.thermal_max < 0 ? S_TITLE : S_COOL, boot_t = phase_t = press_t = event_t = 0, good = 0;
        if (prepare_save(&cfg.scenes[cur_scene], why, sizeof why)) break;
        Result *r = &results[nresults++];
        *r = (Result){.scene = cur_scene, .repeat = cur_repeat};
        snprintf(r->status_str, sizeof r->status_str, "harness_error");
        snprintf(r->step, sizeof r->step, "save");
        snprintf(r->why, sizeof r->why, "%s", why);
        LOG("[benchmark] %s, repeat %d: harness_error at save: %s\n", cfg.scenes[cur_scene].name, cur_repeat, why);
        next_or_exit();
    }
    LOG("[benchmark] scene %s, repeat %d: from a scratch copy of %s\n", cfg.scenes[cur_scene].name, cur_repeat, source);
    extern double vk_display_hz(void);
    bench_trace_begin(bench_target_fps());
    bench_trace_note_refresh(vk_display_hz(), 0);
    cooling_s = 0; cool_poll = 0; thermal_before = thermal_after = -1;
    set_step(cfg.thermal_max < 0 ? "title" : "cooling");
}

// ------------------------------------------------------------------ reads
static bool ok_ptr(uint64_t p) { return p >= GUEST_LO && p + 0x1000 < GUEST_HI && !(p & 7); }
static uint64_t read_ptr(uint64_t a) { uint64_t p = RD64(a); return ok_ptr(p) ? p : 0; }

static uint64_t camera(void) {
    uint64_t cm = read_ptr(GA(CAMERA_MGR));
    if (!cm) return 0;
    uint64_t b = cm + 0x28 + 0xd0;
    uint32_t i = RD32(b + 0xc);
    if (i == 0xffffffffu) return 0;
    return read_ptr(i < 2 ? b + 0x10 + 8 * (uint64_t)i : b + 0x10);
}

static bool cam_angles(double *yaw, double *pitch) {
    uint64_t c = camera();
    if (!c) return false;
    double dx = RDF(c + CAM_AT) - RDF(c + CAM_POS), dy = RDF(c + CAM_AT + 4) - RDF(c + CAM_POS + 4), dz = RDF(c + CAM_AT + 8) - RDF(c + CAM_POS + 8);
    double l = sqrt(dx * dx + dy * dy + dz * dz);
    if (l < 1e-4) return false;
    *yaw = atan2(dx, dz) * 180 / M_PI;
    *pitch = asin(dy / l) * 180 / M_PI;
    return true;
}

static double wrap180(double a) { while (a > 180) a -= 360; while (a < -180) a += 360; return a; }

// ------------------------------------------------------------------ the holds, each clock update
void benchmark_vfr(void) {
    uint64_t w = read_ptr(GA(WORLD_MGR));
    if (!w) return;
    if (hold_time && time_mgr) {
        if (!time_written) {
            RDF(time_mgr + TM_NEW_TIME) = cfg.scenes[cur_scene].time;
            time_written = true;
        }
        RDF(time_mgr + TM_STEP) = 0.0f;  // re-assert every tick so time never drifts
    }
    if (hold_weather) {
        int v = cfg.scenes[cur_scene].weather;
        RD8(w + W_WEATHER) = (uint8_t)v;
        RD32(w + W_WEATHER_TIMER) = 4;
        RD8(w + W_WEATHER_7D5) = 0;
        RD8(w + W_WEATHER_DEMO) = 1;
    }
}

// (vulkan/exec.c) each presented frame
void benchmark_frame(double period, double busy, double game, double render, double gpu) {
    if (gpu <= 0) gpu = -1;
    bool active = atomic_load_explicit(&win_on, memory_order_acquire);
    bench_trace_frame(cur_step, active, period, busy, game, render, gpu);
    if (!active) {
        if (atomic_load_explicit(&dvfs_track_active, memory_order_acquire)) {
            double elapsed = (double)(plat_now_ns() - warm_t) / 1e9;
            pthread_mutex_lock(&dvfs_lock);
            bench_dvfs_warmup_frame(&dvfs_warmup, elapsed, period);
            pthread_mutex_unlock(&dvfs_lock);
        }
        if (atomic_exchange_explicit(&win_arm, false, memory_order_acq_rel))
            atomic_store_explicit(&win_on, true, memory_order_release);
        return;
    }
    if (!bench_win_push(&win_buf, (float)period, (float)busy, (float)game, (float)render, (float)gpu))
        stop_run("out_of_memory", "cannot grow the measurement window");
}

static void next_or_exit(void) {
    if (++cur_scene == cfg.nscenes) cur_scene = 0, cur_repeat++;
    if (cur_repeat < cfg.repeats) return;
    cur_scene = 0;
    write_report("done");
    LOG("[benchmark] done: %s/report.json\n", out_dir);
    exit(0);  // (the pipeline cache is kept: device.c quick_exit_handler)
}

static void end_scene_status(Result *r, bool ok, const char *status_name, const char *step, const char *why) {
    hold_time = hold_weather = false;
    atomic_store_explicit(&win_arm, false, memory_order_release);
    atomic_store_explicit(&win_on, false, memory_order_release);
    atomic_store_explicit(&dvfs_track_active, false, memory_order_release);
    atomic_store_explicit(&g_suppress_autosave, false, memory_order_release);
    bench_shot_reset();
#ifdef __ELF__
    { extern void vk_pcache_flush_if_grown(void) __attribute__((weak)); if (vk_pcache_flush_if_grown) vk_pcache_flush_if_grown(); }
#endif
    if (!r) {
        r = &results[nresults];
        *r = (Result){.scene = cur_scene, .repeat = cur_repeat, .mean_watts = NAN, .energy_j = NAN, .mj_per_frame = NAN};
    }
    if (!r->frames) bench_trace_finish(out_dir, cfg.scenes[cur_scene].name, cur_repeat, &r->trace);
    r->cooling_s = cooling_s; r->thermal_before = thermal_before; r->thermal_after = thermal_after;
    nresults++;
    r->ok = ok;
    snprintf(r->status_str, sizeof r->status_str, "%s", status_name && *status_name ? status_name : (ok ? "ok" : "harness_error"));
    if (!ok) {
        snprintf(r->step, sizeof r->step, "%s", step);
        snprintf(r->why, sizeof r->why, "%s", why);
        LOG("[benchmark] %s, repeat %d: %s at %s: %s\n", cfg.scenes[r->scene].name, r->repeat, r->status_str, step, why);
    } else {
        LOG("[benchmark] %s, repeat %d: ok, GPU p50 %.2f ms, frame p99 %.2f ms, %llu skipped for a compile, %llu compiles\n",
            cfg.scenes[r->scene].name, r->repeat, r->gpu.p50, r->frame.p99,
            (unsigned long long)r->skipped_building, (unsigned long long)r->compiles);
    }
    state = S_DONE;
    next_or_exit();  // (the last one ends here)
    atomic_store(&reboot_deadline, plat_now_ns() + 60000000000ull);
    cur_step = "reboot";
    write_report("running");
    rt_request_reboot(RT_REBOOT_GAME);
}

static void end_scene(Result *r, bool ok, const char *step, const char *why) {
    end_scene_status(r, ok, ok ? "ok" : "harness_error", step, why);
}

extern uint64_t vk_skipped_total(void), vk_compiles_total(void), vk_skipped_building_total(void), vk_spirv_misses(void);

static Result *measure(void) {
    extern double vk_display_hz(void);
    int nframes = atomic_load_explicit(&win_buf.count, memory_order_acquire);
    Result *r = &results[nresults];
    *r = (Result){
        .scene = cur_scene, .repeat = cur_repeat, .load_s = load_s, .camera_s = camera_s, .warmup_s = warm_s,
        .frames = nframes, .start = power_start, .hz_start = hz_start,
        .mean_watts = NAN, .energy_j = NAN, .mj_per_frame = NAN,
    };
    pthread_mutex_lock(&dvfs_lock);
    r->warmup_dvfs_stable = dvfs_warmup.stable;
    pthread_mutex_unlock(&dvfs_lock);

    int valid_p = 0;
    r->frame = bench_win_percentiles_ex(&win_buf, 0, &valid_p, &r->low1, &r->low01);
    double sum = 0;
    int tfps = bench_target_fps();
    double bms = tfps > 0 ? 1000.0 / tfps : 0.0;
    pthread_mutex_lock(&win_buf.lock);
    int tot = atomic_load_explicit(&win_buf.count, memory_order_acquire);
    r->frames = tot;
    for (int i = 0; i < tot; i++) {
        double ms = win_buf.rows[i][0];
        sum += ms;
        r->over50 += ms > 50.0;
        if (bms > 0.0) {
            r->over_1_5x += ms > bms * 1.5;
            r->over_2x += ms > bms * 2.0;
        }
    }
    pthread_mutex_unlock(&win_buf.lock);
    r->fps = sum > 0 ? 1000.0 * r->frames / sum : 0;
    r->window_cpu_pct = -1.0f;
    uint64_t t1 = 0, ns1 = 0;
    if (win_ticks_ok && plat_proc_cpu_ticks(&t1, &ns1) && ns1 > win_ticks_ns0 && t1 >= win_ticks0) {
        long hz = sysconf(_SC_CLK_TCK), cores = sysconf(_SC_NPROCESSORS_ONLN);
        if (hz > 0 && cores > 0)
            r->window_cpu_pct = (float)((double)(t1 - win_ticks0) / hz / ((ns1 - win_ticks_ns0) / 1e9) / cores * 100.0);
    }
    r->cpu = bench_win_percentiles(&win_buf, 1, NULL);
    r->game = bench_win_percentiles(&win_buf, 2, NULL);
    r->render = bench_win_percentiles(&win_buf, 3, NULL);
    r->gpu = bench_win_percentiles(&win_buf, 4, NULL);
    r->skipped = vk_skipped_total() - skipped_t0;
    r->compiles = vk_compiles_total() - compiles_t0;
    r->skipped_building = vk_skipped_building_total() - building_t0;
    r->hz_end = vk_display_hz();
    read_power_full(&r->end);
    bench_power_accum_sample(&win_power, r->end.plugged, r->end.watts);
    double dur_s = sum > 0 ? sum / 1000.0 : (double)cfg.window_s;
    bench_power_accum_finish(&win_power, dur_s, r->frames, &r->mean_watts, &r->energy_j, &r->mj_per_frame);
    r->usb_confounded = win_power.usb_confounded;
    r->power_samples = win_power.samples;
    r->power_valid_samples = win_power.valid_samples;
    if (cfg.screenshot) {
        pthread_mutex_lock(&bench_shot_lock);
        if (bench_shot_ok && bench_shot_name[0])
            snprintf(r->screenshot, sizeof r->screenshot, "%s", bench_shot_name);
        pthread_mutex_unlock(&bench_shot_lock);
    }
    bench_trace_finish(out_dir, cfg.scenes[cur_scene].name, cur_repeat, &r->trace);
    return r;
}

// Link's place against the scene's: taken away (an event or the game's own warp), or off in height by more than
// Y_TOLERANCE, the reason for a harness_error at "position"
static bool off_scene(const char *when, const float *p, const Scene *s, char *why, size_t n) {
    double away = hypot(p[0] - s->pos[0], p[2] - s->pos[2]);
    if (away > MOVE_TOLERANCE) {
        snprintf(why, n, "Link taken %.0f units away from the scene %s, to %.1f %.1f %.1f", away, when, p[0], p[1], p[2]);
        return true;
    }
    if (fabs(p[1] - s->pos[1]) <= Y_TOLERANCE) return false;
    snprintf(why, n, "Link at height %.2f %s, the scene's %.2f (tolerance %.1f): fell, swimming or on something?", p[1], when, s->pos[1], Y_TOLERANCE);
    return true;
}

void benchmark_input(uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    extern bool widescreen_world_play(void);
    extern bool framepace_in_event(void);
    *b = 0, *lx = *ly = *rx = *ry = 0;
    if (state == S_DONE || !cfg.nscenes) return;
    const Scene *s = &cfg.scenes[cur_scene];
    uint64_t t = plat_now_ns();
    if (!boot_t) boot_t = t;
    double since = (t - phase_t) / 1e9;
    uint64_t pi = read_ptr(GA(PLAYER_INFO)), w = read_ptr(GA(WORLD_MGR));
    float pos[3] = {0, 0, 0};
    if (pi) pos[0] = RDF(pi + PI_POS), pos[1] = RDF(pi + PI_POS + 4), pos[2] = RDF(pi + PI_POS + 8);
    bool title = framepace_on_title(), world = widescreen_world_play(), event = framepace_in_event();
    double yaw = 0, pitch = 0, ey = 0, ep = 0;
    bool angles = cam_angles(&yaw, &pitch);
    if (angles) ey = wrap180(s->yaw - yaw), ep = s->pitch - pitch;
    static int trace = -1;
    if (trace < 0) trace = getenv("LARECOMP_LOG_BENCHMARK") ? 1 : 0;
    static uint64_t trace_t;
    if (trace && state >= S_ARRIVE && state <= S_WINDOW && (state == S_CAMERA || t - trace_t >= 1000000000ull)) {
        trace_t = t;
        LOG("[benchmark] trace %s %.2f: pos %.2f %.2f %.2f time %.2f yaw %.2f pitch %.2f off %.2f %.2f good %d event %d world %d\n",
            cur_step, since, pos[0], pos[1], pos[2], time_mgr ? RDF(time_mgr + TM_TIME) : -1.f, yaw, pitch, ey, ep, good, event, world);
    }

    switch (state) {
    case S_COOL: {
        if (!phase_t) phase_t = t;
        cooling_s = (t - phase_t) / 1e9;
        if (title && t >= cool_poll) {
            Power power; read_power(&power);
            cool_poll = t + 1000000000ull;
            if (thermal_before < 0) thermal_before = power.thermal;
            thermal_after = power.thermal;
            int decision = bench_cooling_check(cfg.thermal_max, power.thermal, cooling_s, cfg.thermal_wait_s);
            if (decision == -1) { end_scene(NULL, false, "cooling", "thermal status unavailable"); break; }
            if (decision == 1) {
                state = S_TITLE; boot_t = t; phase_t = t; set_step("title"); break;
            }
        }
        if ((t - phase_t) / 1e9 >= cfg.thermal_wait_s) end_scene(NULL, false, "cooling", "thermal wait timed out");
        break;
    }
    case S_TITLE:  // A on the title screen (Continue) until the game has loaded; the count starts at the first in-world frame
        if (title && t - press_t > 2000000000ull) press_t = t;
        if (title && t - press_t < 330000000ull) *b = 1;
        if (!title && world && !event && fabs(pos[0]) + fabs(pos[2]) > 1) {
            load_s = (t - boot_t) / 1e9;
            phase_t = t;
            state = S_ARRIVE;
            hold_weather = true;
            set_step("arrive");
        } else if ((t - boot_t) / 1e9 > TIMEOUT_LOAD_S) {
            end_scene(NULL, false, "load", title ? "still on the title screen" : "the world didn't come up");
        }
        break;
    case S_ARRIVE:
        if (w && pi && fabs(pos[0] - s->pos[0]) < ARRIVE_TOLERANCE && fabs(pos[2] - s->pos[2]) < ARRIVE_TOLERANCE && RD8(w + W_MAIN_FIELD)) {
            uint64_t arr = RD32(w + W_MGRS) ? read_ptr(w + W_MGRS + 8) : 0;
            time_mgr = arr ? read_ptr(arr) : 0;
            float now = time_mgr ? RDF(time_mgr + TM_TIME) : -1;
            if (now < 0 || now >= 360) { end_scene(NULL, false, "hold_time", "no time manager where it was expected"); break; }
            time_written = false, hold_time = true;
            phase_t = t;
            state = S_SETTLE;
        } else if (since > TIMEOUT_ARRIVE_S) {
            end_scene(NULL, false, "arrive", w && !RD8(w + W_MAIN_FIELD) ? "not on the main field: a save in a shrine or a DLC trial?" : "Link isn't at the scene's position");
        }
        break;
    case S_SETTLE:
        if (since >= SETTLE_S) {
            char why[120];
            y_settle = pos[1];
            if (off_scene("after the settle", pos, s, why, sizeof why)) { end_scene(NULL, false, "position", why); break; }
            phase_t = t;
            state = S_CAMERA;
            set_step("camera");
        }
        break;
    case S_CAMERA: {  // the stick, closer to the angles the smaller; below 11000 the pitch doesn't move (step 11a)
        char why[120];
        if (off_scene("while turning the camera", pos, s, why, sizeof why)) { end_scene(NULL, false, "position", why); break; }
        if (event || !world) {  // (the short event after a load, or a load: the stick does nothing, the clock waits)
            if (!event_t) event_t = t;
            if ((t - event_t) / 1e9 > TIMEOUT_EVENT_S) end_scene(NULL, false, "camera", event ? "an event didn't end" : "left the world");
            phase_t = t, good = 0;
            break;
        }
        event_t = 0;
        if (angles) {
            bool py = fabs(ey) < CAM_TOLERANCE, pp = fabs(ep) < CAM_TOLERANCE;
            good = py && pp ? good + 1 : 0;
            *rx = py ? 0 : -(int32_t)copysign(fmin(32767, 5000 + fabs(ey) * 700), ey);
            *ry = pp ? 0 : (int32_t)copysign(fmin(32767, 11000 + fabs(ep) * 1500), ep);
        }
        if (good >= 10) {
            float now = RDF(time_mgr + TM_TIME);
            double off = fabs(now - s->time);
            if (fmin(off, 360 - off) > TIME_TOLERANCE) {
                snprintf(why, sizeof why, "the time is %.2f, not the scene's %.2f: the game didn't take it", now, s->time);
                end_scene(NULL, false, "hold_time", why);
                break;
            }
            camera_s = since;
            phase_t = warm_t = calm_t = t;
            warm_dirty = vk_skipped_building_total() + vk_compiles_total();
            pthread_mutex_lock(&dvfs_lock);
            bench_dvfs_warmup_init(&dvfs_warmup, cfg.dvfs_stable_s, cfg.dvfs_stable_pct);
            pthread_mutex_unlock(&dvfs_lock);
            atomic_store_explicit(&dvfs_track_active, true, memory_order_release);
            atomic_store_explicit(&g_suppress_autosave, true, memory_order_release);
            state = S_WARMUP;
            set_step("warmup");
        } else if (since > TIMEOUT_CAMERA_S) {
            snprintf(why, sizeof why, "off by %.1f, %.1f degrees after %d s (inverted camera in the save's options?)", ey, ep, TIMEOUT_CAMERA_S);
            end_scene(NULL, false, "camera", why);
        }
        break;
    }
    case S_WARMUP: {  // (a short event, about a second, comes 6-7 s after every load: the warm-up counts from its end)
        char why[120];
        if (off_scene("in the warm-up", pos, s, why, sizeof why)) { end_scene(NULL, false, "position", why); break; }
        if (!world) { end_scene(NULL, false, "warmup", "left the world"); break; }
        if (event) {
            if (!event_t) event_t = t;
            if ((t - event_t) / 1e9 > TIMEOUT_EVENT_S) end_scene(NULL, false, "warmup", "an event didn't end");
            phase_t = t;
            break;
        }
        event_t = 0;
        uint64_t dirty = vk_skipped_building_total() + vk_compiles_total();
        if (dirty != warm_dirty) warm_dirty = dirty, calm_t = t;
        warm_s = (t - warm_t) / 1e9;
        pthread_mutex_lock(&dvfs_lock);
        bool dvfs_ok = dvfs_warmup.stable;
        pthread_mutex_unlock(&dvfs_lock);
        if ((since >= cfg.warmup_s && (t - calm_t) / 1e9 >= cfg.calm_s && dvfs_ok) || warm_s >= cfg.warmup_max_s) {
            extern double vk_display_hz(void);
            char why[120];
            if (off_scene("at the window's start", pos, s, why, sizeof why)) { end_scene(NULL, false, "position", why); break; }
            atomic_store_explicit(&dvfs_track_active, false, memory_order_release);
            if (!win_buf.rows) {
                int tfps = bench_target_fps();
                int est_fps = tfps > 0 ? tfps : 300;
                int cap = cfg.window_s * (est_fps > 300 ? est_fps : 320) + 128;
                if (!bench_win_init(&win_buf, cap)) stop_run("out_of_memory", "cannot allocate the measurement window");
            } else {
                bench_win_reset(&win_buf);
            }
            memcpy(pos0, pos, sizeof pos0);
            refresh_cache_passport(true);
            set_step("window");
            read_power(&power_start);
            bench_power_accum_init(&win_power);
            bench_power_accum_sample(&win_power, power_start.plugged, power_start.watts);
            win_power_poll_ns = plat_now_ns() + 1000000000ull;
            win_ticks_ok = plat_proc_cpu_ticks(&win_ticks0, &win_ticks_ns0);
            hz_start = vk_display_hz();
            skipped_t0 = vk_skipped_total(), compiles_t0 = vk_compiles_total();
            building_t0 = vk_skipped_building_total();
            render_cpu_start = render_cpu_ns();
            atomic_store_explicit(&win_arm, true, memory_order_release);
            phase_t = plat_now_ns();
            state = S_WINDOW;
        }
        break;
    }
    case S_WINDOW: {
        const char *bad = event ? "an event started" : !world ? "left the world" : NULL;
        char mismatch[96];
        if (!bad) {
            int want = bench_target_fps();
            int current = framepace_target();
            if (current != want) {
                snprintf(mismatch, sizeof mismatch, "expected a %d fps target, got %d", want, current);
                bad = mismatch;
            }
        }
        if (bad) end_scene(NULL, false, "window", bad);
        else if (since >= cfg.window_s) {
            atomic_store_explicit(&win_arm, false, memory_order_release);
            atomic_store_explicit(&win_on, false, memory_order_release);
            win_end_angles = angles;
            win_end_yaw = yaw;
            win_end_pitch = pitch;
            win_end_since = since;
            if (cfg.screenshot) {
                pthread_mutex_lock(&bench_shot_lock);
                snprintf(bench_shot_name, sizeof bench_shot_name, "%s_r%d.png", s->name, cur_repeat);
                snprintf(bench_shot_path, sizeof bench_shot_path, "%s/%s", out_dir, bench_shot_name);
                remove(bench_shot_path);
                bench_shot_gen++;
                bench_shot_ok = false;
                atomic_store_explicit(&bench_shot_state, 1, memory_order_release);
                pthread_mutex_unlock(&bench_shot_lock);
            }
            state = S_MEASURED;
            phase_t = t;
            set_step("drain");
        } else {
            if (t >= win_power_poll_ns) {
                Power p;
                read_power(&p);
                bench_power_accum_sample(&win_power, p.plugged, p.watts);
                win_power_poll_ns = t + 1000000000ull;
            }
            if (s->pan_deg_per_s != 0 && angles) {
                double target_yaw = wrap180(s->yaw + (double)s->pan_deg_per_s * since);
                double pyaw = wrap180(target_yaw - yaw);
                double ppitch = s->pitch - pitch;
                *rx = fabs(pyaw) < 0.05 ? 0 : -(int32_t)copysign(fmin(32767.0, 5000.0 + fabs(pyaw) * 700.0), pyaw);
                *ry = fabs(ppitch) < CAM_TOLERANCE ? 0 : (int32_t)copysign(fmin(32767.0, 11000.0 + fabs(ppitch) * 1500.0), ppitch);
            }
        }
        break;
    }
    case S_MEASURED: {
        bool shot_done = !cfg.screenshot ||
                         atomic_load_explicit(&bench_shot_state, memory_order_acquire) == 3 ||
                         since >= 5.0;
        if (since < 1.0 || !shot_done) break;  // drain delayed display-timing feedback & optional post-window screenshot
        if (!atomic_load_explicit(&win_buf.count, memory_order_acquire)) { end_scene(NULL, false, "window", "no frames recorded"); break; }
        Result *r = measure();
        bool check_angles = s->pan_deg_per_s != 0.0f ? win_end_angles : angles;
        if (s->pan_deg_per_s != 0.0f) {
            double expected_yaw = wrap180(s->yaw + (double)s->pan_deg_per_s * win_end_since);
            r->cam_err = win_end_angles ? hypot(wrap180(expected_yaw - win_end_yaw), s->pitch - win_end_pitch) : 999.0;
        } else {
            r->cam_err = angles ? hypot(ey, ep) : 999.0;
        }
        r->moved = hypot(pos[0] - pos0[0], pos[2] - pos0[2]);
        r->y_settle = y_settle, r->y_start = pos0[1], r->y_end = pos[1];

        double drift = fabs(RDF(time_mgr + TM_TIME) - s->time);
        extern bool vk_display_timing_on(void);
        BenchValidity val = bench_eval_window_validity(
            vk_display_timing_on(), r->hz_start, r->hz_end, r->trace.refresh_change_count,
            r->trace.refresh_hz_min, r->trace.refresh_hz_max,
            r->trace.display_feedback_coverage_pct, r->trace.dropped_presents,
            check_angles, pos[1], s->pos[1], Y_TOLERANCE, r->moved, MOVE_TOLERANCE,
            s->pan_deg_per_s, r->cam_err, CAM_DRIFT, PAN_CAM_DRIFT,
            drift, TIME_DRIFT, world && w != 0, w && RD8(w + W_WEATHER) == (uint8_t)s->weather);
        end_scene_status(r, val.ok, val.status, val.step, val.why);
        break;
    }
    case S_DONE:
        break;
    }
}
