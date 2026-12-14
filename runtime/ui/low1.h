// The performance overlay's 1% low (ui/perf_overlay.mm): the frame rate of the slowest 1% of the game's frames over
// the last LOW1_WINDOW_NS - 1000 / the mean of their times (ms), their count rounded up - from LOW1_MIN frames on.
// It drops with the stutters an average of 30 FPS hides. Plain C++ without the runtime, so a host test can run it
// (tools/test_low1.cpp).
#pragma once
#include <algorithm>
#include <math.h>
#include <stdint.h>

#define LOW1_CAP 2048                  // frame times kept (10 s up to ~200 fps; past that, the window is shorter)
#define LOW1_WINDOW_NS 10000000000ull  // the moving window: 10 s
#define LOW1_MIN 100                   // frames in the window before it has a value

struct Low1 {
    uint64_t end_ns[LOW1_CAP];  // each frame's end
    float ms[LOW1_CAP];         // and its time
    int next, count;
};

static inline void low1_reset(Low1 *w) { w->next = w->count = 0; }

static inline void low1_add(Low1 *w, uint64_t end_ns, float ms) {
    w->end_ns[w->next] = end_ns, w->ms[w->next] = ms;
    w->next = (w->next + 1) % LOW1_CAP;
    if (w->count < LOW1_CAP) w->count++;
}

// The 1% low of the frames that ended in the LOW1_WINDOW_NS up to now_ns; NAN with fewer than LOW1_MIN of them
static inline float low1_fps(const Low1 *w, uint64_t now_ns) {
    float v[LOW1_CAP];
    int n = 0;
    for (int i = 0; i < w->count; i++) {  // (newest first, up to the window's start)
        int j = (w->next - 1 - i + LOW1_CAP) % LOW1_CAP;
        if (now_ns - w->end_ns[j] > LOW1_WINDOW_NS) break;
        v[n++] = w->ms[j];
    }
    if (n < LOW1_MIN) return NAN;
    int k = (n + 99) / 100;  // (1% of them, rounded up)
    std::nth_element(v, v + k - 1, v + n, [](float a, float b) { return a > b; });  // (the k slowest first)
    double sum = 0;
    for (int i = 0; i < k; i++) sum += v[i];
    return sum > 0 ? (float)(1000.0 * k / sum) : NAN;
}
