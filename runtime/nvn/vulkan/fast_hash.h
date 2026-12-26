// Portable 4-stream ARM64 hardware CRC32/CRC32C hashing with scalar fallback.
// Used strictly for in-memory Vulkan lookup tables (PipeKey, ShaderKey, descriptor sets,
// dynamic texture checks, sampler cache, and rscale cache); disk-persisted caches keep
// their existing hash algorithms.
#ifndef VK_FAST_HASH_H
#define VK_FAST_HASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(__ARM_FEATURE_CRC32) && !defined(LARECOMP_FORCE_SCALAR_HASH)
#include <arm_acle.h>
#define VK_FAST_HASH_ARM_CRC32 1
#else
#define VK_FAST_HASH_ARM_CRC32 0
#endif

static inline uint64_t vk_fast_hash_mix64(uint64_t z) {
    z ^= z >> 30;
    z *= 0xBF58476D1CE4E5B9ull;
    z ^= z >> 27;
    z *= 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static inline uint64_t vk_fast_hash_words(uint64_t seed, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    const size_t n_orig = n;
#if VK_FAST_HASH_ARM_CRC32
    uint32_t c0 = (uint32_t)seed;
    uint32_t c1 = (uint32_t)(seed >> 32);
    uint32_t c2 = c0 ^ 0x9E3779B9u;
    uint32_t c3 = c1 ^ 0x85EBCA6Bu;
    for (; n >= 32; n -= 32, b += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        memcpy(&w2, b + 16, 8);
        memcpy(&w3, b + 24, 8);
        c0 = __crc32cd(c0, w0);
        c1 = __crc32cd(c1, w1);
        c2 = __crc32cd(c2, w2);
        c3 = __crc32cd(c3, w3);
    }
    if (n >= 16) {
        uint64_t w0, w1;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        c0 = __crc32cd(c0, w0);
        c1 = __crc32cd(c1, w1);
        b += 16;
        n -= 16;
    }
    if (n >= 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        c2 = __crc32cd(c2, w);
        b += 8;
        n -= 8;
    }
    if (n >= 4) {
        uint32_t w32;
        memcpy(&w32, b, 4);
        c3 = __crc32cw(c3, w32);
        b += 4;
        n -= 4;
    }
    if (n >= 2) {
        uint16_t w16;
        memcpy(&w16, b, 2);
        c0 = __crc32ch(c0, w16);
        b += 2;
        n -= 2;
    }
    if (n) c1 = __crc32cb(c1, *b);
    c2 = __crc32cd(c2, (uint64_t)n_orig);
    c3 = __crc32cd(c3, seed);
    uint64_t lo = ((uint64_t)c0 << 32) | c1;
    uint64_t hi = ((uint64_t)c2 << 32) | c3;
    return vk_fast_hash_mix64(lo ^ (hi * 0x9E3779B97F4A7C15ull) ^ (uint64_t)n_orig);
#else
    uint64_t h0 = seed ^ 0x9E3779B97F4A7C15ull;
    uint64_t h1 = seed ^ 0xC2B2AE3D27D4EB4Full;
    uint64_t h2 = seed ^ 0x165667B19E3779F9ull;
    uint64_t h3 = seed ^ 0x27D4EB2F165667C5ull;
    for (; n >= 32; n -= 32, b += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        memcpy(&w2, b + 16, 8);
        memcpy(&w3, b + 24, 8);
        h0 = (h0 ^ w0) * 0x9E3779B97F4A7C15ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ w1) * 0xC2B2AE3D27D4EB4Full; h1 ^= h1 >> 29;
        h2 = (h2 ^ w2) * 0x165667B19E3779F9ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ w3) * 0x27D4EB2F165667C5ull; h3 ^= h3 >> 29;
    }
    for (; n >= 8; n -= 8, b += 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        h0 = (h0 ^ w) * 0x9E3779B97F4A7C15ull;
        h0 ^= h0 >> 29;
    }
    if (n >= 4) {
        uint32_t w32;
        memcpy(&w32, b, 4);
        h1 = (h1 ^ w32) * 0xC2B2AE3D27D4EB4Full;
        b += 4;
        n -= 4;
    }
    for (; n; n--, b++) h2 = (h2 ^ *b) * 0x100000001B3ull;
    uint64_t combined = h0 ^ (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xC2B2AE3D27D4EB4Full) ^
                        (h3 * 0x165667B19E3779F9ull) ^ (uint64_t)n_orig;
    return vk_fast_hash_mix64(combined);
#endif
}

typedef struct {
    uint64_t seed;
    size_t total_len;
#if VK_FAST_HASH_ARM_CRC32
    uint32_t c0, c1, c2, c3;
#else
    uint64_t h0, h1, h2, h3;
#endif
} VkFastHashState;

