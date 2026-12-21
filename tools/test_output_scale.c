// Exercise the port's scene and output scales on a 3120x1440 display without a Vulkan device.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/settings.h"
#include "../runtime/nvn/output_scale.h"
#include "../runtime/framepace.h"

Settings g_settings;
static int test_target = 120;
bool framepace_on(void) { return true; }
int framepace_target(void) { return test_target; }
int fps_mode_now(void) { return 5; }
bool vk_low_ram(void) { return false; }

static void check(int mode, int output, bool wide, int sw, int sh, int ow, int oh) {
    OutScale o;
    g_settings.res_mode = mode;
    g_settings.out_lines = output;
    output_scale(3120, 1440, wide, 0.0, 0.0, &o);
    assert(lround(o.scene_sx * 1600) == sw && lround(o.scene_sy * 900) == sh);
    assert(lround(o.sx * 1920) == ow && lround(o.sy * 1080) == oh);
}

int main(void) {
    // Invalid or zero-sized display metrics must return a finite, non-zero fallback.
    OutScale invalid = {0};
    output_scale(NAN, 1080, false, 0.0, 0.0, &invalid);
    assert(isfinite(invalid.sx) && isfinite(invalid.sy) && invalid.sx == 0.1 && invalid.sy == 0.1);
    output_scale(2400, INFINITY, false, 0.0, 0.0, &invalid);
    assert(isfinite(invalid.scene_sx) && isfinite(invalid.scene_sy) && invalid.scene_sx == 0.1 && invalid.scene_sy == 0.1);
    output_scale(0, 1080, false, 0.0, 0.0, &invalid);
    assert(invalid.sx == 0.1 && invalid.sy == 0.1);

    unsetenv("LARECOMP_SCALE");
    unsetenv("LARECOMP_WIDE_TEST");
    unsetenv("LARECOMP_OUT_LINES");
    check(1, OUT_AUTO, true, 1950, 900, 2340, 1080);
    check(RES_MATCH, 1080, true, 2340, 1080, 2340, 1080);
    check(2, 0, true, 3900, 1800, 3120, 1440);
    check(2, 1080, true, 3900, 1800, 2340, 1080);
    check(2, 0, false, 3200, 1800, 2560, 1440);

    // Extreme window dimensions must still respect Vulkan's 16384px texture limit.
    g_settings.res_mode = RES_MATCH;
    g_settings.out_lines = 0;
    output_scale(1000000000.0, 1000000000.0, true, 0.0, 0.0, &invalid);
    assert(isfinite(invalid.sx) && isfinite(invalid.sy) && isfinite(invalid.scene_sx) && isfinite(invalid.scene_sy));
    assert(invalid.sx * 1920.0 <= 16384.01 && invalid.sy * 1080.0 <= 16384.01);
    assert(invalid.scene_sx * 1920.0 <= 16384.01 && invalid.scene_sy * 1080.0 <= 16384.01);
    // Adreno 710 regression checks for the dynamic-resolution controller:
    // GPU-bound frames must lower internal resolution, while CPU-bound frames
    // must not lower it further just because total frame time is high.
    test_target = 30;
    g_settings.res_mode = RES_DYNAMIC;
    g_settings.out_lines = 720;

    // Missing GPU timestamps must not make a CPU-bound 45 ms frame lower resolution.
    // This is the Adreno 710 fallback case when timestamp queries are unavailable.
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, i * 0.045, NAN, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - 1.0) < 0.0001);

    // One valid GPU sample in a 30-frame window is insufficient evidence of a GPU bottleneck.
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 1.4 + i / 30.0, i == 1 ? 30.0 : NAN, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - 1.0) < 0.0001);

    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 2.5 + i / 30.0, 30.0, &(OutScale){0});
    double gpu_bound = output_scale_dynamic_factor();
    assert(gpu_bound < 1.0 && gpu_bound >= 0.5);

    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 3.6 + i * 0.04, 10.0, &(OutScale){0});
    double cpu_bound = output_scale_dynamic_factor();
    assert(fabs(cpu_bound - gpu_bound) < 0.0001);

    // Invalid timestamps and GPU timer samples must not poison the controller's moving averages.
    output_scale(2400, 1080, false, NAN, 30.0, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 4.9 + i / 30.0, NAN, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);

    // Driver timer sentinels and implausible query spans are not valid GPU-busy measurements.
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 5.9 + i / 30.0, 300.0, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 7.0 + i / 30.0, INFINITY, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);

    // A non-monotonic clock must clear the partial window rather than mixing two timelines.
    output_scale(2400, 1080, false, 1.0, 30.0, &(OutScale){0});
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 1.0 + i / 30.0, 10.0, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);

    // Negative timestamps and a long clock discontinuity must not contaminate the next sample window.
    output_scale(2400, 1080, false, -1.0, 30.0, &(OutScale){0});
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);
    output_scale(2400, 1080, false, 3.0, 30.0, &(OutScale){0});  // >250 ms gap: discard this sample window
    assert(fabs(output_scale_dynamic_factor() - cpu_bound) < 0.0001);
    for (int i = 1; i <= 30; i++)
        output_scale(2400, 1080, false, 3.0 + i / 30.0, 30.0, &(OutScale){0});
    double after_stall = output_scale_dynamic_factor();
    assert(after_stall < cpu_bound && after_stall >= 0.5);

    puts("output scale and dynamic-resolution checks PASS");
    return 0;
}
