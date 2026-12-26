// No game files: classification, frame identity across the render queue, missing feedback and window isolation.
#include <assert.h>
#include <stdarg.h>
#include "../runtime/hle/benchmark_trace.c"
bool g_benchmark;
static int clock_reads;
uint64_t plat_now_ns(void) { clock_reads++; return 123; }
void rt_fatal_message(const char *format, ...) { (void)format; abort(); }
static int columns(const char *row) { int n = 1; for (; *row; row++) n += *row == ','; return n; }
int main(void) {
    int evaluated = 0;
    bench_add(BP_BUILDS, ++evaluated);
    bench_add(BP_BUILD_NS, plat_now_ns());
    assert(!evaluated && !clock_reads && !atomic_load(&g_bench_perf[BP_BUILD_NS]));
    bench_add(BP_BUILDS, 9); assert(!atomic_load(&g_bench_perf[BP_BUILDS])); assert(!bench_clock());
    assert(bench_cooling_check(1, 0, 0, 10) == 1);
    assert(bench_cooling_check(1, 2, 9.9, 10) == 0);
    assert(bench_cooling_check(1, 2, 10, 10) == -2);
    assert(bench_cooling_check(1, -1, 0, 10) == -1);
    assert(!clock_reads);
    g_benchmark = true;
    // The first boot records presentation stages: after queue admission, with feedback before the frame, and none.
    setenv("LARECOMP_BENCHMARK_PRESENT_STAGES", "1", 1);
    const BenchPresentStages sample = {210, 215, 220, 225, 230, 235, 240, 245, 250}, early = {.render = 425, .returned = 490};
    bench_add(BP_BUILDS, ++evaluated);
    assert(evaluated == 1 && atomic_load(&g_bench_perf[BP_BUILDS]) == 1);
    TraceFrame f = {.ms = {50}};
    assert(cause(&f, 0, 0, 0) == BR_UNKNOWN);
    f.c[BP_GPU_WAIT_NS] = 12000000;
    assert(cause(&f, 10, 0, 0) == BR_UNKNOWN);
    assert(cause(&f, 0, 0, 0) == BR_GPU_WAIT);
    f.c[BP_BUILD_WAIT_NS] = 15000000;
    assert(cause(&f, 0, 0, 0) == BR_PIPELINE_WAIT);
    f.c[BP_BC_NS] = 20000000; f.c[BP_TEX_NS] = 22000000;
    assert(cause(&f, 0, 0, 0) == BR_TEXTURE_DECODE);
    f = (TraceFrame){.ms = {50}, .c = {[BP_BUILDS] = 2}};
    assert(cause(&f, 0, 0, 0) == BR_PIPELINE_ACTIVITY);
    f.c[BP_EVICT_NS] = 10000000;
    assert(cause(&f, 0, 0, 0) == BR_PIPELINE_EVICT);
    f = (TraceFrame){.ms = {50}, .c = {[BP_ACQUIRE_NS] = 11000000, [BP_PRESENT_NS] = 2000000}};
    assert(cause(&f, 0, 10, 0) == BR_UNKNOWN);
    assert(cause(&f, 0, 0, 0) == BR_SWAPCHAIN_ACQUIRE);
    f = (TraceFrame){.ms = {50}, .c = {[BP_ASYNC_QUEUE_NS] = 4000000, [BP_ASYNC_DRAIN_NS] = 8000000}};
    assert(cause(&f, 0, 0, 10) == BR_UNKNOWN);
    assert(cause(&f, 0, 0, 0) == BR_RENDER_QUEUE_WAIT);
    f.ms[0] = 1000.0/30;
    assert(cause(&f, 0, 0, 0) == -1);
    f.ms[0] = 1000.0/30 + 1.5;
    assert(cause(&f, 0, 0, 0) == -1);

    // 40 FPS (25 ms budget, 1.5 ms tolerance): sub-ms jitter stays within budget; 4-VSync slip is flagged.
    bench_trace_set_target_fps(40);
    TraceFrame f40 = {.ms = {25.09}};
    assert(cause(&f40, 0, 0, 0) == -1);
    f40.ms[0] = 26.50;
    assert(cause(&f40, 0, 0, 0) == -1);
    f40.ms[0] = 33.33;
    assert(cause(&f40, 0, 0, 0) == BR_UNKNOWN);
    f40.c[BP_ASYNC_WAIT_NS] = 9000000;
    assert(cause(&f40, 0, 0, 1) == BR_RENDER_QUEUE_WAIT);
    bench_trace_begin(40);
    bench_handoff(800); bench_trace_frame("window", true, 25.09, 10, 1, 10, 20);
    bench_handoff(900); bench_trace_frame("window", true, 33.33, 10, 1, 10, 20);
    bench_handoff(1000); bench_trace_frame("window", true, 38.00, 10, 1, 10, 20);
    bench_handoff(1100); bench_trace_frame("window", true, 51.00, 10, 1, 10, 20);
    bench_present_queue(31, 800); bench_present_queue(32, 900); bench_present_queue(33, 1000); bench_present_queue(34, 1100);
    bench_present_actual(31, 3000000000ull); bench_present_actual(32, 3025090000ull);
    bench_present_actual(33, 3058420000ull); bench_present_actual(34, 3109000000ull);
    char dir40[] = "/data/local/tmp/bench-trace40-XXXXXX"; assert(mkdtemp(dir40));
    BenchStats s40; bench_trace_finish(dir40, "test40", 0, &s40);
    assert(s40.long_frames == 3 && s40.display_over_budget == 2 && s40.display_over_1_5x == 1 && s40.display_over50 == 1 && s40.display_over_2x == 1);
    char path40[256]; snprintf(path40, sizeof path40, "%s/frames.csv", dir40); unlink(path40); rmdir(dir40);

    bench_trace_begin(30);
    bench_handoff(100); bench_add(BP_FILE_BYTES, 999); bench_trace_frame("warmup", false, 50, 10, 10, 8, 25);
    bench_handoff(200); bench_present_enqueued(200, 205); bench_add(BP_BUILDS, 2); bench_trace_frame("window", true, 50, 36, 36, 10, 35);
    bench_handoff(300); bench_trace_frame("window", true, 40, 10, 10, 8, -1);
    bench_present_queue_stages(14, 400, &early); bench_present_actual(14, 1100000000);
    bench_handoff(400); bench_trace_frame("window", true, 40, 10, 10, 8, 25);
    bench_present_queue_stages(11, 200, &sample); bench_present_queue(12, 300);
    bench_present_actual(12, 1050000000); bench_present_actual(11, 1000000000);
    assert(trace[1].actual == 1000000000 && trace[2].actual == 1050000000);
    assert(trace[1].headroom < 0 && isnan(trace[2].headroom));
    assert(frame_stages[1].enqueued == 205 && frame_stages[1].stages.returned == 250);
    assert(!frame_stages[2].enqueued && !frame_stages[2].stages.render);
    assert(trace[3].actual == 1100000000 && !frame_stages[3].enqueued && frame_stages[3].stages.returned == 490);
    // A reused ring slot must not keep the stages of an earlier presentation.
    bench_present_queue(270, 900); assert(!queued_stages[14].render);
    char dir[] = "/data/local/tmp/bench-trace-XXXXXX"; assert(mkdtemp(dir));
    BenchStats s; bench_trace_finish(dir, "test", 0, &s);
    assert(s.long_frames == 3 && s.causes[BR_PIPELINE_ACTIVITY] == 1 && s.causes[BR_UNKNOWN] == 2);
    assert(s.totals[BP_BUILDS] == 2 && s.totals[BP_FILE_BYTES] == 0);
    assert(s.display.samples == 2 && fabs(s.display.p50 - 50) < 1e-9);
    assert(s.dropped_presents == 1 && fabs(s.display_feedback_coverage_pct - 75.0) < 1e-6);
    assert(s.headroom.samples == 2 && s.missing_display == 0 && fabs(trace[3].display - 50.0) < 1e-9);
    char path[256]; snprintf(path, sizeof path, "%s/frames.csv", dir);
    FILE *csv = fopen(path, "r"); assert(csv);
    char header[2048], row[2048];
    assert(fgets(header, sizeof header, csv) && strstr(header, ",async_drain_ns,refresh_hz,vsync_ms,present_enqueued_ns,render_present_start_ns,"));
    const char *stages[] = {",,,,,,,,,,\n", ",205,210,215,220,225,230,235,240,245,250\n", ",,,,,,,,,,\n", ",,425,0,0,0,0,0,0,0,490\n"};
    for (int i = 0; i < 4; i++) assert(fgets(row, sizeof row, csv) && strstr(row, stages[i]) && columns(row) == columns(header));
    assert(!fgets(row, sizeof row, csv));
    fclose(csv); unlink(path); rmdir(dir);
    unsetenv("LARECOMP_BENCHMARK_PRESENT_STAGES");
    // A new boot must discard previous presentation IDs and never reuse stale actual timestamps.
    bench_trace_begin(30); bench_handoff(500); bench_trace_frame("window", true, 40, 10, 10, 8, 25);
    bench_present_actual(11, 1200000000); assert(!trace[0].actual);
    // Without the option: no stage storage and the original columns.
    assert(!bench_present_stages_on() && !frame_stages);
    char off[] = "/data/local/tmp/bench-trace-XXXXXX"; assert(mkdtemp(off));
    bench_trace_finish(off, "off", 0, &s);
    snprintf(path, sizeof path, "%s/frames.csv", off); csv = fopen(path, "r"); assert(csv);
    assert(fgets(header, sizeof header, csv) && strstr(header, ",async_drain_ns,refresh_hz,vsync_ms\n"));
    assert(fgets(row, sizeof row, csv) && columns(row) == columns(header));
    fclose(csv); unlink(path); rmdir(off);
    // Synchronous rendering can deliver feedback before the game records its frame.
    bench_trace_begin(30);
    bench_present_queue(21, 600); bench_present_actual(21, 2000000000);
    bench_handoff(600); bench_trace_frame("window", true, 40, 10, 10, 8, 25);
    assert(trace[0].actual == 2000000000 && trace[0].present_id == 21);
    // Reused ring slots must not inherit an old presentation timestamp.
    bench_present_queue(277, 700);
    bench_handoff(700); bench_trace_frame("window", true, 40, 10, 10, 8, 25);
    assert(!trace[1].actual);
    bench_present_actual(277, 2040000000); assert(trace[1].actual == 2040000000);
    // The same 10 ms period fits at 60 fps and misses at 120, on both timelines.
    for (int fps = 60; fps <= 120; fps *= 2) {
        bench_trace_begin(fps);
        for (int i = 0; i < 2; i++) {
            bench_handoff(800 + i);
            bench_trace_frame("window", true, 10, 8, 8, 6, 9);
            bench_present_queue(30 + i, 800 + i);
            bench_present_actual(30 + i, 2000000000ull + i * 10000000ull);
        }
        char tmp[] = "/data/local/tmp/bench-rate-XXXXXX"; assert(mkdtemp(tmp));
        bench_trace_finish(tmp, "rate", 0, &s);
        assert(fabs(s.budget_ms - 1000.0 / fps) < 1e-9);
        assert(s.long_frames == (fps == 120 ? 2 : 0));
        assert(s.display_over_budget == (fps == 120 ? 1 : 0));
        assert(fabs(s.headroom.p50 - (s.budget_ms - 9)) < 1e-9);
        snprintf(path, sizeof path, "%s/frames.csv", tmp); unlink(path); rmdir(tmp);
    }

    // A >100 ms hitch frame must preserve true render_ms and gpu_ms (never masked to -1) and classify pipeline wait.
    bench_trace_set_target_fps(40);
    TraceFrame hitch = {.ms = {405.7, 415.0, 1.0, 415.0, 22.0}, .c = {[BP_BUILD_WAIT_NS] = 398000000ull}};
    assert(cause(&hitch, 0, 0, 0) == BR_PIPELINE_WAIT);
    bench_trace_begin(40);
    bench_handoff(1200);
    bench_add(BP_BUILD_WAIT_NS, 398000000ull);
    bench_trace_frame("window", true, 405.7, 415.0, 1.0, 415.0, 22.0);
    assert(fabs(trace[0].ms[3] - 415.0) < 1e-6 && fabs(trace[0].ms[4] - 22.0) < 1e-6);
    assert(trace[0].headroom < -380.0);
    bench_handoff(1300);
    bench_trace_frame("window", true, 405.7, 415.0, 1.0, 415.0, -1.0);
    assert(fabs(trace[1].ms[3] - 415.0) < 1e-6 && isnan(trace[1].headroom));
    char dir_h[] = "/data/local/tmp/bench-trace-hitch-XXXXXX"; assert(mkdtemp(dir_h));
    BenchStats sh; bench_trace_finish(dir_h, "hitch", 0, &sh);
    assert(sh.causes[BR_PIPELINE_WAIT] == 1 && sh.long_frames == 2 && sh.headroom.samples == 1);
    assert(sh.headroom.p50 < -380.0);
    char path_h[256]; snprintf(path_h, sizeof path_h, "%s/frames.csv", dir_h);
    FILE *fh = fopen(path_h, "r"); assert(fh);
    char csv_buf[1024] = ""; size_t nr = fread(csv_buf, 1, sizeof csv_buf - 1, fh); fclose(fh);
    assert(nr > 0 && strstr(csv_buf, "415.000000") != NULL && strstr(csv_buf, "22.000000") != NULL);
    unlink(path_h); rmdir(dir_h);

    // Steady 120 Hz VSync buckets (8.33 ms): <=1V, <=2V, <=3V, >3V.
    bench_trace_set_target_fps(40);
    bench_trace_note_refresh(120.0, 8333333ull);
    bench_trace_begin(40);
    uint64_t t120 = 5000000000ull;
    double d120[] = {8.333333, 8.333333, 16.666667, 25.0, 33.333333};
    for (int i = 0; i < 5; i++) {
        if (i > 0) t120 += (uint64_t)llround(d120[i] * 1e6);
        uint64_t h = 2000u + (uint64_t)i * 10u;
        bench_handoff(h);
        bench_trace_frame("window", true, d120[i], 10, 1, 10, 14);
        bench_present_queue((uint32_t)(100 + i), h);
        bench_present_actual((uint32_t)(100 + i), t120);
    }
    char dir120[] = "/data/local/tmp/bench-trace120-XXXXXX"; assert(mkdtemp(dir120));
    BenchStats s120; bench_trace_finish(dir120, "v120", 0, &s120);
    assert(s120.display_vsync_le_1v == 1 && s120.display_vsync_le_2v == 2 &&
           s120.display_vsync_le_3v == 3 && s120.display_vsync_gt_3v == 1);
    assert(fabs(s120.display_vsync_le_1v_pct - 25.0) < 1e-6 &&
           fabs(s120.display_vsync_le_3v_pct - 75.0) < 1e-6);
    assert(s120.refresh_change_count == 0 && fabs(s120.refresh_hz_min - 120.0) < 0.1 &&
           fabs(s120.refresh_hz_max - 120.0) < 0.1);
    assert(fabs(s120.display_feedback_coverage_pct - 100.0) < 1e-6);
    char path120[256]; snprintf(path120, sizeof path120, "%s/frames.csv", dir120); unlink(path120); rmdir(dir120);

    // Steady 60 Hz VSync buckets (16.67 ms): <=1V, <=2V, <=3V, >3V.
    bench_trace_set_target_fps(30);
    bench_trace_note_refresh(60.0, 16666667ull);
    bench_trace_begin(30);
    uint64_t t60 = 6000000000ull;
    double d60[] = {16.666667, 16.666667, 33.333333, 50.0, 66.666667};
    for (int i = 0; i < 5; i++) {
        if (i > 0) t60 += (uint64_t)llround(d60[i] * 1e6);
        uint64_t h = 3000u + (uint64_t)i * 10u;
        bench_handoff(h);
        bench_trace_frame("window", true, d60[i], 10, 1, 10, 14);
        bench_present_queue((uint32_t)(200 + i), h);
        bench_present_actual((uint32_t)(200 + i), t60);
    }
    char dir60[] = "/data/local/tmp/bench-trace60-XXXXXX"; assert(mkdtemp(dir60));
    BenchStats s60; bench_trace_finish(dir60, "v60", 0, &s60);
    assert(s60.display_vsync_le_1v == 1 && s60.display_vsync_le_2v == 2 &&
           s60.display_vsync_le_3v == 3 && s60.display_vsync_gt_3v == 1);
    assert(fabs(s60.display_vsync_le_3v_pct - 75.0) < 1e-6);
    assert(s60.refresh_change_count == 0 && fabs(s60.refresh_hz_min - 60.0) < 0.1);
    char path60[256]; snprintf(path60, sizeof path60, "%s/frames.csv", dir60); unlink(path60); rmdir(dir60);

    // 120 -> 60 Hz mid-window refresh change must be recorded with exact min/max/change_count.
    bench_trace_note_refresh(120.0, 8333333ull);
    bench_trace_begin(40);
    bench_handoff(4000); bench_trace_frame("window", true, 25.0, 10, 1, 10, 14);
    bench_present_queue(301, 4000); bench_present_actual(301, 7000000000ull);
    bench_trace_note_refresh(60.0, 16666667ull);
    bench_handoff(4010); bench_trace_frame("window", true, 33.3, 10, 1, 10, 14);
    bench_present_queue(302, 4010); bench_present_actual(302, 7033333333ull);
    char dir_chg[] = "/data/local/tmp/bench-trace-chg-XXXXXX"; assert(mkdtemp(dir_chg));
    BenchStats schg; bench_trace_finish(dir_chg, "chg", 0, &schg);
    assert(schg.refresh_change_count == 1 && fabs(schg.refresh_hz_min - 60.0) < 0.1 &&
           fabs(schg.refresh_hz_max - 120.0) < 0.1);
    char path_chg[256]; snprintf(path_chg, sizeof path_chg, "%s/frames.csv", dir_chg); unlink(path_chg); rmdir(dir_chg);

    // Uncapped mode (fps == 0): zero budget, zero long_frames/headroom/over_budget, valid display FPS.
    bench_trace_set_target_fps(0);
    TraceFrame funcap = {.ms = {80.0, 40.0, 40.0, 20.0, 30.0}, .c = {[BP_BUILD_WAIT_NS] = 50000000ull}};
    assert(cause(&funcap, 0, 0, 0) == -1);
    bench_trace_note_refresh(120.0, 8333333ull);
    bench_trace_begin(0);
    bench_handoff(5000); bench_add(BP_BUILD_WAIT_NS, 20000000ull);
    bench_trace_frame("window", true, 50.0, 40.0, 40.0, 20.0, 30.0);
    bench_present_queue(401, 5000); bench_present_actual(401, 8000000000ull);
    bench_handoff(5010);
    bench_trace_frame("window", true, 16.67, 10.0, 10.0, 8.0, 12.0);
    bench_present_queue(402, 5010); bench_present_actual(402, 8016666667ull);
    char dir_u[] = "/data/local/tmp/bench-trace-uncap-XXXXXX"; assert(mkdtemp(dir_u));
    BenchStats su; bench_trace_finish(dir_u, "uncap", 0, &su);
    assert(su.budget_ms == 0.0 && su.budget_eps_ms == 0.0 && su.long_frames == 0 && su.headroom.samples == 0);
    assert(su.display_over_budget == 0 && su.display_over_1_5x == 0 && su.display_over_2x == 0);
    assert(su.display.samples == 1 && fabs(su.display_fps - 60.0) < 0.5);
    char path_u[256]; snprintf(path_u, sizeof path_u, "%s/frames.csv", dir_u); unlink(path_u); rmdir(dir_u);

    // 49% dropped presents must drive feedback coverage below 95% (around ~51%).
    bench_trace_set_target_fps(40);
    bench_trace_begin(40);
    uint64_t tdrop = 9000000000ull;
    uint32_t pid_drop = 500;
    for (int i = 0; i < 100; i++) {
        uint64_t h = 6000u + (uint64_t)i * 10u;
        bench_handoff(h);
        bench_trace_frame("window", true, 25.0, 10.0, 10.0, 8.0, 14.0);
        if (i < 51) {
            pid_drop += (i == 0) ? 1u : 2u; // 1 dropped present between each visible frame -> 49 dropped total (51/100)
            bench_present_queue(pid_drop, h);
            bench_present_actual(pid_drop, tdrop);
            tdrop += 33333333ull;
        }
    }
    char dir_d[] = "/data/local/tmp/bench-trace-drop-XXXXXX"; assert(mkdtemp(dir_d));
    BenchStats sd; bench_trace_finish(dir_d, "drop", 0, &sd);
    assert(sd.display_frames == 51 && sd.missing_display == 49 && sd.dropped_presents == 50);
    assert(sd.display_feedback_coverage_pct < 52.0 && sd.display_feedback_coverage_pct < 95.0);
    char path_d[256]; snprintf(path_d, sizeof path_d, "%s/frames.csv", dir_d); unlink(path_d); rmdir(dir_d);

    bench_trace_set_target_fps(30);

    puts("benchmark trace PASS");
    return 0;
}
