// The built-in benchmark, Android and game version 1.9.0 only. LARECOMP_BENCHMARK=<scene file>: each scene runs from a
// scratch copy of the player's save (position, time, Blood Moon and hearts edited in the copy, then a reboot in place and
// the game's own load), holds its time and weather, turns the camera to its angles with the stick, warms up, measures,
// and <scene file>.out/ gets report.json, report.csv and frames.csv. Without the variable none of this runs.
// tools/benchmark-scenes.txt is a set to start from.
//
// Settings > Video > Benchmark (runtime/benchmark.h) runs the same sequence over the APK's own scenes
// (assets/benchmark/scenes.txt), from a save made for it on the phone (runtime/bench_save.h) and with the player's
// settings as they are; it ends on the start screen with a report instead of closing the app.
//
// The scene file:
//   format = 1
//   repeats = 3
//   target_fps = 30     (optional, 30, 60 or 120)
//   warmup_s = 20       (at least)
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
//   turn = 360          (optional: the camera goes round once during the window, and once in the warm-up before it)
//   title = Great Plateau  (optional: the place's name in the report the player sees)
#include <errno.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include "../bench_save.h"
#include "../benchmark.h"
#include "../benchmark_perf.h"
#include "../hle.h"
#include "../framepace.h"
#include "../paths.h"
#include "../rt.h"
#include "../settings.h"
#include "benchmark_commit.h"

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

#define MAX_SCENES 16
#define MAX_REPEATS 10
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
#define TURN_LAG 20.0          // ... after a turn: the camera follows it from behind, and the ground can tilt it
#define TIME_DRIFT 0.01        // of the held time, at the window's end
static int target_fps = 30;

bool g_benchmark;

#define MAX_ROUTE 32
typedef struct {
    char name[32], title[48]; float pos[3], time, yaw, pitch, turn; int weather;
    float route[MAX_ROUTE][2], run, reach;  // (Link runs laps through these points: "route" or "run", run_steer below)
    int nroute;
} Scene;
typedef struct { double p50, p95, p99; } Pct;
typedef struct { float batt_temp, batt_pct, watts, soc_temp, headroom; int thermal, plugged; } Power;
typedef struct {
    int scene, repeat;
    bool ok;
    char step[24], why[120];
    double load_s, camera_s, warmup_s, fps, fps_min, fps_max, low1, low01, hz_start, hz_end, cam_err, moved;
    double y_settle, y_start, y_end;  // Link's height after the settle, at the window's start and end
    Pct frame, gpu, cpu, game, render;
    BenchStats trace;
    double cooling_s;
    int thermal_before, thermal_after;
    int frames, over50;
    uint64_t skipped, compiles, skipped_building;
    Power start, end;
} Result;

static Scene scenes[MAX_SCENES];
static int nscenes, repeats = 1, warmup_s = 20, calm_s = 20, warmup_max_s = 180, window_s = 45;
static int thermal_max = -1, thermal_wait_s = 300;
static double cooling_s;
static uint64_t cool_poll;
static int thermal_before = -1, thermal_after = -1;
static bool previous_long;
static char out_dir[1024], source[1024];
static Result results[MAX_SCENES * MAX_REPEATS];
static int nresults;
static int cur_scene, cur_repeat;
static const char *cur_step = "start";
static const char *cache_at_start = "unknown";  // cold or warm: SPIR-V cache misses before the first window
static float (*win)[5];  // period, busy, game, render, GPU: ms a frame (-1: not known, a frame too long for the pacer)
static int win_cap;
static volatile int win_n;
static volatile bool win_on;

// A run from the menu (runtime/benchmark.h). menu_run: from its first boot until main.c has torn its last game down
static _Atomic bool menu_asked, menu_run, menu_ended;
static BenchReport report;
static pthread_mutex_t end_lock = PTHREAD_MUTEX_INITIALIZER;  // (a stop against the next scene's reboot)
static void menu_begin(void);
static void menu_end(int status, const char *why);
static void menu_add(const Result *r);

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

static void read_power(Power *p) {
    PlatDeviceStats s;
    plat_device_stats(&s);
    *p = (Power){s.batt_temp_c, s.batt_pct, s.watts, s.soc_temp_c, s.headroom, s.thermal, s.plugged};
}

