// bc4_to_eac / bc5_to_eac against the BC4 palette they replace: random blocks of every kind, and blocks a plain BC4
// encoder makes of flat areas, masks, two-value edges, gradients and noise, unsigned and signed; the EAC decoded the
// way Mesa's texcompress_etc.c does (the Khronos spec). Errors in 8-bit steps (of 255 / of 127), next to what the R8 /
// R8_SNORM path loses rounding the palette to 8 bits. Then the speed, cold (every palette fitted) and warm.
// cc -O2 -Iruntime/nvn tests/test_bc_eac.c runtime/nvn/bc_eac.c -lm -lpthread && ./a.out
// (the warm-up part at the end fits every palette, unsigned and signed, tens of seconds, and writes then removes files in the cwd)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bc_eac.h"

static const int mods[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14}, {-3, -7, -10, -13, 2, 6, 9, 12}, {-2, -5, -8, -13, 1, 4, 7, 12},
    {-2, -4, -6, -13, 1, 3, 5, 12}, {-3, -6, -8, -12, 2, 5, 7, 11}, {-3, -7, -9, -11, 2, 6, 8, 10},
    {-4, -7, -8, -11, 3, 6, 7, 10}, {-3, -5, -8, -11, 2, 4, 7, 10}, {-2, -6, -8, -10, 1, 5, 7, 9},
    {-2, -5, -8, -10, 1, 4, 7, 9},  {-2, -4, -8, -10, 1, 3, 7, 9},  {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9},  {-1, -2, -3, -10, 0, 1, 2, 9},  {-4, -6, -8, -9, 3, 5, 7, 8},
    {-3, -5, -7, -9, 2, 4, 6, 8}};

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t next(void) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return rng; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

// EAC R11 texel (x, y) as Mesa decodes it: unsigned 0..2047, signed -1023..1023
static int eac_texel(const uint8_t *b, int x, int y, int sgn) {
    uint64_t ix = 0;
    for (int k = 2; k < 8; k++) ix = ix << 8 | b[k];
    int idx = (int)(ix >> (((3 - y) + (3 - x) * 4) * 3) & 7);
    int mult = b[1] >> 4, mod = mods[b[1] & 15][idx];
    if (!sgn) {
        int v = mult ? (b[0] << 3 | 4) + mod * mult * 8 : (b[0] << 3 | 4) + mod;
        return v < 0 ? 0 : v > 2047 ? 2047 : v;
    }
    int base = (int8_t)b[0];
    if (base == -128) base = -127;
    int v = mult ? base * 8 + mod * mult * 8 : base * 8 + mod;
    return v < -1023 ? -1023 : v > 1023 ? 1023 : v;
}

// The BC4 texel as a GPU decodes it (exact, of 1), and as the R8 path stores it (bcdec's 8-bit rounding, of 1)
static void bc4_texel(const uint8_t *b, int x, int y, int sgn, double *exact, double *r8) {
    int r0 = sgn ? (int8_t)b[0] : b[0], r1 = sgn ? (int8_t)b[1] : b[1];
    if (sgn && r0 < -127) r0 = -127;
    if (sgn && r1 < -127) r1 = -127;
    uint64_t blk = 0;
    for (int k = 7; k >= 0; k--) blk = blk << 8 | b[k];
    int i = (int)(blk >> (16 + 3 * (y * 4 + x)) & 7);
    double p;
    int q;
    static const int w6[6] = {9363, 18724, 28086, 37450, 46812, 56173}, w4[4] = {13107, 26215, 39321, 52429};
    if (i == 0) p = r0, q = r0;
    else if (i == 1) p = r1, q = r1;
    else if (r0 > r1) p = ((8 - i) * r0 + (i - 1) * (double)r1) / 7, q = (w6[7 - i] * r0 + w6[i - 2] * r1 + 32768) >> 16;
    else if (i < 6) p = ((6 - i) * r0 + (i - 1) * (double)r1) / 5, q = (w4[5 - i] * r0 + w4[i - 2] * r1 + 32768) >> 16;
    else p = q = i == 6 ? (sgn ? -127 : 0) : (sgn ? 127 : 255);
    double sc = sgn ? 127 : 255;
    *exact = p / sc, *r8 = q / sc;
}

