// copy_surface (runtime/nvn/tegra.c), the four-sector GOB row copy, against the previous 16-byte loop: random data,
// bytes per block 1..16, block heights 1..32 GOBs, depths 1..4 slices, widths that aren't multiples of 64 bytes, both
// directions - every byte of the destination must match, the block-linear padding included. Then a timing of both.
//   cc -O2 -Wall -Wextra -Iruntime/nvn tools/test_tegra_copy.c -o test_tegra_copy && ./test_tegra_copy
#include <stdio.h>
#include <time.h>
#include "../runtime/nvn/tegra.c"

// The loop copy_surface had before (16-byte runs are contiguous in both layouts)
static void copy_surface_ref(const uint8_t *src, uint8_t *dst, uint32_t wb, uint32_t hb, uint32_t d, uint32_t bpb,
                             uint32_t bh_log2, uint32_t bd_log2, bool to_linear) {
    uint32_t row_bytes = wb * bpb;
    uint32_t width_gobs = (row_bytes + 63) / 64;
    uint32_t gob_rows = 8u << bh_log2;
    uint64_t blocks_rows = (hb + gob_rows - 1) / gob_rows;
    for (uint32_t z = 0; z < d; z++)
        for (uint32_t y = 0; y < hb; y++) {
            uint8_t *lin = dst + ((uint64_t)z * hb + y) * row_bytes;
            const uint8_t *lin_src = src + ((uint64_t)z * hb + y) * row_bytes;
            for (uint32_t x = 0; x < row_bytes; x += 16) {
                uint32_t n = row_bytes - x < 16 ? row_bytes - x : 16;
                uint64_t o = gob_offset(x, y, z, width_gobs, bh_log2, bd_log2, blocks_rows);
                if (to_linear) memcpy(lin + x, src + o, n);
                else memcpy(dst + o, lin_src + x, n);
            }
        }
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint8_t rnd8(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint8_t)rng; }

static uint64_t block_bytes(uint32_t wb, uint32_t hb, uint32_t d, uint32_t bpb, uint32_t bh, uint32_t bd) {
    uint64_t width_gobs = (wb * bpb + 63) / 64, rows = (hb + (8u << bh) - 1) / (8u << bh), slabs = (d + (1u << bd) - 1) >> bd;
    return width_gobs * (512ull << (bh + bd)) * rows * slabs;
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(void) {
    static const uint32_t bpbs[] = {1, 2, 4, 8, 16};
    static const uint32_t widths[] = {1, 3, 15, 16, 17, 63, 64, 65, 100, 129, 257, 1000};
    static const uint32_t heights[] = {1, 7, 8, 9, 33, 70};
    int cases = 0, failed = 0;
    for (unsigned bi = 0; bi < sizeof bpbs / 4; bi++)
        for (unsigned wi = 0; wi < sizeof widths / 4; wi++)
            for (unsigned hi = 0; hi < sizeof heights / 4; hi++)
                for (uint32_t bh = 0; bh <= 5; bh++)
                    for (uint32_t bd = 0; bd <= 2; bd++)
                        for (uint32_t d = 1; d <= 4; d += 3) {
                            uint32_t bpb = bpbs[bi], wb = widths[wi], hb = heights[hi];
                            uint64_t lin_sz = (uint64_t)wb * bpb * hb * d, blk_sz = block_bytes(wb, hb, d, bpb, bh, bd);
                            uint8_t *lin = malloc(lin_sz), *blk = malloc(blk_sz);
                            uint8_t *a = malloc(blk_sz > lin_sz ? blk_sz : lin_sz), *b = malloc(blk_sz > lin_sz ? blk_sz : lin_sz);
                            for (uint64_t i = 0; i < lin_sz; i++) lin[i] = rnd8();
                            for (uint64_t i = 0; i < blk_sz; i++) blk[i] = rnd8();
                            // block-linear -> linear
                            memset(a, 0xA5, lin_sz), memset(b, 0xA5, lin_sz);
                            copy_surface(blk, a, wb, hb, d, bpb, bh, bd, true);
                            copy_surface_ref(blk, b, wb, hb, d, bpb, bh, bd, true);
                            bool ok = !memcmp(a, b, lin_sz);
                            // linear -> block-linear (padding left as it was: compared too)
                            memset(a, 0x5A, blk_sz), memset(b, 0x5A, blk_sz);
                            copy_surface(lin, a, wb, hb, d, bpb, bh, bd, false);
                            copy_surface_ref(lin, b, wb, hb, d, bpb, bh, bd, false);
                            ok = ok && !memcmp(a, b, blk_sz);
                            if (!ok && failed++ < 10)
                                printf("FAIL: bpb %u wb %u hb %u d %u bh %u bd %u\n", bpb, wb, hb, d, bh, bd);
                            cases++;
                            free(lin), free(blk), free(a), free(b);
                        }
    printf("%d cases, %d failed\n", cases, failed);
    // Timing: a 2048x2048 RGBA8 surface (8 KB rows), block height 16 GOBs, both directions
    uint32_t wb = 2048, hb = 2048, bpb = 4, bh = 4;
    uint64_t lin_sz = (uint64_t)wb * bpb * hb, blk_sz = block_bytes(wb, hb, 1, bpb, bh, 0);
    uint8_t *lin = malloc(lin_sz), *blk = malloc(blk_sz);
    memset(lin, 1, lin_sz), memset(blk, 2, blk_sz);
    for (int dir = 0; dir < 2; dir++) {
        double best_new = 1e9, best_ref = 1e9;
        for (int r = 0; r < 20; r++) {
            double t0 = now_ms();
            copy_surface(dir ? lin : blk, dir ? blk : lin, wb, hb, 1, bpb, bh, 0, !dir);
            double t1 = now_ms();
            copy_surface_ref(dir ? lin : blk, dir ? blk : lin, wb, hb, 1, bpb, bh, 0, !dir);
            double t2 = now_ms();
            if (t1 - t0 < best_new) best_new = t1 - t0;
            if (t2 - t1 < best_ref) best_ref = t2 - t1;
        }
        printf("2048x2048 RGBA8 %s: new %.2f ms, previous %.2f ms (best of 20)\n", dir ? "linear -> block" : "block -> linear",
               best_new, best_ref);
    }
    free(lin), free(blk);
    if (!failed) printf("test_tegra_copy: all passed\n");
    return failed != 0;
}
