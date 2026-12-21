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
    assert(cause(&f, 0) == 7);
    f.c[BP_GPU_WAIT_NS] = 12000000; assert(cause(&f, 10) == 7); assert(cause(&f, 0) == 1);
    f.c[BP_BUILD_WAIT_NS] = 15000000; assert(cause(&f, 0) == 0);
    f.c[BP_BC_NS] = 20000000; f.c[BP_TEX_NS] = 22000000; assert(cause(&f, 0) == 2);
    f = (TraceFrame){.ms = {50}, .c = {[BP_BUILDS] = 2}}; assert(cause(&f, 0) == 6);
    f.c[BP_EVICT_NS] = 10000000; assert(cause(&f, 0) == 5);
    f.ms[0] = 1000.0/30; assert(cause(&f, 0) == -1);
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
    assert(s.long_frames == 3 && s.causes[6] == 1 && s.causes[7] == 2);
    assert(s.totals[BP_BUILDS] == 2 && s.totals[BP_FILE_BYTES] == 0);
    assert(s.display.samples == 1 && fabs(s.display.p50 - 50) < 1e-9);
    assert(fabs(s.display_avg_ms - 50.0) < 1e-9);
    assert(s.headroom.samples == 2 && s.missing_display == 0 && isnan(trace[3].display));
    char path[256]; snprintf(path, sizeof path, "%s/frames.csv", dir);
    FILE *csv = fopen(path, "r"); assert(csv);
    char header[2048], row[2048];
    assert(fgets(header, sizeof header, csv) && strstr(header, ",pipelines_evicted,present_enqueued_ns,render_present_start_ns,"));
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
    assert(fgets(header, sizeof header, csv) && strstr(header, ",pipelines_evicted\n"));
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
    puts("benchmark trace PASS");
    return 0;
}