static void json_power(FILE *f, const char *key, const Power *p, const char *end) {
    fprintf(f, "\"%s\":{\"battery_c\":%.1f,\"battery_pct\":%.0f,\"watts\":%.2f,\"soc_c\":%.1f,\"thermal\":%d,\"headroom\":%.2f,\"plugged\":%d}%s",
            key, p->batt_temp, p->batt_pct, p->watts, p->soc_temp, p->thermal, p->headroom, p->plugged, end);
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

// What ran: no serial numbers, no build fingerprint
static void json_passport(FILE *f) {
    extern const char *vk_gpu_desc(void), *vk_driver_desc(void), *launcher_app_version(void);
    static Power power;
    static int spirv = -1;
    static long pipelines = -1;
    if (spirv < 0) {
        read_power(&power);
        spirv = 0;
        DIR *d = opendir("cache/spirv");
        for (struct dirent *e; d && (e = readdir(d));) spirv += e->d_name[0] != '.';
        if (d) closedir(d);
        struct stat sb;
        {
#ifdef __ANDROID__
            extern const char *vk_pipeline_cache_file(void);  // (one file per driver: device.c)
            const char *pf = vk_pipeline_cache_file();
#else
            const char *pf = "cache/vk_pipelines.bin";
#endif
            pipelines = stat(pf, &sb) ? 0 : (long)sb.st_size;
        }
    }
    fprintf(f, "\"passport\":{");
    json_str(f, "gpu", vk_gpu_desc(), ",");
    json_str(f, "driver", vk_driver_desc(), ",");
    json_str(f, "android", prop("ro.build.version.release"), ",");
    json_str(f, "android_api", prop("ro.build.version.sdk"), ",");
    json_str(f, "model", prop("ro.product.model"), ",");
    json_str(f, "soc", prop("ro.soc.model"), ",");
    json_str(f, "apk", launcher_app_version(), ",");
    json_str(f, "commit", BENCHMARK_COMMIT, ",");  // (benchmark_commit.h: written on every build)
    json_str(f, "game_version", "1.9.0", ",");
    json_str(f, "game_code", native_on() ? "native" : "recompiled", ",");
    fprintf(f, "\"settings\":{\"fps_mode\":%d,\"res_mode\":%d,\"upscaler\":%d,\"out_lines\":%d,\"antialias\":%d,\"aspect\":%d,"
               "\"sync_lag\":%d,\"event_fps_unlock\":%d,\"touch_controls\":%d,\"show_fps\":%d},",
            g_settings.fps_mode, g_settings.res_mode, g_settings.upscaler, g_settings.out_lines, g_settings.antialias, g_settings.aspect,
            g_settings.sync_lag, g_settings.event_fps_unlock, g_settings.touch_controls, g_settings.show_fps);
    json_str(f, "shader_cache_at_start", cache_at_start, ",");
    fprintf(f, "\"cache\":{\"spirv_files\":%d,\"pipeline_bytes\":%ld},", spirv, pipelines);
    json_power(f, "power", &power, ",");
    fprintf(f, "\"pass\":\"cap%d\"},\n", target_fps);
}

static void write_report(const char *status) {
    char path[1200], tmp[1200];
    snprintf(tmp, sizeof tmp, "%s/report.json.tmp", out_dir);
    FILE *f = fopen(tmp, "w");
    if (!f) { LOG("[benchmark] can't write %s (errno %d)\n", tmp, errno); return; }
    fprintf(f, "{\"report_format\":2,\"scene_format\":1,");
    json_str(f, "status", status, ",");
    if (nscenes && !strcmp(status, "running")) {
        fprintf(f, "\"at\":{\"scene\":\"%s\",\"repeat\":%d,", scenes[cur_scene].name, cur_repeat);
        json_str(f, "step", cur_step, "},");
    }
    fprintf(f, "\"repeats\":%d,\"warmup_s\":%d,\"calm_s\":%d,\"warmup_max_s\":%d,\"window_s\":%d,\n", repeats, warmup_s, calm_s, warmup_max_s, window_s);
    fprintf(f, "\"thermal_max\":%d,\"thermal_wait_s\":%d,", thermal_max, thermal_wait_s);
    if (g_game_version == 190) json_passport(f);
    fprintf(f, "\"results\":[\n");
    for (int i = 0; i < nresults; i++) {
        const Result *r = &results[i];
        fprintf(f, "{\"scene\":\"%s\",\"repeat\":%d,", scenes[r->scene].name, r->repeat);
        json_str(f, "status", r->ok ? "ok" : "harness_error", ",");
        fprintf(f, "\"cooling_s\":%.3f,\"thermal_before\":%d,\"thermal_after\":%d,", r->cooling_s, r->thermal_before, r->thermal_after);
        if (!r->ok) {
            json_str(f, "step", r->step, ",");
            json_str(f, "reason", r->why, r->frames ? "," : i + 1 < nresults ? "},\n" : "}\n");
            if (!r->frames) continue;
        }
        fprintf(f, "\"load_s\":%.1f,\"camera_s\":%.1f,\"warmup_s\":%.1f,\"frames\":%d,\"fps\":%.2f,\"fps_min_1s\":%.2f,\"fps_max_1s\":%.2f,\"low_1pct_fps\":%.2f,\"low_01pct_fps\":%.2f,\"over_50ms\":%d,",
                r->load_s, r->camera_s, r->warmup_s, r->frames, r->fps, r->fps_min, r->fps_max, r->low1, r->low01, r->over50);
        if (!menu_run) bench_trace_json(f, &r->trace);
        json_pct(f, "game_period_ms", &r->frame);
        json_pct(f, "frame_ms", &r->frame);
        json_pct(f, "gpu_ms", &r->gpu);
        json_pct(f, "cpu_ms", &r->cpu);
        json_pct(f, "game_thread_ms", &r->game);
        json_pct(f, "render_thread_ms", &r->render);
        fprintf(f, "\"skipped_draws\":%llu,\"skipped_building\":%llu,\"shader_compiles\":%llu,\"display_hz_start\":%.1f,\"display_hz_end\":%.1f,\"camera_err_deg\":%.2f,\"moved\":%.2f,\"y_settle\":%.2f,\"y_window_start\":%.2f,\"y_window_end\":%.2f,",
                (unsigned long long)r->skipped, (unsigned long long)r->skipped_building, (unsigned long long)r->compiles, r->hz_start, r->hz_end, r->cam_err, r->moved,
                r->y_settle, r->y_start, r->y_end);
        json_power(f, "power_start", &r->start, ",");
        json_power(f, "power_end", &r->end, "");
        fprintf(f, "}%s\n", i + 1 < nresults ? "," : "");
    }
    fprintf(f, "],\n\"summary\":[\n");
    for (int s = 0; s < nscenes; s++) {  // (the repeats that ran to their end: median, and the spread as a share of it)
        double gpu[MAX_REPEATS], frame[MAX_REPEATS], lo = 0, hi = 0;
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
                scenes[s].name, n, m, m > 0 ? (hi - lo) / m * 100 : 0, median(frame, n), s + 1 < nscenes ? "," : "");
    }
    fprintf(f, "]}\n");
    fclose(f);
    snprintf(path, sizeof path, "%s/report.json", out_dir);
    rename(tmp, path);

    snprintf(tmp, sizeof tmp, "%s/report.csv.tmp", out_dir);
    if (!(f = fopen(tmp, "w"))) return;
    fprintf(f, "scene,repeat,status,step,frames,fps,frame_p50,frame_p95,frame_p99,low_1pct_fps,low_01pct_fps,over_50ms,gpu_p50,gpu_p95,gpu_p99,"
               "cpu_p50,cpu_p95,cpu_p99,skipped_draws,skipped_building,shader_compiles,warmup_s,display_hz,thermal_start,thermal_end,y_settle,y_window_start,y_window_end\n");
    for (int i = 0; i < nresults; i++) {
        const Result *r = &results[i];
        fprintf(f, "%s,%d,%s,%s,%d,%.2f,%.3f,%.3f,%.3f,%.2f,%.2f,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%llu,%llu,%llu,%.1f,%.1f,%d,%d,%.2f,%.2f,%.2f\n",
                scenes[r->scene].name, r->repeat, r->ok ? "ok" : "harness_error", r->ok ? "" : r->step, r->frames, r->fps, r->frame.p50, r->frame.p95,
                r->frame.p99, r->low1, r->low01, r->over50, r->gpu.p50, r->gpu.p95, r->gpu.p99, r->cpu.p50, r->cpu.p95, r->cpu.p99,
                (unsigned long long)r->skipped, (unsigned long long)r->skipped_building, (unsigned long long)r->compiles, r->warmup_s, r->hz_end, r->start.thermal, r->end.thermal,
                r->y_settle, r->y_start, r->y_end);
    }
    fclose(f);
    snprintf(path, sizeof path, "%s/report.csv", out_dir);
    rename(tmp, path);
}

