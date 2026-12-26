// Unit tests for runtime/hle/benchmark_core.h (FPS=0, dynamic win[], cache classification,
// power accumulation, DVFS stability warmup, window validity, scene parser, env contamination).
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hle/benchmark_core.h"

static void test_parse_target_fps(void) {
    assert(bench_parse_target_fps_str("0", 30) == 0);
    assert(bench_parse_target_fps_str("uncapped", 30) == 0);
    assert(bench_parse_target_fps_str("  Uncapped \n", 40) == 0);
    assert(bench_parse_target_fps_str("40", 30) == 40);
    assert(bench_parse_target_fps_str("  120  ", 30) == 120);
    assert(bench_parse_target_fps_str("300", 30) == 300);
    assert(bench_parse_target_fps_str(NULL, 40) == 40);
    assert(bench_parse_target_fps_str("", 40) == 40);
    assert(bench_parse_target_fps_str("-1", 40) == 40);
    assert(bench_parse_target_fps_str("301", 40) == 40);
    assert(bench_parse_target_fps_str("abc", 40) == 40);
    assert(bench_parse_target_fps_str("40ms", 40) == 40);
}

typedef struct {
    BenchWinBuf *b;
    int count;
} WinPushArg;

static void *win_push_worker(void *arg) {
    WinPushArg *w = (WinPushArg *)arg;
    for (int i = 0; i < w->count; i++) {
        float period = 7.0f + (float)(i % 100) * 0.05f;
        assert(bench_win_push(w->b, period, period * 0.6f, 2.0f, period * 0.5f, (i % 10 == 0) ? -1.0f : 5.5f));
    }
    return NULL;
}

static void test_dynamic_win_and_low_fps(void) {
    BenchWinBuf b;
    assert(bench_win_init(&b, 128));
    // Push > 8000 samples (>130 FPS for 60s) from producer thread while reader computes percentiles concurrently.
    pthread_t th;
    WinPushArg arg = {&b, 8500};
    assert(pthread_create(&th, NULL, win_push_worker, &arg) == 0);
    for (int iter = 0; iter < 50; iter++) {
        int vn = 0;
        BenchWinPct p = bench_win_percentiles(&b, 4, &vn);
        if (vn > 0) assert(p.p50 >= 5.0 && p.p99 >= p.p50);
    }
    assert(pthread_join(th, NULL) == 0);
    assert(atomic_load(&b.count) == 8500);
    assert(b.cap >= 8500);

    int vn_period = 0;
    BenchWinPct pp = bench_win_percentiles(&b, 0, &vn_period);
    assert(vn_period == 8500 && pp.p50 >= 7.0 && pp.p95 >= pp.p50 && pp.p99 >= pp.p95);

    int vn_gpu = 0;
    BenchWinPct pg = bench_win_percentiles(&b, 4, &vn_gpu);
    assert(vn_gpu == 8500 - 850 && fabs(pg.p50 - 5.5) < 1e-5);

    // Low-FPS bounds safety & accuracy.
    float small[] = {10.0f, 20.0f, 50.0f};
    assert(bench_win_low_fps(NULL, 3, 0.01) == 0.0);
    assert(bench_win_low_fps(small, 0, 0.01) == 0.0);
    assert(bench_win_low_fps(small, 3, 0.0) == 0.0);
    // k = ceil(3 * 0.01) = 1 -> slowest sample 50.0 ms -> 20.0 FPS.
    assert(fabs(bench_win_low_fps(small, 3, 0.01) - 20.0) < 1e-6);
    // share > 1.0 clamps cleanly to k = n = 3 (total 80 ms -> 37.5 FPS).
    assert(fabs(bench_win_low_fps(small, 3, 2.0) - (3000.0 / 80.0)) < 1e-6);

    bench_win_reset(&b);
    assert(atomic_load(&b.count) == 0);
    bench_win_destroy(&b);
}

static void touch_file(const char *dir, const char *name) {
    char p[256];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w");
    assert(f);
    fputs("x", f);
    fclose(f);
}

