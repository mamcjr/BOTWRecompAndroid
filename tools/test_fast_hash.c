// Unit tests & microbenchmark for runtime/nvn/vulkan/fast_hash.h (4-stream CRC32/CRC32C + scalar fallback).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nvn/vulkan/fast_hash.h"

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

typedef struct { uint64_t h1, h2; } Pair128;

static int cmp_pair128(const void *pa, const void *pb) {
    const Pair128 *x = (const Pair128 *)pa, *y = (const Pair128 *)pb;
    if (x->h1 != y->h1) return x->h1 < y->h1 ? -1 : 1;
    return (x->h2 > y->h2) - (x->h2 < y->h2);
}

static void test_unaligned_and_lengths(void) {
    uint8_t buf_a[1024 + 16];
    uint8_t buf_b[1024 + 16];
    for (size_t i = 0; i < sizeof buf_a; i++) buf_a[i] = (uint8_t)((i * 131u + 17u) ^ (i >> 3));

    for (size_t len = 0; len <= 1024; len++) {
        uint64_t ref = vk_fast_hash_words(0xcbf29ce484222325ull, buf_a, len);
        for (size_t off = 1; off < 8; off++) {
            memset(buf_b, 0xAA, sizeof buf_b);
            memcpy(buf_b + off, buf_a, len);
            uint64_t got = vk_fast_hash_words(0xcbf29ce484222325ull, buf_b + off, len);
            assert(got == ref);
        }
    }
}

static void test_trailing_zeros_and_seeds(void) {
    uint8_t zeros[64];
    memset(zeros, 0, sizeof zeros);
    uint64_t h[65];
    for (size_t len = 0; len <= 64; len++) {
        h[len] = vk_fast_hash_words(0xcbf29ce484222325ull, zeros, len);
        for (size_t prev = 0; prev < len; prev++) assert(h[len] != h[prev]);
    }
    uint64_t s0 = vk_fast_hash_words(0ull, zeros, 32);
    uint64_t s1 = vk_fast_hash_words(1ull, zeros, 32);
    uint64_t s2 = vk_fast_hash_words(0xcbf29ce484222325ull, zeros, 32);
    assert(s0 != s1 && s1 != s2 && s0 != s2);

    const uint64_t a[2] = {0x1122334455667788ull, 0x99AABBCCDDEEFF00ull};
    const uint64_t b[2] = {0xCAFEBABEDEADBEEFull, 0x0123456789ABCDEFull};
    uint64_t ab = vk_fast_hash_words(vk_fast_hash_words(1ull, a, sizeof a), b, sizeof b);
    uint64_t ba = vk_fast_hash_words(vk_fast_hash_words(1ull, b, sizeof b), a, sizeof a);
    assert(ab != ba);
}

