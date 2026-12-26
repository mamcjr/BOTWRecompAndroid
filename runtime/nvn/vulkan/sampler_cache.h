#ifndef VK_SAMPLER_CACHE_H
#define VK_SAMPLER_CACHE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../nvn.h"

// Canonical value-interned VkSampler cache keyed by immutable sampler parameters
// plus effective compare/force_nearest flags (ignores NvnSamplerDesc.backend and
// pointer address, eliminating per-reboot sampler leaks and pointer ABA aliasing).
typedef struct {
    uint32_t min_filter;
    uint32_t mag_filter;
    uint32_t wrap[3];
    uint32_t compare_mode;
    uint32_t compare_func;
    uint32_t reduction;
    uint32_t lod_min_bits;
    uint32_t lod_max_bits;
    uint32_t lod_bias_bits;
    uint32_t max_aniso_bits;
    uint32_t border_bits[4];
    uint8_t compare;
    uint8_t force_nearest;
    uint8_t aniso_override;
    uint8_t lod_bias_mode;
} SamplerCacheKey;

typedef struct {
    SamplerCacheKey key;
    uint64_t hash;
    uint64_t handle;
} SamplerCacheEntry;

enum { SAMPLER_L1_SIZE = 128 };

typedef struct {
    const NvnSamplerDesc *desc_ptr;
    NvnSamplerDesc desc_copy;
    uint64_t handle;
    uint8_t compare;
    uint8_t force_nearest;
    uint8_t aniso_override;
    uint8_t lod_bias_mode;
    uint8_t valid;
} SamplerFastEnt;

typedef struct {
    SamplerCacheEntry *entries;
    size_t capacity;
    size_t count;
    size_t creates;
    size_t hits;
    SamplerFastEnt l1[SAMPLER_L1_SIZE];
} SamplerCache;

typedef uint64_t (*SamplerMakeFn)(const NvnSamplerDesc *d, bool compare, bool force_nearest, void *ctx);
typedef uint64_t (*SamplerMakeExFn)(const NvnSamplerDesc *d, bool compare, bool force_nearest, uint8_t aniso_override,
                                    void *ctx);
typedef uint64_t (*SamplerMakeEx2Fn)(const NvnSamplerDesc *d, bool compare, bool force_nearest, uint8_t aniso_override,
                                     uint8_t lod_bias_mode, void *ctx);
typedef void (*SamplerDestroyFn)(uint64_t handle, void *ctx);

static inline bool vk_sampler_aniso_override_ok(const NvnSamplerDesc *d, bool compare, bool force_nearest) {
    if (!d || force_nearest) return false;
    if (d->compare_mode != 0 && compare) return false;
    if (d->reduction != 0) return false;  // preserve min/max reduction samplers
    if (d->lod_max <= 1.0f) return false;
    // Only mipmapped linear samplers (NVN min_filter 3=linear_mipmap_nearest, 5=linear_mipmap_linear).
    return d->mag_filter == 1 && (d->min_filter == 3 || d->min_filter == 5);
}

// Per-texture eligibility for world-3D sharpening (AF + negative LOD bias): exclude 1D/3D/cube/LUTs, RTs, depth, and integer views.
static inline bool vk_sampler_world3d_tex_ok(uint32_t target, uint32_t levels, bool is_rt, bool is_depth, bool is_int) {
    if (target != 1u && target != 4u) return false;
    if (levels <= 1u) return false;
    if (is_rt || is_depth || is_int) return false;
    return true;
}

// Separate-sampler guard: allow world-3D enhancements only when ALL SAMPLED_IMAGE bindings paired with a sampler slot qualify.
static inline bool vk_sampler_shared_world3d_ok(const bool *tex_world3d_ok, size_t count) {
    if (!tex_world3d_ok || count == 0) return false;
    for (size_t i = 0; i < count; i++) {
        if (!tex_world3d_ok[i]) return false;
    }
    return true;
}

static inline float vk_sampler_apply_lod_bias(float base_bias, uint8_t lod_bias_mode, float max_sampler_lod_bias) {
    if (!lod_bias_mode) return base_bias;
    float bias = base_bias - 0.585f;
    if (max_sampler_lod_bias >= 0.0f) {
        if (bias < -max_sampler_lod_bias) bias = -max_sampler_lod_bias;
        if (bias > max_sampler_lod_bias) bias = max_sampler_lod_bias;
    }
    return bias;
}