static void test_cache_count_and_classify(void) {
    char dir[] = "/data/local/tmp/bench-spv-XXXXXX";
    assert(mkdtemp(dir));
    touch_file(dir, "a.spv");
    touch_file(dir, "b.spv");
    touch_file(dir, "a.fp16.spv");
    touch_file(dir, "a.smeta");
    touch_file(dir, "b.smeta");
    touch_file(dir, "notes.txt");

    int base = -1, fp16 = -1, smeta = -1;
    bench_count_spirv_dir(dir, &base, &fp16, &smeta);
    assert(base == 2 && fp16 == 1 && smeta == 2);

    const char *names[] = {"a.spv", "b.spv", "a.fp16.spv", "a.smeta", "b.smeta", "notes.txt"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char p[256];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        unlink(p);
    }
    rmdir(dir);

    const char *sp = NULL, *pc = NULL, *comb = NULL;
    // Disabled dominates individually and forces combined = "cold".
    bench_classify_cache(true, false, 100, 100, 0, 1048576u, &sp, &pc, &comb);
    assert(!strcmp(sp, "disabled") && !strcmp(pc, "warm") && !strcmp(comb, "cold"));

    // Cold when base_spv == 0 or hits < misses.
    bench_classify_cache(false, false, 0, 0, 0, 1048576u, &sp, &pc, &comb);
    assert(!strcmp(sp, "cold") && !strcmp(pc, "warm") && !strcmp(comb, "cold"));
    bench_classify_cache(false, false, 100, 10, 20, 1048576u, &sp, &pc, &comb);
    assert(!strcmp(sp, "cold") && !strcmp(comb, "cold"));

    // Warm when hits>=20 & misses<=2%, AND pipeline cache >= 64 KiB.
    bench_classify_cache(false, false, 500, 200, 2, 262144u, &sp, &pc, &comb);
    assert(!strcmp(sp, "warm") && !strcmp(pc, "warm") && !strcmp(comb, "warm"));

    // Partial when pipeline cache is small (< 64 KiB) or SPIR-V misses > 2%.
    bench_classify_cache(false, false, 500, 200, 0, 16384u, &sp, &pc, &comb);
    assert(!strcmp(sp, "warm") && !strcmp(pc, "partial") && !strcmp(comb, "partial"));
    bench_classify_cache(false, false, 500, 15, 3, 262144u, &sp, &pc, &comb);
    assert(!strcmp(sp, "partial") && !strcmp(pc, "warm") && !strcmp(comb, "partial"));
}

static void test_power_accum(void) {
    BenchPowerAccum a;
    bench_power_accum_init(&a);
    bench_power_accum_sample(&a, 0, 4.5f);
    bench_power_accum_sample(&a, 0, 5.5f);
    bench_power_accum_sample(&a, 0, NAN);
    double mw = 0, ej = 0, mpf = 0;
    bench_power_accum_finish(&a, 30.0, 1200, &mw, &ej, &mpf);
    assert(a.samples == 3 && a.valid_samples == 2 && !a.usb_confounded);
    assert(fabs(mw - 5.0) < 1e-9 && fabs(ej - 150.0) < 1e-9 && fabs(mpf - 125.0) < 1e-9);

    // Any plugged > 0 sample poisons window as USB-confounded -> NAN (JSON null).
    bench_power_accum_sample(&a, 2, 3.0f);
    bench_power_accum_finish(&a, 30.0, 1200, &mw, &ej, &mpf);
    assert(a.usb_confounded && isnan(mw) && isnan(ej) && isnan(mpf));
}

static void test_dvfs_warmup(void) {
    BenchDvfsWarmup d;
    bench_dvfs_warmup_init(&d, 10, 3.0);
    assert(!d.stable);

    // First 6s at 28 ms, next 6s dropping to 25 ms (>3% change): not stable yet.
    double t = 0.0;
    for (int i = 0; i < 60; i++) {
        bench_dvfs_warmup_frame(&d, t, 28.0);
        t += 0.1;
    }
    assert(!d.stable);
    for (int i = 0; i < 60; i++) {
        bench_dvfs_warmup_frame(&d, t, 25.0);
        t += 0.1;
    }
    assert(!d.stable);
    // Out-of-range hitch (>200 ms) ignored; steady 25.2 ms (~0.8% delta) stabilizes after >=10s.
    bench_dvfs_warmup_frame(&d, t, 350.0);
    for (int i = 0; i < 120; i++) {
        bench_dvfs_warmup_frame(&d, t, 25.15);
        t += 0.1;
    }
    assert(d.stable);
}