static void test_bit_flip_avalanche(void) {
    enum { KEY_BYTES = 704, BITS = KEY_BYTES * 8 };
    uint8_t key[KEY_BYTES];
    for (size_t i = 0; i < KEY_BYTES; i++) key[i] = (uint8_t)(i * 73u + 9u);

    uint64_t base = vk_fast_hash_words(0xcbf29ce484222325ull, key, sizeof key);
    uint64_t *hashes = calloc(BITS + 1, sizeof *hashes);
    assert(hashes != NULL);
    hashes[0] = base;

    uint64_t total_pop = 0;
    for (size_t bit = 0; bit < BITS; bit++) {
        key[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
        uint64_t h = vk_fast_hash_words(0xcbf29ce484222325ull, key, sizeof key);
        key[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
        assert(h != base);
        total_pop += (uint64_t)__builtin_popcountll(h ^ base);
        hashes[bit + 1] = h;
    }
    qsort(hashes, BITS + 1, sizeof *hashes, cmp_u64);
    for (size_t i = 1; i <= BITS; i++) assert(hashes[i] != hashes[i - 1]);
    double avg_flips = (double)total_pop / (double)BITS;
    assert(avg_flips > 26.0 && avg_flips < 38.0);
    free(hashes);
}

static void test_ds_hash_128(void) {
    // 1. Order, slot-count, and single-bit sensitivity in mix3 and mix4.
    VkDsHash128 s_ab = vk_ds_hash_init(0x1000200030004000ull ^ (2ull << 48));
    vk_ds_hash_mix3(&s_ab, 1, 2, 3);
    vk_ds_hash_mix3(&s_ab, 4, 5, 6);
    uint64_t h1_ab, h2_ab;
    vk_ds_hash_finish(&s_ab, &h1_ab, &h2_ab);

    VkDsHash128 s_ba = vk_ds_hash_init(0x1000200030004000ull ^ (2ull << 48));
    vk_ds_hash_mix3(&s_ba, 4, 5, 6);
    vk_ds_hash_mix3(&s_ba, 1, 2, 3);
    uint64_t h1_ba, h2_ba;
    vk_ds_hash_finish(&s_ba, &h1_ba, &h2_ba);
    assert(h1_ab != h1_ba && h2_ab != h2_ba);

    VkDsHash128 s_perm = vk_ds_hash_init(0x1000200030004000ull ^ (2ull << 48));
    vk_ds_hash_mix3(&s_perm, 2, 1, 3);
    vk_ds_hash_mix3(&s_perm, 4, 5, 6);
    uint64_t h1_perm, h2_perm;
    vk_ds_hash_finish(&s_perm, &h1_perm, &h2_perm);
    assert(h1_perm != h1_ab && h2_perm != h2_ab);

    VkDsHash128 s_0 = vk_ds_hash_init(0x1000200030004000ull ^ (0ull << 48));
    VkDsHash128 s_1z = vk_ds_hash_init(0x1000200030004000ull ^ (1ull << 48));
    vk_ds_hash_mix3(&s_1z, 0, 0, 0);
    uint64_t h1_0, h2_0, h1_1z, h2_1z;
    vk_ds_hash_finish(&s_0, &h1_0, &h2_0);
    vk_ds_hash_finish(&s_1z, &h1_1z, &h2_1z);
    assert(h1_0 != h1_1z && h2_0 != h2_1z);

    // Every single bit across mix4 arguments changes both h1 and h2.
    VkDsHash128 q_base = vk_ds_hash_init(0xDEADBEEFCAFEBABEull ^ (1ull << 48));
    vk_ds_hash_mix4(&q_base, 0x1111222233334444ull, 0x5555666677778888ull,
                    0x9999AAAABBBBCCCCull, 0xDDDDEEEEFFFF0000ull);
    uint64_t q1, q2;
    vk_ds_hash_finish(&q_base, &q1, &q2);
    for (int arg = 0; arg < 4; arg++) {
        for (int b = 0; b < 64; b++) {
            uint64_t v[4] = {0x1111222233334444ull, 0x5555666677778888ull,
                             0x9999AAAABBBBCCCCull, 0xDDDDEEEEFFFF0000ull};
            v[arg] ^= 1ull << b;
            VkDsHash128 q = vk_ds_hash_init(0xDEADBEEFCAFEBABEull ^ (1ull << 48));
            vk_ds_hash_mix4(&q, v[0], v[1], v[2], v[3]);
            uint64_t a1, a2;
            vk_ds_hash_finish(&q, &a1, &a2);
            assert(a1 != q1 && a2 != q2);
        }
    }

    // 2. 1,000,000 perturbed 12-slot descriptor sets -> zero 128-bit collisions.
    enum { NSETS = 1000000 };
    Pair128 *pairs = malloc((size_t)NSETS * sizeof *pairs);
    assert(pairs != NULL);
    for (uint32_t i = 0; i < NSETS; i++) {
        VkDsHash128 ds = vk_ds_hash_init(0x7000000012340000ull ^ (12ull << 48));
        for (uint32_t slot = 0; slot < 12; slot++) {
            uint64_t v0 = (slot & 1u) ? 7ull : (0x100000ull + (slot << 8) + (i & 3u));
            uint64_t v1 = (slot == 4) ? (uint64_t)i * 256ull : (0x200000ull + slot);
            uint64_t v2 = (slot == 9) ? (0x900000ull ^ (uint64_t)i) : 0x1000ull;
            vk_ds_hash_mix3(&ds, v0, v1, v2);
        }
        vk_ds_hash_finish(&ds, &pairs[i].h1, &pairs[i].h2);
    }
    qsort(pairs, NSETS, sizeof *pairs, cmp_pair128);
    size_t h1_only_col = 0;
    for (size_t i = 1; i < NSETS; i++) {
        assert(!(pairs[i].h1 == pairs[i - 1].h1 && pairs[i].h2 == pairs[i - 1].h2));
        if (pairs[i].h1 == pairs[i - 1].h1) h1_only_col++;
    }
    assert(h1_only_col <= 3);
    free(pairs);
}

static void bench_pipe_key(void) {
    uint8_t key[704];
    for (size_t i = 0; i < sizeof key; i++) key[i] = (uint8_t)(i + 1u);
    volatile uint64_t sink = 0;
    enum { ITERS = 500000 };
    uint64_t t0 = now_ns();
    uint64_t acc = 0xcbf29ce484222325ull;
    for (int i = 0; i < ITERS; i++) {
        key[i & 63] ^= (uint8_t)i;
        acc = vk_fast_hash_words(acc, key, sizeof key);
    }
    uint64_t dt = now_ns() - t0;
    sink = acc;
    (void)sink;
    double ns_per_key = (double)dt / (double)ITERS;
    double gbps = ((double)sizeof key * (double)ITERS) / (double)dt;
    printf("[test_fast_hash] arm_crc32=%d PipeKey(704B): %.2f ns/key (%.2f GB/s)\n",
           VK_FAST_HASH_ARM_CRC32, ns_per_key, gbps);
}

int main(void) {
    test_unaligned_and_lengths();
    test_trailing_zeros_and_seeds();
    test_bit_flip_avalanche();
    test_ds_hash_128();
    bench_pipe_key();
    printf("test_fast_hash: all checks passed (arm_crc32=%d)\n", VK_FAST_HASH_ARM_CRC32);
    return 0;
}
