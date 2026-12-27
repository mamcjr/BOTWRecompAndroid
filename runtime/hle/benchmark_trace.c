// See benchmark_perf.h and docs/BENCHMARK.md for attribution and measurement limits.
#include "../benchmark_perf.h"
#include "../rt.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>

// Cumulative snapshots and per-frame deltas follow SavageWindRecomp control_prof.c.
// See third_party/licenses/SavageWindRecomp.txt.
_Atomic uint64_t g_bench_perf[BP_COUNT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static double g_bench_budget_ms = 1000.0 / 30;
static _Atomic uint32_t g_trace_hz_x100;
static _Atomic uint64_t g_trace_vsync_ns;
static double bench_budget_eps_ms(void) {
    return g_bench_budget_ms > 0.0 ? fmin(2.0, g_bench_budget_ms * 0.06) : 0.0;
}
void bench_trace_set_target_fps(int fps) {
    pthread_mutex_lock(&lock);
    g_bench_budget_ms = fps > 0 ? 1000.0 / fps : 0.0;
    pthread_mutex_unlock(&lock);
}
void bench_trace_note_refresh(double hz, uint64_t vsync_period_ns) {
    bool vs_ok = vsync_period_ns >= 4000000ull && vsync_period_ns <= 50000000ull;
    bool hz_ok = isfinite(hz) && hz >= 20.0 && hz <= 480.0;
    if (!hz_ok && vs_ok) {
        hz = 1e9 / (double)vsync_period_ns;
        hz_ok = true;
    }
    if (hz_ok) atomic_store_explicit(&g_trace_hz_x100, (uint32_t)llround(hz * 100.0), memory_order_relaxed);
    if (vs_ok) atomic_store_explicit(&g_trace_vsync_ns, vsync_period_ns, memory_order_relaxed);
    else if (hz_ok) atomic_store_explicit(&g_trace_vsync_ns, (uint64_t)llround(1e9 / hz), memory_order_relaxed);
}
typedef struct {
    uint64_t asked, actual, c[BP_COUNT];
    uint32_t present_id;
    double ms[5], headroom, display, refresh_hz, vsync_ms;
    const char *phase;
    bool window;
    int cause;
} TraceFrame;
static TraceFrame *trace;
static int count, capacity;
static uint64_t previous[BP_COUNT], handoff;
static struct { uint32_t id; uint64_t asked, actual; } pending[256];
// Keep the extra timestamps out of the pending[] scan and the default frame allocation.
static _Atomic bool capture_stages;
typedef struct { uint64_t enqueued; BenchPresentStages stages; } StageFrame;
static uint64_t enqueued;
static BenchPresentStages queued_stages[256];
static StageFrame *frame_stages;
static int stage_capacity;

bool bench_present_stages_on(void) {
    return atomic_load_explicit(&capture_stages, memory_order_relaxed);
}

static const char *reasons[BENCH_REASONS] = {
    "pipeline_wait", "gpu_wait", "texture_decode", "texture_upload", "file_read",
    "pipeline_evict", "swapchain_acquire", "render_queue_wait", "pipeline_activity", "unknown"
};
static const char *counters[BP_COUNT] = {
    "builds", "build_ns", "build_wait_ns", "gpu_wait_ns", "texture_upload_ns", "texture_bytes",
    "bc_decode_ns", "astc_decode_ns", "file_reads", "file_bytes", "file_ns",
    "pipeline_rebuilds", "pipeline_evict_ns", "pipelines_evicted",
    "acquire_ns", "present_ns", "async_queue_ns", "async_wait_ns", "async_drain_ns"
};

void bench_trace_begin(int target_fps) {
    pthread_mutex_lock(&lock);
    g_bench_budget_ms = target_fps > 0 ? 1000.0 / target_fps : 0.0;
    count = 0;
    handoff = 0;
    enqueued = 0;
    memset(pending, 0, sizeof pending);
    const char *opt = getenv("LARECOMP_BENCHMARK_PRESENT_STAGES");
    bool capture = opt && !strcmp(opt, "1");
    if (!capture && frame_stages) {
        free(frame_stages);
        frame_stages = NULL;
        stage_capacity = 0;
    }
    atomic_store_explicit(&capture_stages, capture, memory_order_relaxed);
    for (int k = 0; k < BP_COUNT; k++) previous[k] = atomic_load_explicit(&g_bench_perf[k], memory_order_relaxed);
    pthread_mutex_unlock(&lock);
}
// Both samples are written and consumed by the presenting game thread only.
void bench_handoff(uint64_t asked) {
    handoff = asked;
    enqueued = 0;
}
void bench_present_enqueued(uint64_t asked, uint64_t when) {
    if (asked && asked == handoff) enqueued = when;
}
void bench_present_queue(uint32_t id, uint64_t asked) {
    bench_present_queue_stages(id, asked, NULL);
}
void bench_present_queue_stages(uint32_t id, uint64_t asked, const BenchPresentStages *stages) {
    pthread_mutex_lock(&lock);
    pending[id % 256].id = id;
    pending[id % 256].asked = asked;
    pending[id % 256].actual = 0;
    if (bench_present_stages_on())
        queued_stages[id % 256] = stages ? *stages : (BenchPresentStages){0};
    pthread_mutex_unlock(&lock);
}
// The driver can report a presentation before or after the game records its handoff.
static void match_present(int index, unsigned slot) {
    trace[index].actual = pending[slot].actual;
    trace[index].present_id = pending[slot].id;
    if (frame_stages) frame_stages[index].stages = queued_stages[slot];
}
void bench_present_actual(uint32_t id, uint64_t actual) {
    if (!actual) return;
    pthread_mutex_lock(&lock);
    uint64_t asked = pending[id % 256].id == id ? pending[id % 256].asked : 0;
    if (asked) pending[id % 256].actual = actual;
    // Match the game's handoff, not the render thread's later frame counter. The first frame is not sampled.
    int lo = 0, hi = count;
    while (lo < hi) { int m = (lo + hi) / 2; if (trace[m].asked < asked) lo = m + 1; else hi = m; }
    if (asked && lo < count && trace[lo].asked == asked) match_present(lo, id % 256);
    pthread_mutex_unlock(&lock);
}
void bench_trace_frame(const char *phase, bool window, double period, double cpu, double game, double render, double gpu) {
    pthread_mutex_lock(&lock);
    if (count == capacity) {
        int cap = capacity ? capacity * 2 : 4096;
        TraceFrame *p = realloc(trace, sizeof *trace * (size_t)cap);
        if (!p) FATAL("benchmark: no memory for frame diagnostics\n");
        trace = p, capacity = cap;
    }
    if (bench_present_stages_on() && capacity > stage_capacity) {
        StageFrame *p = realloc(frame_stages, sizeof *frame_stages * (size_t)capacity);
        if (!p) FATAL("benchmark: no memory for presentation timing\n");
        frame_stages = p;
        stage_capacity = capacity;
    }
    if (frame_stages) frame_stages[count] = (StageFrame){.enqueued = enqueued};
    TraceFrame *f = &trace[count++];
    uint32_t hzx = atomic_load_explicit(&g_trace_hz_x100, memory_order_relaxed);
    uint64_t vsns = atomic_load_explicit(&g_trace_vsync_ns, memory_order_relaxed);
    double rhz = hzx ? hzx / 100.0 : (vsns ? 1e9 / (double)vsns : NAN);
    double vms = vsns ? vsns / 1e6 : (hzx ? 1000.0 / (hzx / 100.0) : NAN);
    *f = (TraceFrame){.asked = handoff, .phase = phase, .window = window, .ms = {period, cpu, game, render, gpu},
                      .headroom = (g_bench_budget_ms > 0.0 && cpu >= 0 && gpu >= 0) ? g_bench_budget_ms - fmax(cpu, gpu) : NAN,
                      .display = NAN, .refresh_hz = rhz, .vsync_ms = vms, .cause = -1};
    for (int i = 0; i < 256; i++) if (handoff && pending[i].asked == handoff && pending[i].actual) {
        match_present(count - 1, i); break;
    }
    for (int k = 0; k < BP_COUNT; k++) {
        uint64_t n = atomic_load_explicit(&g_bench_perf[k], memory_order_relaxed);
        f->c[k] = n - previous[k]; previous[k] = n;
    }
    pthread_mutex_unlock(&lock);
}
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static BenchPct pct(double *v, int n) {
    if (!n) return (BenchPct){.p50 = NAN, .p95 = NAN, .p99 = NAN};
    qsort(v, (size_t)n, sizeof *v, cmp);
    return (BenchPct){v[(n - 1) * 50 / 100], v[(n - 1) * 95 / 100], v[(n - 1) * 99 / 100], n};
}
static double low_fps(const double *sorted, int n, double share) {
    if (!n || share <= 0.0) return NAN;
    int k = (int)ceil(n * share); double sum = 0;
    if (k < 1) k = 1;
    if (k > n) k = n;
    for (int i = n - k; i < n; i++) sum += sorted[i];
    return sum > 0 ? k * 1000.0 / sum : NAN;
}
// Largest-stall selection follows SavageWindRecomp tools/perf_routes.py.
// See third_party/licenses/SavageWindRecomp.txt.
static int cause(const TraceFrame *f, double baseline_wait, double base_acq_wait, double base_async_wait) {
    if (g_bench_budget_ms <= 0.0) return -1;
    if (f->ms[0] <= g_bench_budget_ms + bench_budget_eps_ms()) return -1;
    double stalls[] = {
        f->c[BP_BUILD_WAIT_NS] / 1e6,
        fmax(0, f->c[BP_GPU_WAIT_NS] / 1e6 - baseline_wait),
        (f->c[BP_BC_NS] + f->c[BP_ASTC_NS]) / 1e6,
        fmax(0, ((double)f->c[BP_TEX_NS] - f->c[BP_BC_NS] - f->c[BP_ASTC_NS]) / 1e6),
        f->c[BP_FILE_NS] / 1e6,
        f->c[BP_EVICT_NS] / 1e6,
        fmax(0, (double)(f->c[BP_ACQUIRE_NS] + f->c[BP_PRESENT_NS]) / 1e6 - base_acq_wait),
        fmax(0, (double)(f->c[BP_ASYNC_QUEUE_NS] + f->c[BP_ASYNC_WAIT_NS] + f->c[BP_ASYNC_DRAIN_NS]) / 1e6 - base_async_wait)
    };
    int best = 0;
    for (int k = 1; k < (int)(sizeof stalls / sizeof stalls[0]); k++) if (stalls[k] > stalls[best]) best = k;
    // An absolute budget (not SW's 2x median). Ignore sub-ms jitter when selecting a likely cause.
    if (stalls[best] >= fmax(0.1, (f->ms[0] - g_bench_budget_ms) * .25)) return best;
    return f->c[BP_BUILDS] ? BR_PIPELINE_ACTIVITY : BR_UNKNOWN; // background activity is correlation, not a measured stall
}
void bench_trace_finish(const char *dir, const char *scene, int repeat, BenchStats *stats) {
    pthread_mutex_lock(&lock);
    *stats = (BenchStats){
        .budget_ms = g_bench_budget_ms,
        .budget_eps_ms = bench_budget_eps_ms(),
        .refresh_hz_min = NAN,
        .refresh_hz_max = NAN,
        .display_vsync_le_1v_pct = NAN,
        .display_vsync_le_2v_pct = NAN,
        .display_vsync_le_3v_pct = NAN,
    };
    double *v = malloc(sizeof *v * (size_t)(count + 1));
    unsigned char *pair_in_win = calloc((size_t)(count + 1), 1);
    if (!v || !pair_in_win) FATAL("benchmark: no memory for diagnostics summary\n");
    int n = 0;
    for (int i = 0; i < count; i++) if (trace[i].window) v[n++] = trace[i].c[BP_GPU_WAIT_NS] / 1e6;
    BenchPct waits = pct(v, n);
    double base_wait = n ? waits.p50 : 0;
    n = 0;
    for (int i = 0; i < count; i++) if (trace[i].window) v[n++] = (double)(trace[i].c[BP_ACQUIRE_NS] + trace[i].c[BP_PRESENT_NS]) / 1e6;
    double base_acq_wait = n ? pct(v, n).p50 : 0;
    n = 0;
    for (int i = 0; i < count; i++) if (trace[i].window) v[n++] = (double)(trace[i].c[BP_ASYNC_QUEUE_NS] + trace[i].c[BP_ASYNC_WAIT_NS] + trace[i].c[BP_ASYNC_DRAIN_NS]) / 1e6;
    double base_async_wait = n ? pct(v, n).p50 : 0;
    n = 0;
    uint64_t prev_actual = 0;
    uint32_t prev_pid = 0;
    bool prev_win = false, has_prev = false;
    double prev_win_hz = 0.0;
    for (int i = 0; i < count; i++) {
        TraceFrame *f = &trace[i];
        // Measure visible hold intervals across actual presents and count SurfaceFlinger dropped/coalesced IDs explicitly.
        if (f->actual) {
            if (has_prev && f->actual > prev_actual) {
                f->display = (double)(f->actual - prev_actual) / 1e6;
                if (f->window && prev_win) {
                    pair_in_win[i] = 1;
                    if (prev_pid > 0 && f->present_id > prev_pid + 1)
                        stats->dropped_presents += (int)(f->present_id - prev_pid - 1);
                }
            }
            if (!has_prev || f->actual > prev_actual) {
                prev_actual = f->actual;
                prev_pid = f->present_id;
                prev_win = f->window;
                has_prev = true;
            }
        }
        f->cause = cause(f, base_wait, base_acq_wait, base_async_wait);
        if (!f->window) continue;
        for (int k = 0; k < BP_COUNT; k++) stats->totals[k] += f->c[k];
        if (f->cause >= 0) stats->long_frames++, stats->causes[f->cause]++;
        if (isfinite(f->headroom)) v[n++] = f->headroom;
        if (f->actual) stats->display_frames++;
        else stats->missing_display++;
        if (isfinite(f->refresh_hz) && f->refresh_hz > 0.0) {
            if (!isfinite(stats->refresh_hz_min) || f->refresh_hz < stats->refresh_hz_min)
                stats->refresh_hz_min = f->refresh_hz;
            if (!isfinite(stats->refresh_hz_max) || f->refresh_hz > stats->refresh_hz_max)
                stats->refresh_hz_max = f->refresh_hz;
            if (prev_win_hz > 0.0 && fabs(f->refresh_hz - prev_win_hz) >= 1.5)
                stats->refresh_change_count++;
            prev_win_hz = f->refresh_hz;
        }
    }
    stats->headroom = pct(v, n);
    n = 0; double sum = 0;
    int vs_n = 0;
    for (int i = 0; i < count; i++) {
        if (!pair_in_win[i] || !isfinite(trace[i].display)) continue;
        double d = trace[i].display;
        v[n++] = d;
        sum += d;
        double vm = trace[i].vsync_ms;
        if (isfinite(vm) && vm > 0.0) {
            vs_n++;
            if (d <= vm * 1.25) {
                stats->display_vsync_le_1v++;
                stats->display_vsync_le_2v++;
                stats->display_vsync_le_3v++;
            } else if (d <= vm * 2.25) {
                stats->display_vsync_le_2v++;
                stats->display_vsync_le_3v++;
            } else if (d <= vm * 3.25) {
                stats->display_vsync_le_3v++;
            } else {
                stats->display_vsync_gt_3v++;
            }
        }
    }
    stats->display = pct(v, n);
    stats->display_fps = sum > 0 ? n * 1000.0 / sum : NAN;
    stats->display_low1 = low_fps(v, n, .01); stats->display_low01 = low_fps(v, n, .001);
    double disp_limit = g_bench_budget_ms + bench_budget_eps_ms();
    for (int i = 0; i < n; i++) {
        if (g_bench_budget_ms > 0.0) {
            stats->display_over_budget += v[i] > disp_limit;
            stats->display_over_1_5x += v[i] > g_bench_budget_ms * 1.5;
            stats->display_over_2x += v[i] > g_bench_budget_ms * 2.0;
        }
        stats->display_over50 += v[i] > 50.0;
    }
    if (vs_n > 0) {
        stats->display_vsync_le_1v_pct = 100.0 * (double)stats->display_vsync_le_1v / (double)vs_n;
        stats->display_vsync_le_2v_pct = 100.0 * (double)stats->display_vsync_le_2v / (double)vs_n;
        stats->display_vsync_le_3v_pct = 100.0 * (double)stats->display_vsync_le_3v / (double)vs_n;
    }
    int win_frames = stats->display_frames + stats->missing_display;
    int extra_untraced = stats->dropped_presents > stats->missing_display ? (stats->dropped_presents - stats->missing_display) : 0;
    int denom = win_frames + extra_untraced;
    stats->display_feedback_coverage_pct = denom > 0 ? 100.0 * (double)stats->display_frames / (double)denom : 0.0;
    free(pair_in_win);
    free(v);
    char path[1200]; snprintf(path, sizeof path, "%s/frames.csv", dir);
    bool fresh = access(path, F_OK) != 0;
    FILE *out = fopen(path, "a");
    if (!out) FATAL("benchmark: cannot write frames.csv\n");
    if (fresh) {
        fprintf(out, "scene,repeat,frame,phase,window,handoff_ns,period_ms,cpu_ms,game_ms,render_ms,gpu_ms,headroom_ms,display_present_id,actual_present_ns,display_period_ms,over_budget,likely_cause");
        for (int k = 0; k < BP_COUNT; k++) fprintf(out, ",%s", counters[k]);
        fprintf(out, ",refresh_hz,vsync_ms");
        if (bench_present_stages_on())
            fputs(",present_enqueued_ns,render_present_start_ns,slot_wait_start_ns,slot_wait_end_ns,acquire_start_ns,acquire_end_ns,"
                  "submit_start_ns,submit_end_ns,present_call_ns,present_return_ns", out);
        fputc('\n', out);
    }
    for (int i = 0; i < count; i++) {
        TraceFrame *f = &trace[i];
        fprintf(out, "%s,%d,%d,%s,%d,%llu,%.6f,%.6f,%.6f,%.6f,%.6f,", scene, repeat, i, f->phase, f->window,
                (unsigned long long)f->asked, f->ms[0], f->ms[1], f->ms[2], f->ms[3], f->ms[4]);
        if (isfinite(f->headroom)) fprintf(out, "%.6f", f->headroom);
        fprintf(out, ",%u,%llu,", f->present_id, (unsigned long long)f->actual);
        if (isfinite(f->display)) fprintf(out, "%.6f", f->display);
        fprintf(out, ",%d,%s", f->cause >= 0, f->cause >= 0 ? reasons[f->cause] : "");
        for (int k = 0; k < BP_COUNT; k++) fprintf(out, ",%llu", (unsigned long long)f->c[k]);
        fputc(',', out);
        if (isfinite(f->refresh_hz)) fprintf(out, "%.2f", f->refresh_hz);
        fputc(',', out);
        if (isfinite(f->vsync_ms)) fprintf(out, "%.6f", f->vsync_ms);
        if (frame_stages) {
            const BenchPresentStages *s = &frame_stages[i].stages;
            if (s->render) {
                if (frame_stages[i].enqueued) fprintf(out, ",%llu", (unsigned long long)frame_stages[i].enqueued);
                else fputc(',', out);  // synchronous path
                fprintf(out, ",%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
                        (unsigned long long)s->render, (unsigned long long)s->slot,
                        (unsigned long long)s->slot_ready, (unsigned long long)s->acquire, (unsigned long long)s->acquired,
                        (unsigned long long)s->submit, (unsigned long long)s->submitted,
                        (unsigned long long)s->present, (unsigned long long)s->returned);
            } else fputs(",,,,,,,,,,", out);
        }
        fputc('\n', out);
    }
    if (fclose(out)) FATAL("benchmark: frames.csv write failed\n");
    pthread_mutex_unlock(&lock);
}
static void number(FILE *f, double x) { if (isfinite(x)) fprintf(f, "%.6f", x); else fputs("null", f); }
static void json_pct(FILE *f, const char *key, BenchPct p) {
    fprintf(f, "\"%s\":{\"samples\":%d,\"p50\":", key, p.samples); number(f, p.p50);
    fputs(",\"p95\":", f); number(f, p.p95); fputs(",\"p99\":", f); number(f, p.p99); fputs("},", f);
}
void bench_trace_json(FILE *f, const BenchStats *s) {
    fprintf(f, "\"budget_ms\":%.6f,\"budget_eps_ms\":%.6f,\"over_budget\":%d,", s->budget_ms, s->budget_eps_ms, s->long_frames);
    fputs("\"refresh_hz_min\":", f); number(f, s->refresh_hz_min);
    fputs(",\"refresh_hz_max\":", f); number(f, s->refresh_hz_max);
    fprintf(f, ",\"refresh_change_count\":%d,", s->refresh_change_count);
    json_pct(f, "headroom_ms", s->headroom);
    fputs("\"presentation\":{\"source\":\"VK_GOOGLE_display_timing\",", f);
    json_pct(f, "period_ms", s->display);
    fprintf(f, "\"frames\":%d,\"missing_feedback\":%d,\"dropped_presents\":%d,\"feedback_coverage_pct\":%.2f,"
               "\"vsync_le_1v\":%d,\"vsync_le_2v\":%d,\"vsync_le_3v\":%d,\"vsync_gt_3v\":%d,"
               "\"vsync_le_1v_pct\":",
            s->display_frames, s->missing_display, s->dropped_presents, s->display_feedback_coverage_pct,
            s->display_vsync_le_1v, s->display_vsync_le_2v, s->display_vsync_le_3v, s->display_vsync_gt_3v);
    number(f, s->display_vsync_le_1v_pct);
    fputs(",\"vsync_le_2v_pct\":", f); number(f, s->display_vsync_le_2v_pct);
    fputs(",\"vsync_le_3v_pct\":", f); number(f, s->display_vsync_le_3v_pct);
    fputs(",\"fps\":", f);
    number(f, s->display_fps);
    fputs(",\"low_1pct_fps\":", f); number(f, s->display_low1);
    fputs(",\"low_01pct_fps\":", f); number(f, s->display_low01);
    fprintf(f, ",\"over_budget\":%d,\"over_50ms\":%d,\"over_1_5x_budget\":%d,\"over_2x_budget\":%d},\"long_frame_causes\":{",
            s->display_over_budget, s->display_over50, s->display_over_1_5x, s->display_over_2x);
    for (int k = 0; k < BENCH_REASONS; k++) fprintf(f, "%s\"%s\":%d", k ? "," : "", reasons[k], s->causes[k]);
    fputs("},\"window_counters\":{", f);
    for (int k = 0; k < BP_COUNT; k++) fprintf(f, "%s\"%s\":%llu", k ? "," : "", counters[k], (unsigned long long)s->totals[k]);
    fputs("},", f);
}