// ------------------------------------------------------------------ the scene file
static bool parse_scenes(const char *path, char *err, size_t nerr) {
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(err, nerr, "can't read the scene file %s (errno %d)", path, errno); return false; }
    char line[256];
    int format = 0, have = 0;
    enum { HAVE_NAME = 1, HAVE_POS = 2, HAVE_TIME = 4, HAVE_WEATHER = 8, HAVE_YAW = 16, HAVE_PITCH = 32, HAVE_ALL = 63 };
    Scene *s = NULL;
    bool ok = true;
    for (int n = 1; ok && fgets(line, sizeof line, f); n++) {
        char *c = strchr(line, '#');
        if (c) *c = 0;
        char key[32], val[128];
        val[0] = 0;
        if (sscanf(line, " [%31[a-z]]", key) == 1 && !strcmp(key, "scene")) {
            if (s && have != HAVE_ALL) { snprintf(err, nerr, "scene %s: a key is missing (line %d)", s->name, n); ok = false; break; }
            if (nscenes == MAX_SCENES) { snprintf(err, nerr, "more than %d scenes", MAX_SCENES); ok = false; break; }
            s = &scenes[nscenes++];
            *s = (Scene){0};
            have = 0;
            continue;
        }
        if (sscanf(line, " %31[a-z_0-9] = %127[^\r\n]", key, val) != 2) {
            char blank[2];
            if (sscanf(line, " %1s", blank) == 1) { snprintf(err, nerr, "line %d: not key = value", n); ok = false; }
            continue;
        }
        for (size_t e = strlen(val); e && val[e - 1] == ' '; e--) val[e - 1] = 0;
        if (!s) {
            if (!strcmp(key, "format")) format = atoi(val);
            else if (!strcmp(key, "target_fps")) {
                if (!strcmp(val, "30") || !strcmp(val, "60") || !strcmp(val, "120")) target_fps = atoi(val);
                else { snprintf(err, nerr, "line %d: target_fps must be 30, 60 or 120", n); ok = false; }
            }
            else if (!strcmp(key, "repeats")) repeats = atoi(val);
            else if (!strcmp(key, "warmup_s")) warmup_s = atoi(val);
            else if (!strcmp(key, "calm_s")) calm_s = atoi(val);
            else if (!strcmp(key, "warmup_max_s")) warmup_max_s = atoi(val);
            else if (!strcmp(key, "thermal_max") || !strcmp(key, "thermal_wait_s")) {
                char *end; errno = 0; long value = strtol(val, &end, 10);
                if (errno || *end || value < -1 || value > 3600) { snprintf(err, nerr, "line %d: bad %s", n, key); ok = false; }
                else if (!strcmp(key, "thermal_max")) thermal_max = (int)value;
                else thermal_wait_s = (int)value;
            }
            else if (!strcmp(key, "window_s")) window_s = atoi(val);
            else { snprintf(err, nerr, "line %d: unknown key %s", n, key); ok = false; }
            continue;
        }
        if (!strcmp(key, "name")) {
            ok = sscanf(val, "%31[A-Za-z0-9_-]", s->name) == 1 && !strcmp(s->name, val);
            have |= HAVE_NAME;
        } else if (!strcmp(key, "pos")) {
            ok = sscanf(val, "%f %f %f", &s->pos[0], &s->pos[1], &s->pos[2]) == 3 && isfinite(s->pos[0]) && isfinite(s->pos[1]) && isfinite(s->pos[2]);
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
        } else if (!strcmp(key, "turn")) {  // (whole turns: the window ends on the scene's own angle)
            s->turn = (float)atof(val);
            ok = s->turn == 0 || fabsf(s->turn) == 360 || fabsf(s->turn) == 720;
        } else if (!strcmp(key, "title")) {
            ok = snprintf(s->title, sizeof s->title, "%s", val) < (int)sizeof s->title;
        } else if (!strcmp(key, "run")) {  // (optional) laps on a circle of this radius around pos, 12 points
            s->run = (float)atof(val);
            ok = s->run >= 3 && s->run <= 200;
        } else if (!strcmp(key, "route")) {  // (optional) laps through these points, "x z, x z, ..."; more lines: more points
            ok = strlen(val) < sizeof val - 1;  // (a longer line was cut)
            for (const char *c = val; ok && c && *c;) {
                float *q = s->nroute < MAX_ROUTE ? s->route[s->nroute++] : NULL;
                ok = q && sscanf(c, " %f %f", &q[0], &q[1]) == 2 && isfinite(q[0]) && isfinite(q[1]);
                if ((c = strchr(c, ','))) c++;
            }
        } else {
            ok = false;
        }
        if (!ok) snprintf(err, nerr, "line %d: bad %s", n, key);
    }
    fclose(f);
    if (!ok) return false;
    if (format != 1) { snprintf(err, nerr, "format %d: only format = 1 is known", format); return false; }
    if (!nscenes || have != HAVE_ALL) { snprintf(err, nerr, "no scenes, or the last one has a key missing"); return false; }
    if (repeats < 1 || repeats > MAX_REPEATS || warmup_s < 0 || warmup_s > 600 || calm_s < 0 || calm_s > 600 || warmup_max_s < warmup_s ||
        warmup_max_s > 1800 || window_s < 5 || window_s > 600) {
        snprintf(err, nerr, "repeats 1-%d, warmup_s and calm_s 0-600, warmup_max_s up to 1800 and not under warmup_s, window_s 5-600", MAX_REPEATS);
        return false;
    }
    for (Scene *q = scenes; q < scenes + nscenes; q++) {
        if (q->nroute == 1 || (q->nroute && q->run > 0)) {
            snprintf(err, nerr, "scene %s: route needs two points or more, and no run", q->name);
            return false;
        }
        if (q->turn && (q->nroute || q->run > 0)) {  // (both steer the camera)
            snprintf(err, nerr, "scene %s: turn is for a scene without route or run", q->name);
            return false;
        }
        for (; q->run > 0 && q->nroute < 12; q->nroute++) {
            double a = 2 * M_PI * q->nroute / 12;
            q->route[q->nroute][0] = q->pos[0] + (float)(q->run * sin(a)), q->route[q->nroute][1] = q->pos[2] + (float)(q->run * cos(a));
        }
        for (int i = 0; i < q->nroute; i++) q->reach = fmaxf(q->reach, hypotf(q->route[i][0] - q->pos[0], q->route[i][1] - q->pos[2]));
    }
    if (thermal_max < -1 || thermal_max > 6 || thermal_wait_s < 1 || thermal_wait_s > 3600) {
        snprintf(err, nerr, "thermal_max -1 (disabled) or 0-6; thermal_wait_s 1-3600"); return false;
    }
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
    if (menu_run) { menu_end(BENCH_FAILED, message); return; }
    nscenes = 0;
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
    fprintf(o, "\nframe_rate = %d\ntouch_controls = 0\nshow_fps = 0\naspect_asked = 1\nmenu_tip_seen = 1\n", target_fps);  // (later lines win)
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
static int good, npress;
static uint64_t skipped_t0, compiles_t0, building_t0;
static double hz_start, load_s, camera_s, warm_s;
static float pos0[3];
static double y_settle;
static Power power_start;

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
    if (!strcmp(step, "drain") && render_cpu_start && win_n > 0) {
        uint64_t stop = render_cpu_ns();
        if (stop > render_cpu_start)
            LOG("[benchmark] render thread CPU %llu ns over %d frames\n", (unsigned long long)(stop - render_cpu_start), win_n);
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
    snprintf(r->step, sizeof r->step, "reboot");
    snprintf(r->why, sizeof r->why, "guest threads did not stop within 60 s");
    LOG("[benchmark] harness_error at reboot: %s\n", r->why);
    write_report("harness_error");
    // A live guest thread still owns old game memory: do not reset it or boot another scene.
    exit(EXIT_FAILURE);
}