static void test_window_validity(void) {
    BenchValidity v = bench_eval_window_validity(
        true, 120.0, 120.0, 0, 120.0, 120.0, 99.5, 0,
        true, 100.0f, 100.5f, 2.0, 0.1, 1.0, 0.0f, 0.2, 1.0, 15.0, 0.5, 5.0, true, true);
    assert(v.ok && !strcmp(v.status, "ok"));

    v = bench_eval_window_validity(
        true, 120.0, 60.0, 1, 60.0, 120.0, 99.5, 0,
        true, 100.0f, 100.5f, 2.0, 0.1, 1.0, 0.0f, 0.2, 1.0, 15.0, 0.5, 5.0, true, true);
    assert(!v.ok && !strcmp(v.status, "invalid_refresh_change"));

    v = bench_eval_window_validity(
        true, 120.0, 120.0, 0, 120.0, 120.0, 94.9, 5,
        true, 100.0f, 100.5f, 2.0, 0.1, 1.0, 0.0f, 0.2, 1.0, 15.0, 0.5, 5.0, true, true);
    assert(!v.ok && !strcmp(v.status, "low_feedback_coverage"));

    // Boundary 95.0% passes; disabled display timing also passes regardless of coverage.
    v = bench_eval_window_validity(
        true, 120.0, 120.0, 0, 120.0, 120.0, 95.0, 0,
        true, 100.0f, 100.5f, 2.0, 0.1, 1.0, 20.0f, 12.0, 1.0, 15.0, 0.5, 5.0, true, true);
    assert(v.ok && !strcmp(v.status, "ok"));

    // Pan drift > pan_cam_tol triggers harness_error.
    v = bench_eval_window_validity(
        false, 60.0, 60.0, 0, 60.0, 60.0, 0.0, 0,
        true, 100.0f, 100.5f, 2.0, 0.1, 1.0, 20.0f, 16.0, 1.0, 15.0, 0.5, 5.0, true, true);
    assert(!v.ok && !strcmp(v.status, "harness_error") && !strcmp(v.step, "check"));
}

static void test_scene_parser_and_env_diag(void) {
    const char *good =
        "format = 1\n"
        "repeats = 2\n"
        "warmup_s = 25\n"
        "calm_s = 15\n"
        "warmup_max_s = 90\n"
        "window_s = 30\n"
        "dvfs_stable_s = 10\n"
        "dvfs_stable_pct = 3.0\n"
        "screenshot = 1\n"
        "[scene]\n"
        "name = kakariko-day\n"
        "pos = 1810.0 218.5 995.0\n"
        "time = 150\n"
        "weather = 0\n"
        "yaw = 45.0\n"
        "pitch = 5.0\n"
        "pan_deg_per_s = 12.5\n";
    BenchConfig cfg;
    char err[160] = "";
    assert(bench_parse_scenes_buf(good, &cfg, err, sizeof err));
    assert(cfg.repeats == 2 && cfg.dvfs_stable_s == 10 && fabs(cfg.dvfs_stable_pct - 3.0) < 1e-6);
    assert(cfg.screenshot == true && cfg.nscenes == 1);
    assert(!strcmp(cfg.scenes[0].name, "kakariko-day") && fabs(cfg.scenes[0].pan_deg_per_s - 12.5f) < 1e-5f);

    const char *bad_pan =
        "format = 1\n[scene]\nname = x\npos = 0 0 0\ntime = 120\nweather = 0\nyaw = 0\npitch = 0\npan_deg_per_s = 300\n";
    assert(!bench_parse_scenes_buf(bad_pan, &cfg, err, sizeof err));

    // Env contamination checks: LARECOMP_PASS_RING=0 is clean, =1 or LARECOMP_VK_PROF=1 or log_file is contaminated.
    unsetenv("LARECOMP_PASS_RING");
    unsetenv("LARECOMP_VK_PROF");
    unsetenv("LARECOMP_MALI_DIAG");
    BenchEnvDiag ed;
    bench_collect_env_diag(false, &ed);
    assert(!ed.contaminated && ed.count == 0);

    setenv("LARECOMP_PASS_RING", "0", 1);
    bench_collect_env_diag(false, &ed);
    assert(!ed.contaminated && ed.count == 0);

    setenv("LARECOMP_PASS_RING", "1", 1);
    setenv("LARECOMP_VK_PROF", "1", 1);
    bench_collect_env_diag(true, &ed);
    assert(ed.contaminated && ed.count == 3);
    unsetenv("LARECOMP_PASS_RING");
    unsetenv("LARECOMP_VK_PROF");
}

int main(void) {
    test_parse_target_fps();
    test_dynamic_win_and_low_fps();
    test_cache_count_and_classify();
    test_power_accum();
    test_dvfs_warmup();
    test_window_validity();
    test_scene_parser_and_env_diag();
    printf("PASS test_benchmark_core (all assertions)\n");
    return 0;
}
