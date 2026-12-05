// Unit tests of the frame generation pacer (runtime/nvn/vulkan/lsfg/lsfg_pacer.c), with the fixed multiplier the app uses
// (lsfg_present.c: target rate 0). Built and run by tools/test_lsfg_pacer.sh.
#include "../runtime/nvn/vulkan/lsfg/lsfg.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Feeds n game frames of the given intervals (seconds) from *now; returns how many of them got generated frames
static int run(lsfg_pacer *p, double *now, const float *iv, int n) {
    int gen = 0;
    for (int i = 0; i < n; i++) {
        *now += iv[i];
        lsfg_plan pl = lsfg_pacer_plan(p, 3, 2, 0, *now);
        if (pl.generations) gen++;
    }
    return gen;
}

// The game in a village on a Mali-G715 (Discord, 2026-12-05): 15-20 fps, and a frame of 100-130 ms every second or two. One
// slow frame stopped generation for a second (the pacer's stabilization), so it went on and off about once a second.
static void test_slow_frames_keep_generating(void) {
    lsfg_pacer p;
    lsfg_pacer_reset(&p);
    double now = 1.0;
    float iv[600];
    for (int i = 0; i < 600; i++) iv[i] = (i % 27 == 26) ? 0.115f : (i % 3 ? 0.052f : 0.058f);
    int gen = run(&p, &now, iv, 60);  // (warm-up: the first second waits for a steady rate)
    gen = run(&p, &now, iv + 60, 540);
    int slow = 0;
    for (int i = 60; i < 600; i++) slow += iv[i] > 0.1f;
    CHECK(gen >= 540 - slow, "an 18 fps game with a 115 ms frame every 27: %d of 540 frames generated (%d slow)", gen, slow);
}

// A real hitch (a load, a menu): a frame of more than 250 ms still stops generation until the rate is steady again
static void test_long_hitch_stabilizes(void) {
    lsfg_pacer p;
    lsfg_pacer_reset(&p);
    double now = 1.0;
    float steady[120];
    for (int i = 0; i < 120; i++) steady[i] = 1.0f / 30;
    run(&p, &now, steady, 60);
    float hitch = 0.4f;
    run(&p, &now, &hitch, 1);
    int gen = run(&p, &now, steady, 15);  // (half a second after it)
    CHECK(gen == 0, "frames generated within 0.5 s of a 400 ms hitch: %d", gen);
    gen = run(&p, &now, steady + 15, 45);  // (1.5 s after it)
    CHECK(gen >= 10, "frames generated 1-1.5 s after a 400 ms hitch: %d", gen);
}

// The game slower than 10 fps for several frames in a row: no generation (as before)
static void test_sustained_slowness_stops(void) {
    lsfg_pacer p;
    lsfg_pacer_reset(&p);
    double now = 1.0;
    float steady[60], slow[20];
    for (int i = 0; i < 60; i++) steady[i] = 1.0f / 30;
    for (int i = 0; i < 20; i++) slow[i] = 0.12f;
    run(&p, &now, steady, 60);
    int gen = run(&p, &now, slow, 20);
    CHECK(gen <= 2, "frames generated over 20 frames of 120 ms: %d", gen);
}

// A steady game: generation from the second second on, every frame
static void test_steady(void) {
    lsfg_pacer p;
    lsfg_pacer_reset(&p);
    double now = 1.0;
    float steady[120];
    for (int i = 0; i < 120; i++) steady[i] = 1.0f / 30;
    run(&p, &now, steady, 40);
    int gen = run(&p, &now, steady + 40, 80);
    CHECK(gen == 80, "a steady 30 fps game: %d of 80 frames generated", gen);
}

int main(void) {
    test_steady();
    test_slow_frames_keep_generating();
    test_long_hitch_stabilizes();
    test_sustained_slowness_stops();
    printf(failures ? "%d failed\n" : "lsfg pacer: all passed\n", failures);
    return failures != 0;
}