static inline uint32_t sampler_float_bits(float v) {
    if (v == 0.0f) return 0u;  // canonicalize -0.0f and +0.0f
    if (isnan(v)) return 0x7fc00000u;
    uint32_t u = 0;
    memcpy(&u, &v, sizeof(u));
    return u;
}

static inline uint64_t sampler_key_hash(const SamplerCacheKey *k) {
    const uint8_t *p = (const uint8_t *)k;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof(*k); i++) { h ^= p[i]; h *= 0x100000001b3ull; }
    return h ? h : 1ull;
}

static inline SamplerCacheKey sampler_cache_make_key_ex2(const NvnSamplerDesc *d, bool compare, bool force_nearest,
                                                         uint8_t aniso_override, uint8_t lod_bias_mode) {
    SamplerCacheKey k;
    memset(&k, 0, sizeof(k));
    k.min_filter = (uint32_t)d->min_filter;
    k.mag_filter = (uint32_t)d->mag_filter;
    for (int i = 0; i < 3; i++) k.wrap[i] = (uint32_t)d->wrap[i];
    k.compare_mode = (uint32_t)d->compare_mode;
    k.compare_func = (uint32_t)d->compare_func;
    k.reduction = (uint32_t)d->reduction;
    k.lod_min_bits = sampler_float_bits(d->lod_min);
    k.lod_max_bits = sampler_float_bits(d->lod_max);
    k.lod_bias_bits = sampler_float_bits(d->lod_bias);
    k.max_aniso_bits = sampler_float_bits(d->max_aniso);
    for (int i = 0; i < 4; i++) k.border_bits[i] = sampler_float_bits(d->border[i]);
    bool ok = vk_sampler_aniso_override_ok(d, compare, force_nearest);
    k.compare = (d->compare_mode != 0 && compare) ? 1u : 0u;
    k.force_nearest = force_nearest ? 1u : 0u;
    k.aniso_override = ok ? aniso_override : 0u;
    k.lod_bias_mode = ok ? lod_bias_mode : 0u;
    return k;
}

static inline SamplerCacheKey sampler_cache_make_key_ex(const NvnSamplerDesc *d, bool compare, bool force_nearest,
                                                        uint8_t aniso_override) {
    return sampler_cache_make_key_ex2(d, compare, force_nearest, aniso_override, 0u);
}

static inline SamplerCacheKey sampler_cache_make_key(const NvnSamplerDesc *d, bool compare, bool force_nearest) {
    return sampler_cache_make_key_ex2(d, compare, force_nearest, 0u, 0u);
}

