// BOTW 1.9.0 fullscreen geometry. The matched vertex shaders map the positions below from half-unit space to clip space.
#pragma once

#include "../../lsfg_hud_common/policy.h"

static inline bool botw_hud_final_target(bool output_target, uint32_t scene_w, uint32_t scene_h,
                                         uint32_t target_w, uint32_t target_h) {
    return output_target && hud_layer_output_size(scene_w, scene_h, target_w, target_h);
}

static inline bool botw_hud_scene_triangle(const float vertices[4][3], const unsigned indices[3]) {
    static const float corners[3][2] = {{-0.5f, 0.5f}, {1.5f, 0.5f}, {-0.5f, -1.5f}};
    unsigned used = 0;
    for (unsigned i = 0; i < 3; i++) {
        if (indices[i] >= 3) return false;
        const float *p = vertices[indices[i]];
        for (unsigned j = 0; j < 3; j++)
            if (p[0] == corners[j][0] && p[1] == corners[j][1]) used |= 1u << j;
    }
    return used == 0x7;
}

static inline bool botw_hud_final_quad(const float vertices[4][3], const unsigned indices[6], bool front_ccw) {
    unsigned corners[4];
    unsigned used = 0;
    for (unsigned i = 0; i < 4; i++) {
        const float *p = vertices[i];
        if ((p[0] != -0.5f && p[0] != 0.5f) || (p[1] != -0.5f && p[1] != 0.5f) || p[2] != 0) return false;
        corners[i] = 1u << ((p[0] > 0) + 2 * (p[1] > 0));
        used |= corners[i];
    }
    if (used != 0xf) return false;
    unsigned triangle[2];
    for (unsigned i = 0; i < 2; i++) {
        unsigned a = indices[3 * i], b = indices[3 * i + 1], c = indices[3 * i + 2];
        if (a >= 4 || b >= 4 || c >= 4) return false;
        const float *p = vertices[a], *q = vertices[b], *r = vertices[c];
        float area = (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]);
        if (!area || ((area > 0) != front_ccw)) return false;
        triangle[i] = corners[a] | corners[b] | corners[c];
    }
    // The shared edge must be a diagonal, so the front-facing triangles cover the whole quad.
    unsigned shared = triangle[0] & triangle[1];
    return shared == 0x6 || shared == 0x9;
}