// In boot(), the game's code loaded, none of it running: the scene's save goes in place
void benchmark_boot(void) {
    if (menu_asked) menu_begin();
    if (!g_benchmark || menu_ended) return;
    atomic_store(&reboot_deadline, 0);
    if (g_game_version != 190) {
        char m[100];
        snprintf(m, sizeof m, "unsupported version %d.%d.%d: it runs on game version 1.9.0 only", g_game_version / 100, g_game_version / 10 % 10, g_game_version % 10);
        stop_run("unsupported_version", m);
    }
    for (;;) {
        char why[120] = "";
        hold_time = hold_weather = win_on = false;
        time_mgr = 0, state = thermal_max < 0 ? S_TITLE : S_COOL, boot_t = phase_t = press_t = event_t = 0, good = npress = 0;
        if (prepare_save(&scenes[cur_scene], why, sizeof why)) break;
        Result *r = &results[nresults++];
        *r = (Result){.scene = cur_scene, .repeat = cur_repeat};
        snprintf(r->step, sizeof r->step, "save");
        snprintf(r->why, sizeof r->why, "%s", why);
        LOG("[benchmark] %s, repeat %d: harness_error at save: %s\n", scenes[cur_scene].name, cur_repeat, why);
        next_or_exit();
    }
    if (menu_ended) return;
    LOG("[benchmark] scene %s, repeat %d: from a scratch copy of %s\n", scenes[cur_scene].name, cur_repeat, source);
    if (!menu_run) bench_trace_begin(target_fps);
    previous_long = false;
    cooling_s = 0; cool_poll = 0; thermal_before = thermal_after = -1;
    set_step(thermal_max < 0 ? "title" : "cooling");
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
    if (hold_time && time_mgr && !time_written) {  // (once: the game takes the new time; a step of 0 keeps it there)
        RDF(time_mgr + TM_NEW_TIME) = scenes[cur_scene].time;
        RDF(time_mgr + TM_STEP) = 0;
        time_written = true;
    }
    if (hold_weather) {
        int v = scenes[cur_scene].weather;
        RD8(w + W_WEATHER) = (uint8_t)v;
        RD32(w + W_WEATHER_TIMER) = 4;
        RD8(w + W_WEATHER_7D5) = 0;
        RD8(w + W_WEATHER_DEMO) = 1;
    }
}

// (vulkan/exec.c) each presented frame
void benchmark_frame(double period, double busy, double game, double render, double gpu) {
    // The GPU accumulator spans the hitch and the next frame; neither is a per-frame sample.
    bool long_frame = period > 100;
    if (previous_long) gpu = -1;
    previous_long = long_frame;
    if (long_frame || gpu <= 0) gpu = -1;
    if (!menu_run) bench_trace_frame(cur_step, win_on, period, busy, game, render, gpu);
    if (!win_on || win_n >= win_cap) return;
    float *r = win[win_n];
    r[0] = (float)period, r[1] = (float)busy, r[2] = (float)game, r[3] = (float)render, r[4] = (float)gpu;
    win_n = win_n + 1;
}

// ------------------------------------------------------------------ the sequence, each presented frame
static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static float *g_sort;
static Pct percentiles(int column) {
    int n = 0;
    for (int i = 0; i < win_n; i++)
        if (win[i][column] >= 0) g_sort[n++] = win[i][column];
    qsort(g_sort, (size_t)n, sizeof *g_sort, cmp_float);
    if (!n) return (Pct){-1, -1, -1};
    return (Pct){g_sort[(n - 1) * 50 / 100], g_sort[(n - 1) * 95 / 100], g_sort[(n - 1) * 99 / 100]};
}

// The mean of the slowest share of the frames, as a frame rate. (g_sort: the periods, in order)
static double low_fps(double share) {
    int n = win_n, k = (int)ceil(n * share);
    double sum = 0;
    if (k < 1) k = 1;
    for (int i = 0; i < k; i++) sum += g_sort[n - 1 - i];
    return sum > 0 ? 1000.0 * k / sum : 0;
}

static void next_or_exit(void) {
    if (++cur_scene == nscenes) cur_scene = 0, cur_repeat++;
    if (cur_repeat < repeats) return;
    cur_scene = menu_run ? nscenes - 1 : 0;  // (the strip over the game goes on naming the last place)
    write_report("done");
    LOG("[benchmark] done: %s/report.json\n", out_dir);
    if (menu_run) { menu_end(BENCH_DONE, ""); return; }
    exit(0);  // (the pipeline cache is kept: device.c quick_exit_handler)
}

static void end_scene(Result *r, bool ok, const char *step, const char *why) {
    hold_time = hold_weather = win_on = false;
    if (!r) {
        r = &results[nresults];
        *r = (Result){.scene = cur_scene, .repeat = cur_repeat};
    }
    if (!r->frames && !menu_run) bench_trace_finish(out_dir, scenes[cur_scene].name, cur_repeat, &r->trace);
    r->cooling_s = cooling_s; r->thermal_before = thermal_before; r->thermal_after = thermal_after;
    nresults++;
    r->ok = ok;
    if (!ok) {
        snprintf(r->step, sizeof r->step, "%s", step);
        snprintf(r->why, sizeof r->why, "%s", why);
        LOG("[benchmark] %s, repeat %d: harness_error at %s: %s\n", scenes[r->scene].name, r->repeat, step, why);
    } else {
        LOG("[benchmark] %s, repeat %d: ok, GPU p50 %.2f ms, frame p99 %.2f ms, %llu skipped for a compile, %llu compiles\n", scenes[r->scene].name, r->repeat, r->gpu.p50,
            r->frame.p99, (unsigned long long)r->skipped_building, (unsigned long long)r->compiles);
    }
    state = S_DONE;
    if (menu_run) menu_add(r);
    next_or_exit();  // (the last one ends here)
    if (!menu_run) atomic_store(&reboot_deadline, plat_now_ns() + 60000000000ull);
    cur_step = "reboot";
    if (!menu_ended) write_report("running");
    pthread_mutex_lock(&end_lock);
    if (!menu_ended) rt_request_reboot(RT_REBOOT_GAME);
    pthread_mutex_unlock(&end_lock);
}