static inline void vk_fast_hash_init(VkFastHashState *s, uint64_t seed, size_t total_len) {
    s->seed = seed;
    s->total_len = total_len;
#if VK_FAST_HASH_ARM_CRC32
    s->c0 = (uint32_t)seed;
    s->c1 = (uint32_t)(seed >> 32);
    s->c2 = s->c0 ^ 0x9E3779B9u;
    s->c3 = s->c1 ^ 0x85EBCA6Bu;
#else
    s->h0 = seed ^ 0x9E3779B97F4A7C15ull;
    s->h1 = seed ^ 0xC2B2AE3D27D4EB4Full;
    s->h2 = seed ^ 0x165667B19E3779F9ull;
    s->h3 = seed ^ 0x27D4EB2F165667C5ull;
#endif
}

// Feed a 32-byte-multiple block run; bit-identical to vk_fast_hash_words's main loop.
static inline void vk_fast_hash_update_blocks(VkFastHashState *s, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
#if VK_FAST_HASH_ARM_CRC32
    uint32_t c0 = s->c0, c1 = s->c1, c2 = s->c2, c3 = s->c3;
    for (; n >= 32; n -= 32, b += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        memcpy(&w2, b + 16, 8);
        memcpy(&w3, b + 24, 8);
        c0 = __crc32cd(c0, w0);
        c1 = __crc32cd(c1, w1);
        c2 = __crc32cd(c2, w2);
        c3 = __crc32cd(c3, w3);
    }
    s->c0 = c0; s->c1 = c1; s->c2 = c2; s->c3 = c3;
#else
    uint64_t h0 = s->h0, h1 = s->h1, h2 = s->h2, h3 = s->h3;
    for (; n >= 32; n -= 32, b += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        memcpy(&w2, b + 16, 8);
        memcpy(&w3, b + 24, 8);
        h0 = (h0 ^ w0) * 0x9E3779B97F4A7C15ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ w1) * 0xC2B2AE3D27D4EB4Full; h1 ^= h1 >> 29;
        h2 = (h2 ^ w2) * 0x165667B19E3779F9ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ w3) * 0x27D4EB2F165667C5ull; h3 ^= h3 >> 29;
    }
    s->h0 = h0; s->h1 = h1; s->h2 = h2; s->h3 = h3;
#endif
}

static inline uint64_t vk_fast_hash_finish(VkFastHashState *s, const void *tail, size_t n) {
    const uint8_t *b = (const uint8_t *)tail;
    if (n >= 32) {
        size_t full = n & ~(size_t)31u;
        vk_fast_hash_update_blocks(s, b, full);
        b += full;
        n -= full;
    }
#if VK_FAST_HASH_ARM_CRC32
    uint32_t c0 = s->c0, c1 = s->c1, c2 = s->c2, c3 = s->c3;
    if (n >= 16) {
        uint64_t w0, w1;
        memcpy(&w0, b, 8);
        memcpy(&w1, b + 8, 8);
        c0 = __crc32cd(c0, w0);
        c1 = __crc32cd(c1, w1);
        b += 16;
        n -= 16;
    }
    if (n >= 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        c2 = __crc32cd(c2, w);
        b += 8;
        n -= 8;
    }
    if (n >= 4) {
        uint32_t w32;
        memcpy(&w32, b, 4);
        c3 = __crc32cw(c3, w32);
        b += 4;
        n -= 4;
    }
    if (n >= 2) {
        uint16_t w16;
        memcpy(&w16, b, 2);
        c0 = __crc32ch(c0, w16);
        b += 2;
        n -= 2;
    }
    if (n) c1 = __crc32cb(c1, *b);
    c2 = __crc32cd(c2, (uint64_t)s->total_len);
    c3 = __crc32cd(c3, s->seed);
    uint64_t lo = ((uint64_t)c0 << 32) | c1;
    uint64_t hi = ((uint64_t)c2 << 32) | c3;
    return vk_fast_hash_mix64(lo ^ (hi * 0x9E3779B97F4A7C15ull) ^ (uint64_t)s->total_len);
#else
    uint64_t h0 = s->h0, h1 = s->h1, h2 = s->h2, h3 = s->h3;
    for (; n >= 8; n -= 8, b += 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        h0 = (h0 ^ w) * 0x9E3779B97F4A7C15ull;
        h0 ^= h0 >> 29;
    }
    if (n >= 4) {
        uint32_t w32;
        memcpy(&w32, b, 4);
        h1 = (h1 ^ w32) * 0xC2B2AE3D27D4EB4Full;
        b += 4;
        n -= 4;
    }
    for (; n; n--, b++) h2 = (h2 ^ *b) * 0x100000001B3ull;
    uint64_t combined = h0 ^ (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xC2B2AE3D27D4EB4Full) ^
                        (h3 * 0x165667B19E3779F9ull) ^ (uint64_t)s->total_len;
    return vk_fast_hash_mix64(combined);
#endif
}