typedef struct { const char *name; double sum, max, rsum, rmax; long n; } Stat;
static void measure(Stat *s, const uint8_t *bc4, const uint8_t *eac, int sgn) {
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            double ex, r8;
            bc4_texel(bc4, x, y, sgn, &ex, &r8);
            double e = eac_texel(eac, x, y, sgn) / (sgn ? 1023.0 : 2047.0);
            double sc = sgn ? 127 : 255, d = fabs(e - ex) * sc, dr = fabs(r8 - ex) * sc;
            s->sum += d, s->rsum += dr, s->n++;
            if (d > s->max) s->max = d;
            if (dr > s->rmax) s->rmax = dr;
        }
}
static void show(const Stat *s) {
    printf("  %-28s mean %.3f max %.3f   (R8: mean %.3f max %.3f)\n", s->name, s->sum / s->n, s->max, s->rsum / s->n, s->rmax);
}

// A plain BC4 encoder for 16 values of 0..255 (signed: -127..127): the 8-value ramp between min and max, nearest index
static void enc_ramp(const int *v, uint8_t *out, int sgn) {
    int lo = v[0], hi = v[0];
    for (int i = 1; i < 16; i++) lo = v[i] < lo ? v[i] : lo, hi = v[i] > hi ? v[i] : hi;
    uint64_t blk = 0;
    if (lo == hi) {  // flat: r0 == r1 (the 6-value mode), every index 0
        blk = (uint64_t)(uint8_t)lo | (uint64_t)(uint8_t)lo << 8;
    } else {
        blk = (uint64_t)(uint8_t)hi | (uint64_t)(uint8_t)lo << 8;
        for (int i = 0; i < 16; i++) {
            int bi = 0;
            double bd = 1e9;
            for (int k = 0; k < 8; k++) {
                double p = k == 0 ? hi : k == 1 ? lo : ((8 - k) * hi + (k - 1) * (double)lo) / 7;
                if (fabs(p - v[i]) < bd) bd = fabs(p - v[i]), bi = k;
            }
            blk |= (uint64_t)bi << (16 + 3 * i);
        }
    }
    memcpy(out, &blk, 8);
}

static void run_set(const char *name, uint8_t *bc4, int n, int sgn, Stat *s) {
    uint8_t *eac = malloc(8ull * n);
    bc4_to_eac(bc4, eac, n, sgn);
    *s = (Stat){name};
    for (int i = 0; i < n; i++) measure(s, bc4 + 8 * i, eac + 8 * i, sgn);
    show(s);
    free(eac);
}

