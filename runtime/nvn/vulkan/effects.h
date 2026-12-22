// Video > Effects (settings.h: bloom, depth_of_field, ambient_occlusion, local_lights, light_shafts): the draws of BOTW's
// post effects, known by their fragment shader's hash (vulkan/exec.c's: the first 0x200 bytes of its code). The hashes
// and the bloom's targets are SavageWindRecomp's (runtime/nvn/vulkan/exec.c and bloom_scale.h there, BOTW 1.9.0).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The bloom's extraction, threshold, mip reduction, separable blur and accumulation draws: small RGBA16F 2D targets
// (console size at most 640x360) drawn by these programs. Cleared instead, the glow added over the scene is black.
static inline bool fx_bloom_target(uint64_t fs, uint32_t target, uint32_t format, uint32_t width, uint32_t height,
                                   uint32_t samples) {
    if (target != 1 || format != 0x3f || samples > 1 || !width || !height || width > 640 || height > 360) return false;
    switch (fs) {
    case UINT64_C(0x134b2ad2880b2dc0):
    case UINT64_C(0xadf7acdfaeb7f391):
    case UINT64_C(0x11eb927369affaf0):
    case UINT64_C(0x76d0ca9268564299):
    case UINT64_C(0x17bf3bff14a507ff):
    case UINT64_C(0xc602d85d67ced2bf): return true;
    default: return false;
    }
}

#define FX_DOF_BLUR UINT64_C(0xf7731492223eb16a)      // the distance blur: blended over the distant pixels
#define FX_AO_DRAW UINT64_C(0xcb54ea341e41d9c5)       // the ambient occlusion (HBAO, 400x225) ...
#define FX_AO_BLUR UINT64_C(0xb19c72f044b00219)       // ... its bilateral blur ...
#define FX_AO_LAST UINT64_C(0x8222f280bba07b98)       // ... and its last pass: its target cleared to 1 (unoccluded)
#define FX_LOCAL_LIGHTS UINT64_C(0x8223c936230681b4)  // the light lamps, torches and fires cast (half-size draws)
#define FX_LIGHT_SHAFTS UINT64_C(0x30abd0464613a855)  // the beams of light through trees and openings (additive quads)
// The field's grass, drawn into the G-buffer (settings.h grass; found in Hateno, 1.9.0): the short blades near the camera,
// the tall grass and the thin one further off. Flowers and bushes are other programs: they stay.
static inline bool fx_grass(uint64_t fs) {
    return fs == UINT64_C(0x477912f75d2e8819) || fs == UINT64_C(0x5f1310553db386a0) || fs == UINT64_C(0x80c9a5f789f253e1);
}