static inline uint64_t sampler_cache_get_or_create_internal(SamplerCache *c, const NvnSamplerDesc *d,
                                                            bool compare, bool force_nearest, uint8_t aniso_override,
                                                            uint8_t lod_bias_mode, SamplerMakeFn make_fn,
                                                            SamplerMakeExFn make_ex_fn, SamplerMakeEx2Fn make_ex2_fn,
                                                            void *ctx) {
    if (!c || !d || (!make_fn && !make_ex_fn && !make_ex2_fn)) return 0;
    uint8_t cmp_eff = (d->compare_mode != 0 && compare) ? 1u : 0u;
    uint8_t fn_eff = force_nearest ? 1u : 0u;
    bool ok = vk_sampler_aniso_override_ok(d, compare, force_nearest);
    uint8_t aniso_eff = ok ? aniso_override : 0u;
    uint8_t lb_eff = ok ? lod_bias_mode : 0u;
    size_t l1_idx = ((((size_t)(uintptr_t)d >> 5) ^ ((size_t)fn_eff * 67u) ^ ((size_t)cmp_eff * 31u) ^
                      ((size_t)aniso_eff * 17u) ^ ((size_t)lb_eff * 13u)) & (SAMPLER_L1_SIZE - 1u));
    SamplerFastEnt *fe = &c->l1[l1_idx];
    if (fe->valid && fe->desc_ptr == d && fe->compare == cmp_eff && fe->force_nearest == fn_eff &&
        fe->aniso_override == aniso_eff && fe->lod_bias_mode == lb_eff &&
        memcmp(&fe->desc_copy, d, offsetof(NvnSamplerDesc, backend)) == 0) {
        c->hits++;
        return fe->handle;
    }

    SamplerCacheKey key = sampler_cache_make_key_ex2(d, compare, force_nearest, aniso_eff, lb_eff);
    uint64_t h = sampler_key_hash(&key);
    if (c->capacity > 0) {
        size_t mask = c->capacity - 1;
        size_t slot = (size_t)(h ^ (h >> 32)) & mask;
        while (c->entries[slot].handle) {
            if (c->entries[slot].hash == h && memcmp(&c->entries[slot].key, &key, sizeof(key)) == 0) {
                uint64_t handle = c->entries[slot].handle;
                c->hits++;
                fe->desc_ptr = d;
                memcpy(&fe->desc_copy, d, offsetof(NvnSamplerDesc, backend));
                fe->handle = handle;
                fe->compare = cmp_eff;
                fe->force_nearest = fn_eff;
                fe->aniso_override = aniso_eff;
                fe->lod_bias_mode = lb_eff;
                fe->valid = 1;
                return handle;
            }
            slot = (slot + 1) & mask;
        }
    }
    uint64_t handle = make_ex2_fn
        ? make_ex2_fn(d, key.compare != 0, key.force_nearest != 0, key.aniso_override, key.lod_bias_mode, ctx)
        : (make_ex_fn
               ? make_ex_fn(d, key.compare != 0, key.force_nearest != 0, key.aniso_override, ctx)
               : make_fn(d, key.compare != 0, key.force_nearest != 0, ctx));
    if (!handle) return 0;
    if (!c->capacity || (c->count + 1) * 4 >= c->capacity * 3) {
        size_t new_cap = c->capacity ? c->capacity * 2 : 64;
        if (new_cap < c->capacity || new_cap > SIZE_MAX / sizeof(SamplerCacheEntry)) abort();
        SamplerCacheEntry *ne = calloc(new_cap, sizeof(*ne));
        if (!ne) abort();
        size_t mask = new_cap - 1;
        for (size_t i = 0; i < c->capacity; i++) {
            SamplerCacheEntry e = c->entries[i];
            if (!e.handle) continue;
            size_t slot = (size_t)(e.hash ^ (e.hash >> 32)) & mask;
            while (ne[slot].handle) slot = (slot + 1) & mask;
            ne[slot] = e;
        }
        free(c->entries);
        c->entries = ne;
        c->capacity = new_cap;
    }
    size_t mask = c->capacity - 1;
    size_t slot = (size_t)(h ^ (h >> 32)) & mask;
    while (c->entries[slot].handle) slot = (slot + 1) & mask;
    c->entries[slot].key = key;
    c->entries[slot].hash = h;
    c->entries[slot].handle = handle;
    c->count++;
    c->creates++;
    fe->desc_ptr = d;
    memcpy(&fe->desc_copy, d, offsetof(NvnSamplerDesc, backend));
    fe->handle = handle;
    fe->compare = cmp_eff;
    fe->force_nearest = fn_eff;
    fe->aniso_override = aniso_eff;
    fe->lod_bias_mode = lb_eff;
    fe->valid = 1;
    return handle;
}

static inline uint64_t sampler_cache_get_or_create_ex2(SamplerCache *c, const NvnSamplerDesc *d,
                                                       bool compare, bool force_nearest, uint8_t aniso_override,
                                                       uint8_t lod_bias_mode, SamplerMakeEx2Fn make_fn, void *ctx) {
    return sampler_cache_get_or_create_internal(c, d, compare, force_nearest, aniso_override, lod_bias_mode,
                                                NULL, NULL, make_fn, ctx);
}

static inline uint64_t sampler_cache_get_or_create_ex(SamplerCache *c, const NvnSamplerDesc *d,
                                                      bool compare, bool force_nearest, uint8_t aniso_override,
                                                      SamplerMakeExFn make_fn, void *ctx) {
    return sampler_cache_get_or_create_internal(c, d, compare, force_nearest, aniso_override, 0u,
                                                NULL, make_fn, NULL, ctx);
}

static inline uint64_t sampler_cache_get_or_create(SamplerCache *c, const NvnSamplerDesc *d,
                                                   bool compare, bool force_nearest,
                                                   SamplerMakeFn make_fn, void *ctx) {
    return sampler_cache_get_or_create_internal(c, d, compare, force_nearest, 0u, 0u, make_fn, NULL, NULL, ctx);
}

static inline void sampler_cache_reset(SamplerCache *c, SamplerDestroyFn destroy_fn, void *ctx) {
    if (!c) return;
    for (size_t i = 0; i < c->capacity; i++) {
        if (c->entries[i].handle && destroy_fn) destroy_fn(c->entries[i].handle, ctx);
    }
    free(c->entries);
    *c = (SamplerCache){0};
}

#endif
