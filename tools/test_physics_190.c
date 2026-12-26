// Host/Bionic unit tests for BOTW v1.9.0 variable-timestep physics formulas (runtime/hle/physics_190.h).
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "hle/physics_190.h"

static bool approx(float a, float b, float eps) {
    return fabsf(a - b) <= eps;
}

typedef struct {
    float x, y, z, apex_y, t_frames;
} ArrowSimResult;

static ArrowSimResult sim_arrow(float dt, bool scale_gravity) {
    // Realistic long-flight BOTW arrow arc: speed = 2.5, pitch = 20 deg, gy = -0.004 (~444 console frames).
    const float speed = 2.5f;
    const float pitch = 20.0f * (3.1415926535f / 180.0f);
    const float gx = 0.0f, gy = -0.004f, gz = 0.0f;
    float vx = speed * cosf(pitch);
    float vy = speed * sinf(pitch);
    float vz = 0.0f;
    float x = 0.0f, y = 0.0f, z = 0.0f, apex = 0.0f, t = 0.0f;

    for (int step = 0; step < 5000; step++) {
        // Mimic ArrowShootMove 0x70005ee6f0..0x70005ee740: normalize previous vel, multiply by scalar speed, add gravity.
        float len = sqrtf(vx * vx + vy * vy + vz * vz);
        float dx = vx / len, dy = vy / len, dz = vz / len;
        float s8 = dx * speed + gx;
        float s9 = dy * speed + gy;
        float s0 = dz * speed;
        float ovx, ovy, ovz;
        if (scale_gravity) {
            phys190_arrow_apply_gravity(dt, gx, gy, gz, s8, s9, s0, &ovx, &ovy, &ovz);
        } else {
            ovx = s8;
            ovy = s9;
            ovz = s0 + gz;
        }
        vx = ovx;
        vy = ovy;
        vz = ovz;

        float prev_x = x, prev_y = y;
        x += vx * dt;
        y += vy * dt;
        z += vz * dt;
        t += dt;
        if (y > apex) apex = y;
        if (step > 0 && y <= 0.0f) {
            float frac = prev_y / (prev_y - y);
            return (ArrowSimResult){prev_x + (x - prev_x) * frac, 0.0f, z, apex, t - dt * (1.0f - frac)};
        }
    }
    return (ArrowSimResult){x, y, z, apex, t};
}

int main(void) {
    // 0. Rollback / enable policy checks.
    assert(phys190_should_enable(NULL, 190, true, false) == true);
    assert(phys190_should_enable("", 190, true, false) == true);
    assert(phys190_should_enable("1", 190, true, false) == true);
    assert(phys190_should_enable("0", 190, true, false) == false);
    assert(phys190_should_enable("1", 182, true, false) == false);
    assert(phys190_should_enable("1", 190, false, false) == false);
    assert(phys190_should_enable("1", 190, true, true) == false);

    // 1. Arrow trajectory parity across 30 FPS (dt=1.0), 40 FPS (dt=0.75), 60 FPS (dt=0.5),
    //    and 120 FPS (dt=0.25). Unscaled gravity at 60 FPS drops 50% short; scaled matches within < 0.25%.
    ArrowSimResult r30 = sim_arrow(1.0f, true);
    ArrowSimResult r40 = sim_arrow(0.75f, true);
    ArrowSimResult r60 = sim_arrow(0.5f, true);
    ArrowSimResult r120 = sim_arrow(0.25f, true);
    ArrowSimResult bad60 = sim_arrow(0.5f, false);

    float bad_err = fabsf(bad60.x - r30.x) / r30.x;
    float err40 = fabsf(r40.x - r30.x) / r30.x;
    float err60 = fabsf(r60.x - r30.x) / r30.x;
    float err120 = fabsf(r120.x - r30.x) / r30.x;
    printf("arrow range: 30fps=%.3f, 40fps=%.3f (err=%.3f%%), 60fps=%.3f (err=%.3f%%), 120fps=%.3f (err=%.3f%%), unscaled60=%.3f (err=%.1f%%)\n",
           r30.x, r40.x, err40 * 100.0f, r60.x, err60 * 100.0f, r120.x, err120 * 100.0f, bad60.x, bad_err * 100.0f);
    fflush(stdout);
    assert(bad_err > 0.45f);
    assert(err40 < 0.001f);
    assert(err60 < 0.002f);
    assert(err120 < 0.003f);
    assert(fabsf(r40.t_frames - r30.t_frames) / r30.t_frames < 0.002f);
    assert(fabsf(r60.t_frames - r30.t_frames) / r30.t_frames < 0.002f);

    // 2. ShieldSurf factor (continuous between 1.0 @ 30 FPS and 0.71 @ 60 FPS, clamped outside).
    assert(approx(phys190_shield_surf_factor(1.0f), 1.0f, 1e-5f));
    assert(approx(phys190_shield_surf_factor(1.5f), 1.0f, 1e-5f));
    assert(approx(phys190_shield_surf_factor(0.75f), sqrtf(0.71f), 1e-5f));
    assert(approx(phys190_shield_surf_factor(0.5f), 0.71f, 1e-5f));
    assert(approx(phys190_shield_surf_factor(0.2f), 0.71f, 1e-5f));

    // 3. SlopeSlide factor (0.6 @ 30 FPS, 0.8 @ 40 FPS, 1.0 @ 60 FPS).
    assert(approx(phys190_slope_slide_factor(1.0f), 0.6f, 1e-5f));
    assert(approx(phys190_slope_slide_factor(0.75f), 0.8f, 1e-5f));
    assert(approx(phys190_slope_slide_factor(0.5f), 1.0f, 1e-5f));
    assert(approx(phys190_slope_slide_factor(1.5f), 0.6f, 1e-5f));
    assert(approx(phys190_slope_slide_factor(0.1f), 1.0f, 1e-5f));

    // 4. Camera zoom mc_zoomEnd curves.
    assert(approx(phys190_cam_zoom_s10(1.0f), 0.01f, 1e-6f));
    assert(approx(phys190_cam_zoom_s10(0.75f), 0.005625f, 1e-6f));
    assert(approx(phys190_cam_zoom_s10(0.5f), 0.0025f, 1e-6f));
    assert(approx(phys190_cam_zoom_s9(1.0f), 0.0f, 1e-6f));
    assert(approx(phys190_cam_zoom_s9(0.75f), 0.000625f, 1e-6f));
    assert(approx(phys190_cam_zoom_s9(0.5f), 0.00125f, 1e-6f));
    assert(approx(phys190_cam_zoom_s1(1.0f), 0.06f, 1e-6f));
    assert(approx(phys190_cam_zoom_s1(0.75f), 0.044375f, 1e-6f));
    assert(approx(phys190_cam_zoom_s1(0.5f), 0.02875f, 1e-6f));

    // 5. Interval divider & Armor cloth stride.
    assert(phys190_interval_div(10, 1.0f) == 5);
    assert(phys190_interval_div(10, 0.75f) == 7);
    assert(phys190_interval_div(10, 0.5f) == 10);
    assert(phys190_interval_div(30, 0.75f) == 20);
    assert(phys190_cloth_stride(1.0f) == 4);
    assert(phys190_cloth_stride(0.75f) == 5);
    assert(phys190_cloth_stride(0.5f) == 8);

    printf("test_physics_190: all tests passed!\n");
    return 0;
}