// Chunked full hash with cooperative cancellation polling between chunks (for background texture verification).
static inline uint64_t vk_fast_hash_words_cancellable(uint64_t seed, const void *p, size_t n, size_t chunk_bytes,
                                                      const uintptr_t *cancel_target, uintptr_t match_val,
                                                      bool *cancelled) {
    if (cancelled) *cancelled = false;
    size_t step = chunk_bytes & ~(size_t)31u;
    if (step < 32) step = 32;
    VkFastHashState st;
    vk_fast_hash_init(&st, seed, n);
    const uint8_t *b = (const uint8_t *)p;
    size_t rem = n;
    while (rem >= 32) {
        if (cancel_target && __atomic_load_n(cancel_target, __ATOMIC_ACQUIRE) == match_val) {
            if (cancelled) *cancelled = true;
            return 0;
        }
        size_t take = rem >= step ? step : (rem & ~(size_t)31u);
        vk_fast_hash_update_blocks(&st, b, take);
        b += take;
        rem -= take;
    }
    if (cancel_target && __atomic_load_n(cancel_target, __ATOMIC_ACQUIRE) == match_val) {
        if (cancelled) *cancelled = true;
        return 0;
    }
    return vk_fast_hash_finish(&st, b, rem);
}

typedef struct {
#if VK_FAST_HASH_ARM_CRC32
    uint32_t c0, c1, c2;
    uint32_t d0, d1, d2;
#else
    uint64_t h1, h2;
#endif
} VkDsHash128;

static inline VkDsHash128 vk_ds_hash_init(uint64_t seed) {
#if VK_FAST_HASH_ARM_CRC32
    uint32_t s0 = (uint32_t)seed;
    uint32_t s1 = (uint32_t)(seed >> 32);
    return (VkDsHash128){
        .c0 = s0 ^ 0x9E3779B9u,
        .c1 = s1 ^ 0x85EBCA6Bu,
        .c2 = (s0 ^ s1) ^ 0xC2B2AE3Du,
        .d0 = s0 ^ 0x27D4EB2Fu,
        .d1 = s1 ^ 0x165667B1u,
        .d2 = (s0 + s1) ^ 0x94D049BBu,
    };
#else
    return (VkDsHash128){
        .h1 = seed * 0x9E3779B97F4A7C15ull,
        .h2 = seed ^ 0xC2B2AE3D27D4EB4Full,
    };
#endif
}

static inline void vk_ds_hash_mix3(VkDsHash128 *s, uint64_t v0, uint64_t v1, uint64_t v2) {
#if VK_FAST_HASH_ARM_CRC32
    s->c0 = __crc32cd(s->c0, v0);
    s->c1 = __crc32cd(s->c1, v1);
    s->c2 = __crc32cd(s->c2, v2);
    s->d0 = __crc32d(s->d0, v0);
    s->d1 = __crc32d(s->d1, v1);
    s->d2 = __crc32d(s->d2, v2);
#else
    s->h1 = (s->h1 ^ v0) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h1 = (s->h1 ^ v1) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h1 = (s->h1 ^ v2) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h2 = (s->h2 + v0) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
    s->h2 = (s->h2 + v1) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
    s->h2 = (s->h2 + v2) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
#endif
}

static inline void vk_ds_hash_mix4(VkDsHash128 *s, uint64_t v0, uint64_t v1, uint64_t v2, uint64_t v3) {
#if VK_FAST_HASH_ARM_CRC32
    s->c0 = __crc32cd(s->c0, v0);
    s->c1 = __crc32cd(s->c1, v1);
    s->c2 = __crc32cd(s->c2, v2);
    s->c0 = __crc32cd(s->c0, v3);
    s->d0 = __crc32d(s->d0, v0);
    s->d1 = __crc32d(s->d1, v1);
    s->d2 = __crc32d(s->d2, v2);
    s->d1 = __crc32d(s->d1, v3);
#else
    s->h1 = (s->h1 ^ v0) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h1 = (s->h1 ^ v1) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h1 = (s->h1 ^ v2) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h1 = (s->h1 ^ v3) * 0x100000001B3ull; s->h1 ^= s->h1 >> 29;
    s->h2 = (s->h2 + v0) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
    s->h2 = (s->h2 + v1) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
    s->h2 = (s->h2 + v2) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
    s->h2 = (s->h2 + v3) * 0xFF51AFD7ED558CCDull; s->h2 ^= s->h2 >> 33;
#endif
}

static inline void vk_ds_hash_finish(const VkDsHash128 *s, uint64_t *h1, uint64_t *h2) {
#if VK_FAST_HASH_ARM_CRC32
    uint64_t a = ((uint64_t)s->c0 << 32) | s->c1;
    uint64_t b = ((uint64_t)s->c2 << 32) | (s->c0 ^ s->c1);
    uint64_t x = ((uint64_t)s->d0 << 32) | s->d1;
    uint64_t y = ((uint64_t)s->d2 << 32) | (s->d0 ^ s->d1);
    *h1 = vk_fast_hash_mix64(a ^ (b * 0x9E3779B97F4A7C15ull) ^ (x * 0xBF58476D1CE4E5B9ull));
    *h2 = vk_fast_hash_mix64(y ^ (x * 0xC2B2AE3D27D4EB4Full) ^ (a * 0x94D049BB133111EBull));
#else
    *h1 = s->h1;
    *h2 = s->h2;
#endif
}

#endif
