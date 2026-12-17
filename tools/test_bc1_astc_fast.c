// bc1_to_astc (word-at-a-time) against bc1_to_astc_ref (the original bit-at-a-time encoder): bit for bit, on random
// blocks, every endpoint order and every index pattern class; then the speed of both.
// cc -O2 -Iruntime/nvn tests/test_bc1_astc_fast.c runtime/nvn/bc1_astc.c -lpthread && ./a.out
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bc1_astc.h"

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t next(void) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return rng; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(void) {
    enum { N = 1 << 22 };
    uint8_t *in = malloc(8ull * N), *a = malloc(16ull * N), *b = malloc(16ull * N);
    for (uint64_t i = 0; i < N; i++) {
        uint64_t v = next();
        switch (i % 8) {  // (equal endpoints, 3-colour without index 3, extremes)
        case 1: v = (v & ~0xFFFFull) | ((v >> 16) & 0xFFFF); break;
        case 2: v &= ~0xAAAAAAAA00000000ull & ~((v & 0x5555555500000000ull) << 1); v = (v & ~0xFFFFFFFFull) | (v & 0xFFFF) | (v & 0xFFFF) << 16; break;
        case 3: v = (v & 0xFFFFFFFF00000000ull) | 0x0000FFFFull; break;
        case 4: v = (v & 0xFFFFFFFF00000000ull) | 0xFFFF0000ull; break;
        case 5: v &= 0x55555555FFFFFFFFull; break;
        }
        memcpy(in + 8 * i, &v, 8);
    }
    double t0 = now();
    bc1_to_astc_ref(in, a, N);
    double t1 = now();
    bc1_to_astc(in, b, N);
    double t2 = now();
    uint64_t bad = 0;
    for (uint64_t i = 0; i < N; i++)
        if (memcmp(a + 16 * i, b + 16 * i, 16) && bad++ < 5) {
            uint64_t v; memcpy(&v, in + 8 * i, 8);
            printf("MISMATCH block %llu in %016llx\n", (unsigned long long)i, (unsigned long long)v);
        }
    free(in), free(a), free(b);
    printf("%d blocks: ref %.1f ms, fast %.1f ms (%.1fx), mismatches %llu\n", N, (t1 - t0) * 1e3, (t2 - t1) * 1e3,
           (t1 - t0) / (t2 - t1), (unsigned long long)bad);
    return bad != 0;
}
