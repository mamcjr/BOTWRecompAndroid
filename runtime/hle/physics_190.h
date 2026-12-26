// Variable-timestep (dt) physics helpers for BOTW v1.9.0 (both Native and Recompiled execution).
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct Cpu Cpu;

static inline float phys190_clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline bool phys190_should_enable(const char *env_val, int game_version, bool framepace_active,
                                         bool codemods_active) {
    bool on = !env_val || !*env_val || atoi(env_val) != 0;
    return on && game_version == 190 && framepace_active && !codemods_active;
}

// ShieldSurf friction scaling (0x70011ea8c8): 1.0 at 30 FPS (dt=1.0), ~0.8426 at 40 FPS (dt=0.75), 0.71 at 60 FPS (dt=0.5).
static inline float phys190_shield_surf_factor(float dt) {
    float c = phys190_clamp(dt, 0.5f, 1.0f);
    return powf(0.71f, (1.0f - c) * 2.0f);
}

// SlopeSlide / player ground factor (0x7000cb01f8): 0.6 at 30 FPS (dt=1.0), 0.8 at 40 FPS (dt=0.75), 1.0 at 60 FPS (dt=0.5).
static inline float phys190_slope_slide_factor(float dt) {
    return phys190_clamp(1.0f - 0.8f * (dt - 0.5f), 0.6f, 1.0f);
}

// Camera zoom mc_zoomEnd (0x7000de8f78 / 0x7000de8f8c / 0x7000de8fd4): smooth interpolation across 30/40/60 FPS.
static inline float phys190_cam_zoom_s10(float dt) {
    float c = phys190_clamp(dt, 0.25f, 1.5f);
    return 0.01f * c * c;
}

static inline float phys190_cam_zoom_s9(float dt) {
    float t = phys190_clamp((1.0f - dt) * 2.0f, 0.0f, 1.0f);
    return 0.00125f * t;
}

static inline float phys190_cam_zoom_s1(float dt) {
    float t = phys190_clamp((1.0f - dt) * 2.0f, 0.0f, 1.0f);
    return 0.06f + (0.02875f - 0.06f) * t;
}

// VFR interval divider (0x70005830d8): w20 / (2.0 * dt), minimum 1.
static inline uint32_t phys190_interval_div(uint32_t num, float dt) {
    float c = phys190_clamp(dt, 0.25f, 2.0f);
    long v = lroundf((float)num / (2.0f * c));
    return v < 1 ? 1u : (uint32_t)v;
}

// Player/Armor cloth update cadence (0x70010bc864): 4 at 30 FPS, 5 at 40 FPS, 8 at 60 FPS.
static inline uint32_t phys190_cloth_stride(float dt) {
    float c = phys190_clamp(dt, 0.5f, 1.0f);
    long v = lroundf(4.0f / c);
    return v < 4 ? 4u : (v > 8 ? 8u : (uint32_t)v);
}

// ArrowShootMove gravity integration (0x70005ee740): scales gravity vector (gx, gy, gz) by active deltaFrame dt
// so parabolic drop matches 30 FPS console trajectories across arbitrary FPS and slow-motion multipliers.
static inline void phys190_arrow_apply_gravity(float dt, float gx, float gy, float gz,
                                               float s8_with_gx, float s9_with_gy, float s0_vz_dir,
                                               float *out_vx, float *out_vy, float *out_vz) {
    if (dt == 1.0f) {
        *out_vx = s8_with_gx;
        *out_vy = s9_with_gy;
        *out_vz = s0_vz_dir + gz;
        return;
    }
    *out_vx = (s8_with_gx - gx) + gx * dt;
    *out_vy = (s9_with_gy - gy) + gy * dt;
    *out_vz = s0_vz_dir + gz * dt;
}

#ifdef __cplusplus
extern "C" {
#endif

bool phys190_enabled(void);
float phys190_ratio(void);
float phys190_delta_frame(void);

// Returns true when handled (skip original instruction in patches.py / return 3 in native.c).
bool phys190_arrow_gravity_cpu(Cpu *c);
bool phys190_shield_surf_cpu(Cpu *c);
bool phys190_slope_slide_cpu(Cpu *c);
bool phys190_time_mult_update_cpu(Cpu *c);
bool phys190_demo_fade_cpu(Cpu *c);
bool phys190_cam_zoom_s10_cpu(Cpu *c);
bool phys190_cam_zoom_s9_cpu(Cpu *c);
bool phys190_cam_zoom_s1_cpu(Cpu *c);
bool phys190_interval_div_cpu(Cpu *c);
bool phys190_armor_cloth_stride_cpu(Cpu *c);

#ifdef __cplusplus
}
#endif
