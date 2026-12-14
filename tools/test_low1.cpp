// Host test of runtime/ui/low1.h (the performance overlay's 1% low): c++ -std=c++17 -I runtime/ui tools/test_low1.cpp
#include "low1.h"
#include <stdio.h>

static Low1 w;
static int fails;
static uint64_t t;

static void frames(int n, double ms) {
    for (int i = 0; i < n; i++) {
        t += (uint64_t)(ms * 1e6);
        low1_add(&w, t, (float)ms);
    }
}
static double mean_fps(void) {  // the window's average frame rate, as the overlay's FPS sees it
    double sum = 0;
    int n = 0;
    for (int i = 0; i < w.count; i++) {
        int j = (w.next - 1 - i + LOW1_CAP) % LOW1_CAP;
        if (t - w.end_ns[j] > LOW1_WINDOW_NS) break;
        sum += w.ms[j], n++;
    }
    return n ? 1000.0 * n / sum : NAN;
}
static void check(const char *name, float got, float want, float tol) {
    bool ok = isnan(want) ? isnan(got) : fabsf(got - want) <= tol;
    printf("%-52s 1%% low %6.2f  (want %6.2f)  avg %6.2f  %s\n", name, got, want, mean_fps(), ok ? "ok" : "FAIL");
    if (!ok) fails++;
}

int main() {
    // 1. steady near 30: the 1% low stays by the average
    low1_reset(&w), t = 0;
    frames(300, 1000.0 / 30);
    check("steady 33.3 ms, 300 frames", low1_fps(&w, t), 30.0f, 0.05f);

    // 2. the same with spikes: the average stays near 30, the 1% low drops
    low1_reset(&w), t = 0;
    for (int b = 0; b < 3; b++) frames(99, 1000.0 / 30), frames(1, 100);  // 3 spikes of 100 ms in 300 frames
    check("3 spikes of 100 ms in 300 frames (k = 3)", low1_fps(&w, t), 10.0f, 0.05f);

    // 3. under 100 frames: no value
    low1_reset(&w), t = 0;
    frames(99, 1000.0 / 30);
    check("99 frames", low1_fps(&w, t), NAN, 0);
    frames(1, 1000.0 / 30);
    check("100 frames", low1_fps(&w, t), 30.0f, 0.05f);

    // 4. the count rounded up: 150 frames -> the 2 slowest (100 and 50 ms: mean 75 -> 13.33)
    low1_reset(&w), t = 0;
    frames(148, 1000.0 / 30), frames(1, 100), frames(1, 50);
    check("150 frames, the 2 slowest averaged", low1_fps(&w, t), 1000.0f / 75, 0.05f);

    // 5. the window moves: a stutter more than 10 s ago is gone
    low1_reset(&w), t = 0;
    frames(1, 500), frames(330, 1000.0 / 30);  // (the 500 ms frame ended 11 s ago)
    check("500 ms frame 11 s ago, then steady", low1_fps(&w, t), 30.0f, 0.05f);

    // 6. more frames than the ring holds (250 fps: 2048 frames = 8.2 s): still a value, from the frames kept
    low1_reset(&w), t = 0;
    frames(3000, 4);
    check("3000 frames at 4 ms (ring full)", low1_fps(&w, t), 250.0f, 0.5f);

    // 7. a reset (background, menu, restart) empties it
    low1_reset(&w);
    check("after a reset", low1_fps(&w, t), NAN, 0);

    // 8. 60 fps with a run of hitches (a shader compile): 6 frames of 50 ms in 600
    low1_reset(&w), t = 0;
    frames(594, 1000.0 / 60), frames(6, 50);
    check("60 fps, 6 frames of 50 ms in 600", low1_fps(&w, t), 20.0f, 0.05f);

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