extern uint64_t vk_skipped_total(void), vk_compiles_total(void), vk_skipped_building_total(void), vk_spirv_misses(void);

static Result *measure(void) {
    extern double vk_display_hz(void);
    Result *r = &results[nresults];
    *r = (Result){.scene = cur_scene, .repeat = cur_repeat, .load_s = load_s, .camera_s = camera_s, .warmup_s = warm_s, .frames = win_n, .start = power_start, .hz_start = hz_start};
    r->frame = percentiles(0);
    r->low1 = low_fps(0.01);  // (percentiles left the periods sorted)
    r->low01 = low_fps(0.001);
    double sum = 0;
    for (int i = 0; i < win_n; i++) {
        sum += win[i][0];
        r->over50 += win[i][0] > 50;
    }
    r->fps = sum > 0 ? 1000.0 * win_n / sum : 0;
    r->fps_min = r->fps_max = r->fps;
    double ms = 0;  // (second by second; the rest of the last one doesn't count)
    for (int i = 0, k = 0, seconds = 0; i < win_n; i++) {
        ms += win[i][0], k++;
        if (ms < 1000) continue;
        double fps = 1000.0 * k / ms;
        if (!seconds++) r->fps_min = r->fps_max = fps;
        r->fps_min = fmin(r->fps_min, fps), r->fps_max = fmax(r->fps_max, fps);
        ms = 0, k = 0;
    }
    r->cpu = percentiles(1);
    r->game = percentiles(2);
    r->render = percentiles(3);
    r->gpu = percentiles(4);
    r->skipped = vk_skipped_total() - skipped_t0;
    r->compiles = vk_compiles_total() - compiles_t0;
    r->skipped_building = vk_skipped_building_total() - building_t0;
    r->hz_end = vk_display_hz();
    read_power(&r->end);
    if (!menu_run) bench_trace_finish(out_dir, scenes[cur_scene].name, cur_repeat, &r->trace);
    return r;
}

// Link's place against the scene's: taken away (an event or the game's own warp), or off in height by more than
// Y_TOLERANCE, the reason for a harness_error at "position"
static bool off_scene(const char *when, const float *p, const Scene *s, char *why, size_t n) {
    double away = hypot(p[0] - s->pos[0], p[2] - s->pos[2]);
    if (s->nroute && state != S_CAMERA && state != S_SETTLE) {  // (on his laps: only a warp or a long fall)
        if (away < s->reach + 30 && fabs(p[1] - s->pos[1]) < 40) return false;
        snprintf(why, n, "Link off his route %s, at %.1f %.1f %.1f", when, p[0], p[1], p[2]);
        return true;
    }
    if (away > MOVE_TOLERANCE) {
        snprintf(why, n, "Link taken %.0f units away from the scene %s, to %.1f %.1f %.1f", away, when, p[0], p[1], p[2]);
        return true;
    }
    if (fabs(p[1] - s->pos[1]) <= Y_TOLERANCE) return false;
    snprintf(why, n, "Link at height %.2f %s, the scene's %.2f (tolerance %.1f): fell, swimming or on something?", p[1], when, s->pos[1], Y_TOLERANCE);
    return true;
}

// The stick that follows a turn, ey degrees behind it: no rest near it as in S_CAMERA, so the camera doesn't stop and go
static int32_t turn_stick(double ey) {
    return fabs(ey) < 0.1 ? 0 : -(int32_t)copysign(fmin(32767, 5000 + fabs(ey) * 700), ey);
}

// ------------------------------------------------------------------ a run from the menu (runtime/benchmark.h)
extern unsigned vk_background_count(void);
static float *pool[3];  // every measured frame of the run: from one to the next, its work, the GPU's (ms)
static int npool, pool_cap;
static uint64_t run_t0, shown_ns;
static _Atomic uint32_t shown;
static uint32_t shown_t0;
static double win_shown;
static int win_limit;  // (0: none, or the heat had lowered it: a higher Frame rate would not help)
bool framepace_thermal_capped(void);  // hle/framepace.c

// The sensors once a second, on a thread of its own: reading them can take a few ms, which isn't the game's to lose
static pthread_mutex_t heat_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { bool on; float soc0, soc_max, batt0, batt_max; double watts; int nwatts, thermal_max; } heat;
static struct { float pct0, pct1; bool plugged; } power_run;
static _Atomic int run_no;
static void *heat_thread(void *arg) {
    int id = (int)(intptr_t)arg;
    while (menu_run && !menu_ended && run_no == id) {
        PlatDeviceStats s;
        plat_device_stats(&s);
        pthread_mutex_lock(&heat_lock);
        if (power_run.pct0 < 0) power_run.pct0 = s.batt_pct;
        power_run.pct1 = s.batt_pct;
        power_run.plugged |= s.plugged != 0;
        if (heat.on) {
            if (heat.soc0 < 0) heat.soc0 = s.soc_temp_c;
            if (heat.batt0 < 0) heat.batt0 = s.batt_temp_c;
            heat.soc_max = fmaxf(heat.soc_max, s.soc_temp_c), heat.batt_max = fmaxf(heat.batt_max, s.batt_temp_c);
            if (s.thermal > heat.thermal_max) heat.thermal_max = s.thermal;
            if (!s.plugged && s.watts > 0.05f && s.watts < 100) heat.watts += s.watts, heat.nwatts++;
        }
        pthread_mutex_unlock(&heat_lock);
        usleep(1000000);
    }
    return NULL;
}

static void menu_window(bool start) {
    pthread_mutex_lock(&heat_lock);
    if (start) memset(&heat, 0, sizeof heat), heat.soc0 = heat.soc_max = heat.batt0 = heat.batt_max = -1, heat.thermal_max = -1;
    heat.on = start;
    pthread_mutex_unlock(&heat_lock);
    if (start) {
        target_fps = framepace_target();  // (report.json says it)
        win_limit = framepace_thermal_capped() ? 0 : target_fps;
        shown_t0 = shown, shown_ns = plat_now_ns();
        return;
    }
    double s = (plat_now_ns() - shown_ns) / 1e9;
    win_shown = s > 0 ? (shown - shown_t0) / s : 0;
}

static float at_share(const float *sorted, int n, int percent) { return n ? sorted[(int64_t)(n - 1) * percent / 100] : -1; }
static double slowest(const float *sorted, int n, double share) {
    int k = (int)fmax(1, ceil(n * share));
    double sum = 0;
    for (int i = n - k; i >= 0 && i < n; i++) sum += sorted[i];
    return sum > 0 ? 1000.0 * k / sum : 0;
}

