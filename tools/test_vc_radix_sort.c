#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/vulkan/vc_flush_sort.h"

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static uint64_t rng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1Dull;
}

static void check_sort(const uint64_t *in, int n, const char *label) {
    uint64_t *a = malloc((size_t)(n ? n : 1) * sizeof *a);
    uint64_t *ref = malloc((size_t)(n ? n : 1) * sizeof *ref);
    uint64_t *scr = malloc((size_t)(n ? n : 1) * sizeof *scr);
    assert(a && ref && scr);
    if (n) {
        memcpy(a, in, (size_t)n * sizeof *a);
        memcpy(ref, in, (size_t)n * sizeof *ref);
    }
    vc_flush_radix_sort(a, n, scr);
    qsort(ref, (size_t)n, sizeof *ref, cmp_u64);
    if (n) assert(memcmp(a, ref, (size_t)n * sizeof *a) == 0);
    free(a);
    free(ref);
    free(scr);
    (void)label;
}

int main(void) {
    uint64_t seed = 0x9E3779B97F4A7C15ull;

    // 1. Edge cases: 0, 1, 2, 16 (insertion sort ceiling), 17 (first radix threshold), identical elements.
    check_sort(NULL, 0, "empty");
    uint64_t one[1] = {0x340001000ull};
    check_sort(one, 1, "one");
    uint64_t same[32];
    for (int i = 0; i < 32; i++) same[i] = 0x350000000ull;
    check_sort(same, 32, "same");

    for (int n = 2; n <= 33; n++) {
        uint64_t v[33];
        for (int i = 0; i < n; i++) v[i] = ((rng_next(&seed) & 0xFFFFFull) << 12) + 0x100000000ull;
        check_sort(v, n, "small");
    }

    // 2. 2-pass (< 1<<20 pages = < 4 GiB span) + indexed permutation parity with vc_pend.
    enum { N = 4096 };
    uint64_t *pages = malloc(N * sizeof *pages);
    uint64_t *scr_p = malloc(N * sizeof *scr_p);
    uint32_t *idx = malloc(N * sizeof *idx);
    uint32_t *scr_i = malloc(N * sizeof *scr_i);
    uint64_t *orig = malloc(N * sizeof *orig);
    assert(pages && scr_p && idx && scr_i && orig);
    for (int i = 0; i < N; i++) {
        orig[i] = 0x340000000ull + ((rng_next(&seed) & 0xFFFFFull) << 12);
        pages[i] = orig[i];
        idx[i] = (uint32_t)i;
    }
    vc_flush_radix_sort_indexed(pages, idx, N, scr_p, scr_i);
    for (int i = 0; i < N; i++) {
        assert(orig[idx[i]] == pages[i]);
        if (i > 0) assert(pages[i - 1] <= pages[i]);
    }
    check_sort(orig, N, "2-pass");

    // 3. 3-pass (>= 1<<20 pages, up to 4 TiB span) & duplicates.
    for (int i = 0; i < N; i++) {
        uint64_t pg = (i == 0) ? 0 : (i == 1) ? (1ull << 24) : (rng_next(&seed) & ((1ull << 26) - 1ull));
        pages[i] = 0x100000000ull + (pg << 12);
        orig[i] = pages[i];
        idx[i] = (uint32_t)i;
    }
    vc_flush_radix_sort_indexed(pages, idx, N, scr_p, scr_i);
    for (int i = 0; i < N; i++) {
        assert(orig[idx[i]] == pages[i]);
        if (i > 0) assert(pages[i - 1] <= pages[i]);
    }

    // 4. Full 64-bit arbitrary fallback (unaligned + high bits).
    for (int i = 0; i < 2048; i++) orig[i] = rng_next(&seed);
    check_sort(orig, 2048, "full-u64");

    free(pages);
    free(scr_p);
    free(idx);
    free(scr_i);
    free(orig);
    printf("PASS: test_vc_radix_sort (insertion, 2-pass, 3-pass, 64-bit fallback, indexed)\n");
    return 0;
}