int main(void) {
    enum { N = 20000 };
    uint8_t *bc4 = malloc(8ull * N);
    Stat s;
    for (int sgn = 0; sgn <= 1; sgn++) {
        int lo = sgn ? -127 : 0, hi = sgn ? 127 : 255, rangev = hi - lo;
        printf("%s\n", sgn ? "signed (BC4 SNORM -> EAC R11 SNORM)" : "unsigned (BC4 -> EAC R11)");
        // flat blocks: every value
        int n = 0;
        for (int v = lo; v <= hi; v++) { int vals[16]; for (int i = 0; i < 16; i++) vals[i] = v; enc_ramp(vals, bc4 + 8 * n++, sgn); }
        run_set("flat", bc4, n, sgn, &s);
        CHECK(s.max <= 0.1, "flat blocks off by %.3f (sgn %d)", s.max, sgn);
        // masks: the two extremes only (6-value mode, indices 6 and 7; and the 8-value mode's two endpoints)
        n = 0;
        for (int i = 0; i < 2000; i++) {
            uint64_t r = next(), blk;
            if (i & 1) {
                blk = (r & 0xFFFF);
                if ((sgn ? (int8_t)(blk & 0xFF) > (int8_t)(blk >> 8) : (blk & 0xFF) > (blk >> 8 & 0xFF))) blk = (blk >> 8 & 0xFF) | (blk & 0xFF) << 8;
                for (int t = 0; t < 16; t++) blk |= (uint64_t)(6 + (r >> (16 + t) & 1)) << (16 + 3 * t);
            } else {
                blk = (uint64_t)(uint8_t)hi | (uint64_t)(uint8_t)lo << 8;
                for (int t = 0; t < 16; t++) blk |= (uint64_t)(r >> (16 + t) & 1) << (16 + 3 * t);
            }
            memcpy(bc4 + 8 * n++, &blk, 8);
        }
        run_set("masks (extremes only)", bc4, n, sgn, &s);
        CHECK(s.max <= 1e-9, "mask blocks off by %.3f (sgn %d)", s.max, sgn);
        // two-value edges: random endpoints, only indices 0 and 1
        n = 0;
        for (int i = 0; i < N; i++) {
            int a = lo + (int)(next() % (rangev + 1)), b = lo + (int)(next() % (rangev + 1)), vals[16];
            if (a == b) b = a == hi ? a - 1 : a + 1;
            uint64_t r = next();
            for (int t = 0; t < 16; t++) vals[t] = r >> t & 1 ? (a > b ? a : b) : (a > b ? b : a);
            vals[0] = a > b ? a : b, vals[1] = a > b ? b : a;
            enc_ramp(vals, bc4 + 8 * n++, sgn);
        }
        run_set("two values (edges)", bc4, n, sgn, &s);
        CHECK(s.max <= 2.0 && s.sum / s.n <= 0.4, "two-value blocks off by %.3f, mean %.3f (sgn %d)", s.max, s.sum / s.n, sgn);  // (an exhaustive search's worst: 1.37)
        // gradients of every slope, and noise of every amplitude
        double gmax = 0;
        n = 0;
        for (int i = 0; i < N; i++) {
            double ang = (next() % 6283) / 1000.0, slope = (next() % 4000) / 100.0, c = lo + (double)(next() % (rangev + 1));
            int vals[16];
            for (int t = 0; t < 16; t++) {
                double v = c + slope * ((t & 3) * cos(ang) + (t >> 2) * sin(ang));
                vals[t] = (int)lround(v < lo ? lo : v > hi ? hi : v);
            }
            enc_ramp(vals, bc4 + 8 * n++, sgn);
        }
        run_set("gradients", bc4, n, sgn, &s);
        gmax = s.max;
        CHECK(s.sum / s.n <= 1.5, "gradients mean %.3f (sgn %d)", s.sum / s.n, sgn);
        n = 0;
        for (int i = 0; i < N; i++) {
            int amp = 1 + (int)(next() % 96), c = lo + (int)(next() % (rangev + 1)), vals[16];
            for (int t = 0; t < 16; t++) {
                int v = c + (int)(next() % (2 * amp + 1)) - amp;
                vals[t] = v < lo ? lo : v > hi ? hi : v;
            }
            enc_ramp(vals, bc4 + 8 * n++, sgn);
        }
        run_set("noise", bc4, n, sgn, &s);
        CHECK(s.sum / s.n <= 2.5, "noise mean %.3f (sgn %d)", s.sum / s.n, sgn);
        for (int i = 0; i < N; i++) { uint64_t r = next(); memcpy(bc4 + 8 * i, &r, 8); }
        run_set("random blocks", bc4, N, sgn, &s);
        CHECK(s.n == 16L * N, "count");
        (void)gmax;
    }
    // BC5: the two halves as two BC4 blocks
    {
        uint8_t in[32], a[16], b[16], out[32];
        for (int k = 0; k < 32; k++) in[k] = (uint8_t)next();
        bc5_to_eac(in, out, 2, 1);
        bc4_to_eac(in, a, 1, 1), bc4_to_eac(in + 8, a + 8, 1, 1);
        bc4_to_eac(in + 16, b, 1, 1), bc4_to_eac(in + 24, b + 8, 1, 1);
        CHECK(!memcmp(out, a, 16) && !memcmp(out + 16, b, 16), "bc5 halves");
    }
    // speed: fresh palettes (each fitted) then the same blocks again (cached)
    enum { M = 1 << 21 };
    uint8_t *big = malloc(8ull * M), *o = malloc(8ull * M);
    for (int i = 0; i < M; i++) {
        int vals[16], c = (int)(next() % 256), amp = 1 + (int)(next() % 40);
        for (int t = 0; t < 16; t++) { int v = c + (int)(next() % (2 * amp + 1)) - amp; vals[t] = v < 0 ? 0 : v > 255 ? 255 : v; }
        enc_ramp(vals, big + 8 * i, 0);
    }
    unsigned long long f0 = bc_eac_fits();
    double t0 = now();
    bc4_to_eac(big, o, M, 0);
    double t1 = now();
    bc4_to_eac(big, o, M, 0);
    double t2 = now();
    printf("speed: %d noise blocks: first pass %.1f ms (%llu palettes fitted, %.2f us each), second %.1f ms (%.1f M blocks/s)\n",
           M, (t1 - t0) * 1e3, bc_eac_fits() - f0, (t1 - t0) * 1e6 / (double)(bc_eac_fits() - f0 + 1), (t2 - t1) * 1e3, M / (t2 - t1) / 1e6);
    // warm-up (unsigned, then signed): against the fits an upload would make, the file round trip, and files that must be refused
    {
        const char *paths[2] = {"bc_eac_test_unorm.bin", "bc_eac_test_snorm.bin"};
        enum { S = 40000 };
        uint8_t *sb[2], *od[2], *ow[2];
        for (int sg = 0; sg < 2; sg++) {
            sb[sg] = malloc(8ull * S), od[sg] = malloc(8ull * S), ow[sg] = malloc(8ull * S);
            for (int i = 0; i < S; i++) {  // random blocks, endpoints of both modes, every kind of use
                uint64_t r = next();
                if (sg && i % 7 == 0) r = (r & ~0xFFull) | 0x80;           // (-128 as the first endpoint)
                if (sg && i % 11 == 0) r = (r & ~0xFF00ull) | 0x8000;      // (and as the second)
                memcpy(sb[sg] + 8 * i, &r, 8);
            }
        }
        bc_eac_test_reset();
        for (int sg = 0; sg < 2; sg++) bc4_to_eac(sb[sg], od[sg], S, sg);  // on demand
        CHECK(bc_eac_fits() > 0 && bc_eac_warm_fits() == 0, "on demand: warm counter %llu", (unsigned long long)bc_eac_warm_fits());
        bc_eac_test_reset();
        remove(paths[0]), remove(paths[1]);
        // the fits expected: for each raw pair the kinds valid for its (clamped) order
        unsigned long long want[2] = {0, 0};
        for (int sg = 0; sg < 2; sg++)
            for (int r0 = 0; r0 < 256; r0++)
                for (int r1 = 0; r1 < 256; r1++) {
                    int a0 = sg ? (int8_t)r0 : r0, a1 = sg ? (int8_t)r1 : r1;
                    if (sg && a0 < -127) a0 = -127;
                    if (sg && a1 < -127) a1 = -127;
                    want[sg] += a0 > a1 ? 2 : 7;
                }
        double w0 = now();
        int from_file = bc_eac_warmup_run(paths[0], paths[1]);
        double w1 = now();
        unsigned long long wf = bc_eac_warm_fits();
        printf("warm-up: %llu palettes fitted (%llu unsigned, %llu signed) in %.2f s (%.2f us each), files written\n", wf, want[0], want[1], w1 - w0, (w1 - w0) * 1e6 / (double)(wf + 1));
        CHECK(!from_file && bc_eac_warm_state() == 2 && bc_eac_warm_phase() == 0 && wf == bc_eac_fits() && wf == want[0] + want[1],
              "warm-up ran: %llu fits, wanted %llu", wf, want[0] + want[1]);
        CHECK(want[0] == 295552, "unsigned palettes %llu", want[0]);
        unsigned long long f1 = bc_eac_fits();
        for (int sg = 0; sg < 2; sg++) {
            bc4_to_eac(sb[sg], ow[sg], S, sg);
            CHECK(!memcmp(od[sg], ow[sg], 8ull * S), "%s: warm-up output differs from on demand", sg ? "signed" : "unsigned");
        }
        CHECK(bc_eac_fits() == f1, "uploads after the warm-up still fitted %llu", bc_eac_fits() - f1);
        // every table entry against the fit itself (what an upload would store), and no entry outside the valid kinds
        uint64_t *copy[2];
        for (int sg = 0; sg < 2; sg++) {
            const uint64_t *tb = bc_eac_table(sg);
            long bad = 0, filled = 0;
            for (int r0 = 0; r0 < 256; r0++)
                for (int r1 = 0; r1 < 256; r1++) {
                    int a0 = sg ? (int8_t)r0 : r0, a1 = sg ? (int8_t)r1 : r1;
                    if (sg && a0 < -127) a0 = -127;
                    if (sg && a1 < -127) a1 = -127;
                    for (int kind = 0; kind < 8; kind++) {
                        uint64_t e = tb[(r0 << 8 | r1) << 3 | kind];
                        int valid = a0 > a1 ? kind <= 1 : kind >= 1;
                        if (e >> 63) filled++;
                        if (valid ? e != bc_eac_fit_uncached(r0, r1, sg, kind) : e != 0) bad++;
                    }
                }
            CHECK(bad == 0 && filled == (long)want[sg], "%s table: %ld entries differ from the fit, %ld filled", sg ? "signed" : "unsigned", bad, filled);
            copy[sg] = malloc(sizeof(uint64_t) * 65536 * 8);
            memcpy(copy[sg], tb, sizeof(uint64_t) * 65536 * 8);
        }
        // file round trip: fresh tables load identical, without a single fit
        bc_eac_test_reset();
        CHECK(bc_eac_warmup_run(paths[0], paths[1]) == 1 && bc_eac_warm_state() == 3, "files not loaded");
        for (int sg = 0; sg < 2; sg++)
            CHECK(!memcmp(copy[sg], bc_eac_table(sg), sizeof(uint64_t) * 65536 * 8), "loaded %s table differs", sg ? "signed" : "unsigned");
        CHECK(bc_eac_fits() == 0, "loading fitted %llu", (unsigned long long)bc_eac_fits());
        // one file missing: that table is fitted, the other loaded (state 2)
        bc_eac_test_reset();
        remove(paths[1]);
        CHECK(bc_eac_warmup_run(paths[0], paths[1]) == 0 && bc_eac_warm_state() == 2 && bc_eac_fits() == want[1], "signed alone: fits %llu", (unsigned long long)bc_eac_fits());
        CHECK(!memcmp(copy[1], bc_eac_table(1), sizeof(uint64_t) * 65536 * 8), "refitted signed table differs");
        // the two files are not interchangeable
        bc_eac_test_reset();
        CHECK(bc_eac_cache_load(paths[0], 1) == 0 && bc_eac_cache_load(paths[1], 0) == 0 && bc_eac_fits() == 0 &&
              !(bc_eac_table(0)[(255 << 8 | 0) << 3] >> 63) && !(bc_eac_table(1)[(127 << 8 | 0) << 3] >> 63), "a file loaded as the other sign");
        // refusals: bad magic, other fit version, other file version, not complete, a flipped word, a short file
        for (int sg = 0; sg < 2; sg++) {
            FILE *f = fopen(paths[sg], "rb");
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            rewind(f);
            uint8_t *fb = malloc(sz);
            CHECK(fread(fb, 1, sz, f) == (size_t)sz, "read back");
            fclose(f);
            struct { const char *what; long off; uint8_t xor_; long cut; } bads[] = {
                {"magic", 0, 0x55, 0}, {"file version", 4, 0x01, 0}, {"fit version", 8, 0x01, 0}, {"complete flag", 12, 0x01, 0},
                {"entry word", 32 + 8 * 12345 + 3, 0x10, 0}, {"short file", 0, 0, sz - 100}};
            for (unsigned i = 0; i < sizeof bads / sizeof *bads; i++) {
                uint8_t *x = malloc(sz);
                memcpy(x, fb, sz);
                x[bads[i].off] ^= bads[i].xor_;
                f = fopen("bc_eac_test_bad.bin", "wb");
                fwrite(x, 1, bads[i].cut ? bads[i].cut : sz, f);
                fclose(f);
                free(x);
                bc_eac_test_reset();
                CHECK(bc_eac_cache_load("bc_eac_test_bad.bin", sg) == 0 && bc_eac_table(sg)[0] == 0 && !(bc_eac_table(sg)[(127 << 8 | 0) << 3] >> 63),
                      "bad %s accepted (%s)", bads[i].what, sg ? "signed" : "unsigned");
            }
            free(fb);
        }
        bc_eac_test_reset();
        CHECK(bc_eac_cache_load("bc_eac_test_missing.bin", 0) == 0, "missing file loaded");
        remove("bc_eac_test_bad.bin"), remove(paths[0]), remove(paths[1]);
        for (int sg = 0; sg < 2; sg++) free(copy[sg]), free(sb[sg]), free(od[sg]), free(ow[sg]);
    }
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