// A place done: into the report, its frames into the run's
static void menu_add(const Result *r) {
    pthread_mutex_lock(&end_lock);
    if (menu_ended || report.n == BENCH_PLACES) { pthread_mutex_unlock(&end_lock); return; }
    const Scene *s = &scenes[r->scene];
    BenchPlace *p = &report.place[report.n++];
    *p = (BenchPlace){.ok = r->ok, .gpu = -1, .cpu = -1, .soc_start = -1, .soc_max = -1, .batt_start = -1, .batt_max = -1, .watts = -1, .thermal_max = -1};
    snprintf(p->name, sizeof p->name, "%s", s->name);
    snprintf(p->title, sizeof p->title, "%s", s->title[0] ? s->title : s->name);
    snprintf(p->why, sizeof p->why, "%s", r->why);
    if (r->ok) {
        double ms = 0;
        for (int i = 0; i < win_n; i++) ms += win[i][0];
        p->seconds = ms / 1000, p->frames = win_n;
        p->fps = r->fps, p->fps_min = r->fps_min, p->fps_max = r->fps_max, p->low1 = r->low1, p->low01 = r->low01;
        p->p50 = r->frame.p50, p->p95 = r->frame.p95, p->p99 = r->frame.p99;
        p->gpu = r->gpu.p50, p->cpu = r->cpu.p50;
        for (int i = 0; i < win_n; i++) p->stutters += win[i][0] > 2 * r->frame.p50;
        p->compiles = (int)r->compiles, p->limit = win_limit;
        if (g_settings.lsfg && win_shown > r->fps * 1.05) p->shown = win_shown;
        pthread_mutex_lock(&heat_lock);
        p->soc_start = heat.soc0, p->soc_max = heat.soc_max, p->batt_start = heat.batt0, p->batt_max = heat.batt_max;
        p->thermal_max = heat.thermal_max;
        if (heat.nwatts) p->watts = (float)(heat.watts / heat.nwatts);
        pthread_mutex_unlock(&heat_lock);
        report.ok++;
        if (npool + win_n > pool_cap) {
            int cap = npool + win_n + 8192;
            float *q[3] = {NULL};
            bool ok = true;
            for (int i = 0; i < 3; i++)
                if ((q[i] = realloc(pool[i], sizeof(float) * (size_t)cap))) pool[i] = q[i];
                else ok = false;
            if (ok) pool_cap = cap;
        }
        for (int i = 0; i < win_n && npool < pool_cap; i++, npool++)
            pool[0][npool] = win[i][0], pool[1][npool] = win[i][1], pool[2][npool] = win[i][4];
    }
    pthread_mutex_unlock(&end_lock);
}

static void menu_sum(void) {  // report.all
    BenchPlace *a = &report.all;
    *a = (BenchPlace){.ok = report.ok > 0, .gpu = -1, .cpu = -1, .soc_start = -1, .soc_max = -1, .batt_start = -1, .batt_max = -1, .watts = -1, .thermal_max = -1};
    double watts = 0, watt_s = 0, images = 0;
    for (int i = 0; i < report.n; i++) {
        const BenchPlace *p = &report.place[i];
        if (!p->ok) continue;
        a->fps_min = a->seconds > 0 ? fmin(a->fps_min, p->fps_min) : p->fps_min;
        a->fps_max = fmax(a->fps_max, p->fps_max);
        a->seconds += p->seconds, a->frames += p->frames, a->stutters += p->stutters, a->compiles += p->compiles;
        if (p->limit > a->limit) a->limit = p->limit;
        if (a->soc_start < 0) a->soc_start = p->soc_start;
        if (a->batt_start < 0) a->batt_start = p->batt_start;
        a->soc_max = fmaxf(a->soc_max, p->soc_max), a->batt_max = fmaxf(a->batt_max, p->batt_max);
        if (p->thermal_max > a->thermal_max) a->thermal_max = p->thermal_max;
        if (p->watts >= 0) watts += p->watts * p->seconds, watt_s += p->seconds;
        images += (p->shown > 0 ? p->shown : p->fps) * p->seconds;
    }
    if (watt_s > 0) a->watts = (float)(watts / watt_s);
    if (a->seconds <= 0 || !npool) return;
    a->fps = a->frames / a->seconds;
    if (images / a->seconds > a->fps * 1.05) a->shown = images / a->seconds;
    int n[3];
    for (int c = 0; c < 3; c++) {  // (-1: not known, out)
        n[c] = 0;
        for (int i = 0; i < npool; i++) if (pool[c][i] >= 0) pool[c][n[c]++] = pool[c][i];
        qsort(pool[c], (size_t)n[c], sizeof(float), cmp_float);
    }
    a->p50 = at_share(pool[0], n[0], 50), a->p95 = at_share(pool[0], n[0], 95), a->p99 = at_share(pool[0], n[0], 99);
    a->low1 = slowest(pool[0], n[0], 0.01), a->low01 = slowest(pool[0], n[0], 0.001);
    a->cpu = at_share(pool[1], n[1], 50), a->gpu = at_share(pool[2], n[2], 50);
}

// The run is over (from any thread): the report, then the start screen
static void menu_end(int status, const char *why) {
    pthread_mutex_lock(&end_lock);
    if (menu_run && !menu_ended) {
        win_on = hold_time = hold_weather = false;
        report.status = status;
        snprintf(report.why, sizeof report.why, "%s", why);
        report.took_s = (plat_now_ns() - run_t0) / 1e9;
        pthread_mutex_lock(&heat_lock);
        report.batt_start = power_run.pct0, report.batt_end = power_run.pct1, report.plugged = power_run.plugged;
        pthread_mutex_unlock(&heat_lock);
        menu_sum();
        report.id = run_no;
        menu_ended = true;
        state = S_DONE;
        LOG("[benchmark] the menu's run ended (%s%s%s): %d of %d places, %.1f fps, 1%% low %.1f\n",
            status == BENCH_DONE ? "done" : status == BENCH_STOPPED ? "stopped" : "failed", *why ? ": " : "", why, report.ok, report.of, report.all.fps, report.all.low1);
        rt_request_reboot(RT_REBOOT_TITLE);
    }
    pthread_mutex_unlock(&end_lock);
}

static uint8_t *read_rom(void *ud, const char *path, size_t *n) {
    extern uint8_t *fs_romfs_original(const char *path, size_t *size);
    (void)ud;
    return fs_romfs_original(path, n);
}

