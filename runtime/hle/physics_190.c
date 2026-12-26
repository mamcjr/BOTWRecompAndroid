// Variable-timestep (dt) physics suite for BOTW v1.9.0 (Native and Recompiled).
// Replaces discrete interval (1/2/3 -> 60/30/20 FPS) branches with continuous VFR ratio/deltaFrame scaling
// and fixes frame-rate-dependent arrow gravity at 0x70005ee740.
// Rollback: LARECOMP_PHYSICS_190=0 restores stock 1.9.0 behavior.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../codemods.h"
#include "../framepace.h"
#include "../rt.h"
#include "physics_190.h"

static inline float read_f32_reg(const Cpu *c, int reg) {
    float f = 0.0f;
    memcpy(&f, &c->v[reg], 4);
    return f;
}

static inline void write_f32_reg(Cpu *c, int reg, float f) {
    uint32_t bits = 0;
    memcpy(&bits, &f, 4);
    c->v[reg] = bits;
}

static inline bool guest_readable(uint64_t addr, uint64_t size) {
    return addr >= GUEST_LO && addr <= GUEST_HI - size;
}

bool phys190_enabled(void) {
    static int env_on = -1;
    if (env_on < 0) {
        const char *e = getenv("LARECOMP_PHYSICS_190");
        env_on = (!e || !*e || atoi(e) != 0) ? 1 : 0;
    }
    return phys190_should_enable(env_on ? "1" : "0", g_game_version, framepace_on(), g_codemods_active);
}

float phys190_ratio(void) {
    float r = framepace_vfr_ratio();
    if (!isfinite(r) || r <= 0.0f) return 1.0f;
    return phys190_clamp(r, 0.25f, 2.0f);
}

// Live ksys::VFR::getDeltaFrame(): includes active TimeSpeedMultiplier (slow motion / stasis / bullet-time)
// alongside continuous framepace ratio. Falls back to phys190_ratio() until VFR pointers are initialized.
float phys190_delta_frame(void) {
    uint64_t vfr = framepace_vfr_addr();
    if (guest_readable(vfr, 0x160)) {
        uint64_t ptr = *(const uint64_t *)(uintptr_t)(vfr + 0x108);
        if (!(ptr & 3ull) && guest_readable(ptr, 4)) {
            float df = *(const float *)(uintptr_t)ptr;
            if (isfinite(df) && df > 0.0f && df <= 4.0f) return df;
        }
    }
    return phys190_ratio();
}

bool phys190_arrow_gravity_cpu(Cpu *c) {
    if (!phys190_enabled() || !guest_readable(c->x[20], 0x120)) return false;
    float gx = *(const float *)(uintptr_t)(c->x[20] + 0x104);
    float gy = *(const float *)(uintptr_t)(c->x[20] + 0x108);
    float gz = read_f32_reg(c, 1);  // loaded from [x20, #0x10c] at 0x70005ee73c
    float s8 = read_f32_reg(c, 8);
    float s9 = read_f32_reg(c, 9);
    float s0 = read_f32_reg(c, 0);
    float dt = phys190_delta_frame();
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    phys190_arrow_apply_gravity(dt, gx, gy, gz, s8, s9, s0, &vx, &vy, &vz);
    write_f32_reg(c, 8, vx);
    write_f32_reg(c, 9, vy);
    write_f32_reg(c, 10, vz);

    static int log_arrow = -1;
    if (log_arrow < 0) log_arrow = getenv("LARECOMP_LOG_ARROW") != NULL;
    if (log_arrow) {
        float speed = *(const float *)(uintptr_t)(c->x[20] + 0xb4);
        float cd = *(const float *)(uintptr_t)(c->x[20] + 0xfc);
        LOG("[phys190:arrow] ptr=%llx dt=%.5f speed=%.4f cd=%.4f g=(%.5f,%.5f,%.5f) v=(%.5f,%.5f,%.5f)\n",
            (unsigned long long)c->x[20], dt, speed, cd, gx, gy, gz, vx, vy, vz);
    }
    return true;
}

bool phys190_shield_surf_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    float factor = phys190_shield_surf_factor(phys190_ratio());
    write_f32_reg(c, 0, factor);
    static int log_phys = -1;
    if (log_phys < 0) log_phys = getenv("LARECOMP_LOG_PHYS") != NULL;
    if (log_phys) {
        static uint64_t n;
        if (n++ % 30 == 0) LOG("[phys190:surf] dt=%.4f factor=%.5f\n", phys190_ratio(), factor);
    }
    return true;
}

bool phys190_slope_slide_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    float s8_raw = read_f32_reg(c, 8);
    float factor = phys190_slope_slide_factor(phys190_ratio());
    write_f32_reg(c, 8, s8_raw * factor);
    return true;
}

bool phys190_time_mult_update_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    // Route all FPS targets through Nintendo's continuous `s8`-scaled branch (w0 != 1 -> 0x700151d5c0)
    // instead of the 60 FPS odd/even skip branch. Caller then executes `cmp w0, #1` (`w0 = 2`).
    c->x[0] = 2;
    return true;
}

bool phys190_demo_fade_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    write_f32_reg(c, 0, phys190_ratio());
    return true;
}

bool phys190_cam_zoom_s10_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    write_f32_reg(c, 10, phys190_cam_zoom_s10(phys190_ratio()));
    return true;
}

bool phys190_cam_zoom_s9_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    write_f32_reg(c, 9, phys190_cam_zoom_s9(phys190_ratio()));
    return true;
}

bool phys190_cam_zoom_s1_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    write_f32_reg(c, 1, phys190_cam_zoom_s1(phys190_ratio()));
    return true;
}

bool phys190_interval_div_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    c->x[1] = phys190_interval_div((uint32_t)c->x[20], phys190_ratio());
    return true;
}

bool phys190_armor_cloth_stride_cpu(Cpu *c) {
    if (!phys190_enabled()) return false;
    c->x[8] = phys190_cloth_stride(phys190_ratio());
    return true;
}