// The run's first boot: the APK's scenes, and the save they start from
static void menu_begin(void) {
    char path[1200], err[300] = "", *list = NULL;
    menu_asked = false, menu_ended = false;
    menu_run = true, g_benchmark = true;
    report = (BenchReport){.batt_start = -1, .batt_end = -1};
    run_no++;
    power_run.pct0 = power_run.pct1 = -1, power_run.plugged = false;
    npool = 0, run_t0 = plat_now_ns();
    nscenes = nresults = cur_scene = cur_repeat = 0, repeats = 1, thermal_max = -1;
    cache_at_start = "unknown";
    snprintf(out_dir, sizeof out_dir, "benchmark");
    snprintf(source, sizeof source, "benchmark/base");
    mkdir(out_dir, 0755);
    if (!rt_resource("benchmark-scenes.txt", "assets/benchmark/scenes.txt", path, sizeof path)) { menu_end(BENCH_FAILED, "the app's scene list is missing"); return; }
    if (!parse_scenes(path, err, sizeof err)) { menu_end(BENCH_FAILED, err); return; }
    report.of = nscenes;
    if (rt_resource("benchmark-save.txt", "assets/benchmark/save.txt", path, sizeof path)) {
        FILE *f = fopen(path, "rb");
        if (f && (list = calloc(1, 65536)) && fread(list, 1, 65535, f) == 0) free(list), list = NULL;
        if (f) fclose(f);
    }
    if (!list) { menu_end(BENCH_FAILED, "the app's save list is missing"); return; }
    plat_remove_tree(source);
    bool made = bench_save_make(list, read_rom, NULL, source, (uint64_t)time(NULL), err, sizeof err);
    free(list);
    if (!made) { menu_end(BENCH_FAILED, err); return; }
    LOG("[benchmark] from the menu: %d places, its save made in %.1f s\n", nscenes, (plat_now_ns() - run_t0) / 1e9);
    pthread_t t;
    if (!pthread_create(&t, NULL, heat_thread, (void *)(intptr_t)run_no)) pthread_detach(t);
}

const char *benchmark_unavailable(void) {
    if (g_benchmark && !menu_run) return "A benchmark is running.";
    if (rt_game_version() != 190) return "Needs game version 1.9.0.";
    if (g_settings.coop_enabled) return "Turn Multiplayer off first.";
    return NULL;
}
void benchmark_start(void) { if (!menu_run) menu_asked = true; }
bool benchmark_pending(void) { return menu_asked; }
bool benchmark_running(void) { return menu_run; }
void benchmark_stop(void) { menu_end(BENCH_STOPPED, ""); }
void benchmark_image_shown(void) { shown++; }
const BenchReport *benchmark_report(void) { return &report; }
const char *benchmark_save_dir(void) { return menu_run ? "benchmark/save" : NULL; }
bool benchmark_over(void) {
    if (!menu_run || !menu_ended) return false;
    menu_run = false, g_benchmark = false;
    plat_remove_tree("benchmark/save"), plat_remove_tree(source);
    return true;
}

void benchmark_progress(BenchProgress *out) {
    int i = cur_scene < nscenes ? cur_scene : 0, st = state;
    *out = (BenchProgress){.at = i + 1, .of = nscenes, .title = nscenes ? scenes[i].title : "", .left_s = -1};
    out->step = menu_ended ? "Finishing" : st == S_TITLE || st == S_DONE || st == S_COOL ? "Loading"
              : st == S_WARMUP ? "Warming up" : st == S_WINDOW || st == S_MEASURED ? "Measuring" : "Getting ready";
    if (st == S_WINDOW && !menu_ended) out->left_s = (int)fmax(0, ceil(window_s - (plat_now_ns() - phase_t) / 1e9));
}

// A scene with a route: Link runs it in laps and the camera turns to where he goes, as in play. A still picture never has
// what that costs: places coming into view, other materials, shaders not built yet. The stick is relative to the camera.
// Stopped by something for 1.5 s he jumps; stopped again, he lets go (a wall he climbs) and takes the next point.
static struct { int next, laps, blocked, stops; uint64_t check_t, press_t, log_t; uint64_t press; float from[2], last[2]; double metres; } run;
static void run_steer(const Scene *s, const float *pos, double yaw, double pitch, uint64_t t, uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    extern uint64_t renderer_present_count(void);
    double step = hypot(pos[0] - run.last[0], pos[2] - run.last[1]);
    if (step < 5) run.metres += step;
    run.last[0] = pos[0], run.last[1] = pos[2];
    double dx = s->route[run.next][0] - pos[0], dz = s->route[run.next][1] - pos[2];
    bool there = hypot(dx, dz) < 2.5;
    if (!run.check_t) run.check_t = t, run.from[0] = pos[0], run.from[1] = pos[2];
    if (t - run.check_t >= 1500000000ull) {
        bool stopped = hypot(pos[0] - run.from[0], pos[2] - run.from[1]) < 1.0;
        if (stopped) run.stops++, run.press_t = t, run.press = ++run.blocked < 2 ? 1u << 2 : 1u << 1;  // (X, then B)
        if (run.blocked >= 2) there = true;
        if (!stopped || there) run.blocked = 0;
        run.check_t = t, run.from[0] = pos[0], run.from[1] = pos[2];
    }
    if (there) {
        if (++run.next == s->nroute) run.next = 0, run.laps++;
        dx = s->route[run.next][0] - pos[0], dz = s->route[run.next][1] - pos[2];
    }
    double off = wrap180(atan2(dx, dz) * 180 / M_PI - yaw), ep = s->pitch - pitch;
    *lx = -(int32_t)(sin(off * M_PI / 180) * 32767);
    *ly = (int32_t)(cos(off * M_PI / 180) * 32767);
    if (fabs(off) > 4) *rx = -(int32_t)copysign(fmin(24000, 5000 + fabs(off) * 500), off);
    if (fabs(ep) > 3) *ry = (int32_t)copysign(fmin(32767, 11000 + fabs(ep) * 1500), ep);
    if (run.press_t && t - run.press_t < 150000000ull) *b = run.press;
    if (t - run.log_t >= 250000000ull) {
        run.log_t = t;
        LOG("[benchmark] run %llu frame %llu at %.1f %.1f %.1f yaw %.0f to %d lap %d, %.0f m, stopped %d times\n", (unsigned long long)t,
            (unsigned long long)renderer_present_count(), pos[0], pos[1], pos[2], yaw, run.next, run.laps, run.metres, run.stops);
    }
}

void benchmark_input(uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    extern bool widescreen_world_play(void);
    extern bool framepace_in_event(void);
    extern const char *fs_aoc_image(void);
    *b = 0, *lx = *ly = *rx = *ry = 0;
    if (state == S_DONE || !nscenes || menu_ended) return;
    const Scene *s = &scenes[cur_scene];
    uint64_t t = plat_now_ns();
    if (!boot_t) boot_t = t;
    if (menu_run) {  // (the app was in the background: the time there isn't the game's, and a window it cut starts over)
        static unsigned away;
        unsigned n = vk_background_count();
        if (n != away) {
            away = n;
            boot_t = t;
            if (phase_t) phase_t = t;
            if (event_t) event_t = t;
            if (state == S_WARMUP || state == S_WINDOW || state == S_MEASURED) {
                win_on = false, warm_t = calm_t = t;
                state = S_WARMUP;
                set_step("warmup");
            }
        }
    }
    double since = (t - phase_t) / 1e9;
    uint64_t pi = read_ptr(GA(PLAYER_INFO)), w = read_ptr(GA(WORLD_MGR));
    float pos[3] = {0, 0, 0};
    if (pi) pos[0] = RDF(pi + PI_POS), pos[1] = RDF(pi + PI_POS + 4), pos[2] = RDF(pi + PI_POS + 8);
    bool title = framepace_on_title(), world = widescreen_world_play(), event = framepace_in_event();
    double yaw = 0, pitch = 0, ey = 0, ep = 0;
    bool angles = cam_angles(&yaw, &pitch);
    double round = !s->turn ? 0 : state == S_WARMUP && warmup_s ? since / warmup_s : state == S_WINDOW ? since / window_s : 0;
    if (angles) ey = wrap180(s->yaw + s->turn * fmin(1, round) - yaw), ep = s->pitch - pitch;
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
            int decision = bench_cooling_check(thermal_max, power.thermal, cooling_s, thermal_wait_s);
            if (decision == -1) { end_scene(NULL, false, "cooling", "thermal status unavailable"); break; }
            if (decision == 1) {
                state = S_TITLE; boot_t = t; phase_t = t; set_step("title"); break;
            }
        }
        if ((t - phase_t) / 1e9 >= thermal_wait_s) end_scene(NULL, false, "cooling", "thermal wait timed out");
        break;
    }
    case S_TITLE:  // A on the title screen (Continue) until the game has loaded; the count starts at the first in-world frame
        // (with the DLC, a save that hasn't seen it - the menu's own never has - opens "Downloaded extra content" there,
        // and only B closes that: the third press of every six. Not in turns: B also leaves the list of saves A opens)
        if (title && t - press_t > 2000000000ull) press_t = t, npress++;
        if (title && t - press_t < 330000000ull) *b = menu_run && npress % 6 == 3 && fs_aoc_image() ? 2 : 1;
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
            memset(&run, 0, sizeof run);
            run.last[0] = pos[0], run.last[1] = pos[2];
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
        if (s->turn && angles) *rx = turn_stick(ey);
        if (s->nroute && angles) run_steer(s, pos, yaw, pitch, t, b, lx, ly, rx, ry);
        uint64_t dirty = vk_skipped_building_total() + vk_compiles_total();
        if (dirty != warm_dirty) warm_dirty = dirty, calm_t = t;
        warm_s = (t - warm_t) / 1e9;
        // (round, and on the scene's angle again; a device too slow to hold the angle starts all the same)
        bool back = !s->turn || (since >= warmup_s && fabs(ey) < 1) || warm_s >= warmup_max_s + 15;
        if (back && ((since >= warmup_s && (t - calm_t) / 1e9 >= calm_s) || warm_s >= warmup_max_s)) {
            extern double vk_display_hz(void);
            if (off_scene("at the window's start", pos, s, why, sizeof why)) { end_scene(NULL, false, "position", why); break; }
            int cap = window_s * 130 + 64;  // (more than the panel's 120 Hz could present)
            if (cap > win_cap) {
                free(win), free(g_sort);
                win = malloc(sizeof(float[5]) * (size_t)cap);
                g_sort = malloc(sizeof(float) * (size_t)cap);
                if (!win || !g_sort) { win_cap = 0; stop_run("out_of_memory", "cannot allocate the measurement window"); break; }
                win_cap = cap;
            }
            memcpy(pos0, pos, sizeof pos0);
            set_step("window");
            read_power(&power_start);
            hz_start = vk_display_hz();
            skipped_t0 = vk_skipped_total(), compiles_t0 = vk_compiles_total();
            building_t0 = vk_skipped_building_total();
            if (!strcmp(cache_at_start, "unknown")) cache_at_start = vk_spirv_misses() ? "cold" : "warm";
            render_cpu_start = render_cpu_ns();
            if (menu_run) menu_window(true);
            win_n = 0, win_on = true;
            run.metres = 0, run.stops = 0;
            phase_t = plat_now_ns();
            state = S_WINDOW;
        }
        break;
    }
    case S_WINDOW: {
        const char *bad = event ? "an event started" : !world ? "left the world" : NULL;
        char mismatch[96];
        if (s->turn && angles) *rx = turn_stick(ey);
        if (!bad && !menu_run) {  // (from the menu the limit is the player's, and it's theirs to change, with the heat too)
            int current = framepace_target();
            if (current != target_fps) {
                snprintf(mismatch, sizeof mismatch, "expected a %d fps target, got %d", target_fps, current);
                bad = mismatch;
            }
        }
        if (!bad && s->nroute && angles) run_steer(s, pos, yaw, pitch, t, b, lx, ly, rx, ry);
        if (bad) end_scene(NULL, false, "window", bad);
        else if (since >= window_s) {
            win_on = false;
            if (menu_run) menu_window(false);
            state = S_MEASURED; phase_t = t; set_step("drain");
        }
        break;
    }
    case S_MEASURED: {
        if (since < 1) break;  // drain delayed display-timing feedback for the window
        if (!win_n) { end_scene(NULL, false, "window", "no frames recorded"); break; }
        Result *r = measure();
        r->cam_err = s->nroute ? 0 : hypot(ey, ep);
        r->moved = s->nroute ? run.metres : hypot(pos[0] - pos0[0], pos[2] - pos0[2]);
        r->y_settle = y_settle, r->y_start = pos0[1], r->y_end = pos[1];
        char why[120];
        bool off_y = off_scene("at the window's end", pos, s, why, sizeof why);
        double drift = fabs(RDF(time_mgr + TM_TIME) - s->time);
        if (!angles) end_scene(r, false, "check", "the camera can't be read");
        else if (off_y) end_scene(r, false, "position", why);
        else if (s->nroute && r->moved < 2.0 * window_s) {
            snprintf(why, sizeof why, "Link ran only %.0f m, stopped %d times", r->moved, run.stops);
            end_scene(r, false, "check", why);
        }
        else if (!s->nroute && r->moved > MOVE_TOLERANCE) end_scene(r, false, "check", "Link moved in the window");
        else if (r->cam_err > (s->turn ? TURN_LAG : CAM_DRIFT)) end_scene(r, false, "check", "the camera drifted in the window");
        else if (drift > TIME_DRIFT) end_scene(r, false, "check", "the time of day didn't hold");
        else if (!w || RD8(w + W_WEATHER) != (uint8_t)s->weather) end_scene(r, false, "check", "the weather didn't hold");
        else end_scene(r, true, "", "");
        break;
    }
    case S_DONE:
        break;
    }
}
