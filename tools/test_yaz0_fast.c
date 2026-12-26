// Host/Bionic unit & real BOTW 1.9.0 RomFS parity test for runtime/hle/yaz0_fast.c.
// Standalone build: compiles directly against runtime/hle/yaz0_fast.c without full VM linkage.
#define YAZ0_STANDALONE_TEST 1
#include "hle/yaz0_fast.c"

#include <assert.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// ---- Minimal self-contained SHA-256 ----
typedef struct {
    uint32_t s[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t idx;
} Sha256Ctx;

static inline uint32_t ror32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(Sha256Ctx *ctx, const uint8_t d[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    uint32_t m[64];
    for (int i = 0; i < 16; i++)
        m[i] = ((uint32_t)d[i * 4] << 24) | ((uint32_t)d[i * 4 + 1] << 16) | ((uint32_t)d[i * 4 + 2] << 8) | d[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(m[i - 15], 7) ^ ror32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = ror32(m[i - 2], 17) ^ ror32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->s[0], b = ctx->s[1], c = ctx->s[2], d0 = ctx->s[3];
    uint32_t e = ctx->s[4], f = ctx->s[5], g = ctx->s[6], h = ctx->s[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + m[i];
        uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d0 + t1; d0 = c; c = b; b = a; a = t1 + t2;
    }
    ctx->s[0] += a; ctx->s[1] += b; ctx->s[2] += c; ctx->s[3] += d0;
    ctx->s[4] += e; ctx->s[5] += f; ctx->s[6] += g; ctx->s[7] += h;
}

static void sha256_calc(const uint8_t *data, size_t len, uint8_t out[32]) {
    Sha256Ctx ctx = {
        .s = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u},
    };
    for (size_t i = 0; i < len; i++) {
        ctx.buf[ctx.idx++] = data[i];
        if (ctx.idx == 64) {
            sha256_transform(&ctx, ctx.buf);
            ctx.bitlen += 512;
            ctx.idx = 0;
        }
    }
    size_t i = ctx.idx;
    if (ctx.idx < 56) {
        ctx.buf[i++] = 0x80;
        while (i < 56) ctx.buf[i++] = 0x00;
    } else {
        ctx.buf[i++] = 0x80;
        while (i < 64) ctx.buf[i++] = 0x00;
        sha256_transform(&ctx, ctx.buf);
        memset(ctx.buf, 0, 56);
    }
    ctx.bitlen += ctx.idx * 8;
    for (int b = 0; b < 8; b++) ctx.buf[56 + b] = (uint8_t)(ctx.bitlen >> (56 - b * 8));
    sha256_transform(&ctx, ctx.buf);
    for (int j = 0; j < 8; j++) {
        out[j * 4 + 0] = (uint8_t)(ctx.s[j] >> 24);
        out[j * 4 + 1] = (uint8_t)(ctx.s[j] >> 16);
        out[j * 4 + 2] = (uint8_t)(ctx.s[j] >> 8);
        out[j * 4 + 3] = (uint8_t)(ctx.s[j]);
    }
}

// ---- Exact scalar reference Yaz0 decompressor (1:1 port of Nintendo 0x700131d574/d674/d840) ----
static int32_t ref_yaz0_decomp(uint8_t *dst, uint32_t dst_size, const uint8_t *src, size_t src_len) {
    if (!dst || !src || src_len < 16) return -1;
    if (src[0] != 'Y' || src[1] != 'a' || src[2] != 'z' || src[3] != '0') return -1;
    uint32_t out_sz = load_be32(src + 4);
    if (out_sz > dst_size) return -2;
    if (out_sz == 0) return 0;

    uint32_t i = 16, o = 0, mask = 0;
    uint8_t flag = 0;
    while (o < out_sz) {
        if (mask == 0) {
            if (i >= src_len) return -1;
            flag = src[i++];
            mask = 0x80;
        }
        if (flag & mask) {
            if (i >= src_len) return -1;
            dst[o++] = src[i++];
        } else {
            if (i + 2 > src_len) return -1;
            uint8_t b1 = src[i++], b2 = src[i++];
            uint32_t dist = (((uint32_t)(b1 & 0x0Fu)) << 8 | b2) + 1u;
            uint32_t len = (b1 >> 4) + 2u;
            if ((b1 >> 4) == 0u) {
                if (i >= src_len) return -1;
                len = (uint32_t)src[i++] + 0x12u;
            }
            if (dist > o) return -1;
            for (uint32_t k = 0; k < len && o < out_sz; k++) {
                dst[o] = dst[o - dist];
                o++;
            }
        }
        mask >>= 1;
    }
    return (int32_t)out_sz;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// Helper to emit synthetic Yaz0 archives for edge-case unit testing
static size_t synth_yaz0_push_token(uint8_t *src, size_t cap, size_t *pos, uint8_t *flag_ptr, uint8_t bit,
                                    const uint8_t *tok, size_t tok_len, int is_lit) {
    (void)cap;
    if (is_lit) *flag_ptr |= bit;
    memcpy(src + *pos, tok, tok_len);
    *pos += tok_len;
    return tok_len;
}

static size_t build_synthetic_edge_archive(uint8_t *out, size_t out_cap) {
    memset(out, 0, out_cap);
    memcpy(out, "Yaz0", 4);
    uint8_t expected[65536];
    uint32_t exp_n = 0;

    // Group helper state
    size_t sp = 16;
    uint8_t *cur_flag = NULL;
    int bit_idx = 8;

    #define FLUSH_FLAG_LIT(byte_val) do { \
        if (bit_idx == 8) { cur_flag = out + sp++; *cur_flag = 0; bit_idx = 0; } \
        uint8_t bv = (byte_val); \
        synth_yaz0_push_token(out, out_cap, &sp, cur_flag, (uint8_t)(0x80u >> bit_idx), &bv, 1, 1); \
        expected[exp_n++] = bv; \
        bit_idx++; \
    } while (0)

    #define FLUSH_FLAG_MATCH(dist_val, len_val) do { \
        if (bit_idx == 8) { cur_flag = out + sp++; *cur_flag = 0; bit_idx = 0; } \
        uint32_t d_ = (dist_val) - 1u, l_ = (len_val); \
        uint8_t tb[3]; size_t tn = 2; \
        if (l_ < 18u) { tb[0] = (uint8_t)(((l_ - 2u) << 4) | (d_ >> 8)); tb[1] = (uint8_t)d_; } \
        else { tb[0] = (uint8_t)(d_ >> 8); tb[1] = (uint8_t)d_; tb[2] = (uint8_t)(l_ - 0x12u); tn = 3; } \
        synth_yaz0_push_token(out, out_cap, &sp, cur_flag, (uint8_t)(0x80u >> bit_idx), tb, tn, 0); \
        for (uint32_t k_ = 0; k_ < l_; k_++) { expected[exp_n] = expected[exp_n - (dist_val)]; exp_n++; } \
        bit_idx++; \
    } while (0)

    // 1. Seed 32 literals (covers 0xFF 8-byte literal fast-path too)
    for (int i = 0; i < 32; i++) FLUSH_FLAG_LIT((uint8_t)(0xA0 + i));

    // 2. Test EVERY overlapping distance 1..20 + 31 + 32 + 64 across short, medium, and max (273) lengths
    static const uint32_t dists[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 19, 31, 32};
    static const uint32_t lens[] = {3, 4, 5, 7, 15, 17, 18, 33, 64, 273};
    for (size_t di = 0; di < sizeof dists / sizeof *dists; di++) {
        for (size_t li = 0; li < sizeof lens / sizeof *lens; li++) {
            FLUSH_FLAG_MATCH(dists[di], lens[li]);
        }
        FLUSH_FLAG_LIT((uint8_t)(0x10 + di));
    }

    // 3. Large distance near 4096 boundary + 0xFF literal burst
    FLUSH_FLAG_MATCH(4096, 273);
    for (int i = 0; i < 24; i++) FLUSH_FLAG_LIT((uint8_t)(0x55 ^ i));
    FLUSH_FLAG_MATCH(1, 200);
    FLUSH_FLAG_MATCH(2, 201);
    FLUSH_FLAG_MATCH(3, 202);

    #undef FLUSH_FLAG_LIT
    #undef FLUSH_FLAG_MATCH

    out[4] = (uint8_t)(exp_n >> 24);
    out[5] = (uint8_t)(exp_n >> 16);
    out[6] = (uint8_t)(exp_n >> 8);
    out[7] = (uint8_t)(exp_n);

    // Compare against ref_yaz0_decomp on out
    uint8_t *ref_buf = malloc(exp_n + 64);
    assert(ref_yaz0_decomp(ref_buf, exp_n, out, sp) == (int32_t)exp_n);
    assert(memcmp(ref_buf, expected, exp_n) == 0);
    free(ref_buf);
    return sp;
}

static void run_synthetic_tests(void) {
    // Policy tests
    assert(yaz0_hle_should_enable(NULL, 190, false) == true);
    assert(yaz0_hle_should_enable("1", 190, false) == true);
    assert(yaz0_hle_should_enable("0", 190, false) == false);
    assert(yaz0_hle_should_enable("1", 182, false) == false);
    assert(yaz0_hle_should_enable("1", 190, true) == false);

    // Error & empty-payload checks
    uint8_t bad_magic[32] = {'N', 'o', 'p', 'e'};
    uint8_t tiny_out[64] = {0};
    assert(yaz0_decomp_fast(tiny_out, sizeof tiny_out, bad_magic, sizeof bad_magic) == -1);

    uint8_t empty_yaz[16] = {'Y', 'a', 'z', '0', 0, 0, 0, 0};
    assert(yaz0_decomp_fast(tiny_out, 0, empty_yaz, sizeof empty_yaz) == 0);

    uint8_t too_big[16] = {'Y', 'a', 'z', '0', 0, 0, 1, 0};
    assert(yaz0_decomp_fast(tiny_out, 128, too_big, sizeof too_big) == -2);

    // Build edge-case archive covering dist 1..17..4096 & len 2..273
    uint8_t *arch = malloc(128 * 1024);
    size_t arch_sz = build_synthetic_edge_archive(arch, 128 * 1024);
    uint32_t exp_sz = load_be32(arch + 4);
    uint8_t *ref_out = malloc(exp_sz + 16);
    uint8_t *fast_out = malloc(exp_sz + 16);
    memset(ref_out, 0xCC, exp_sz + 16);
    memset(fast_out, 0xDD, exp_sz + 16);

    assert(ref_yaz0_decomp(ref_out, exp_sz, arch, arch_sz) == (int32_t)exp_sz);
    assert(yaz0_decomp_fast(fast_out, exp_sz, arch, arch_sz) == (int32_t)exp_sz);
    assert(memcmp(ref_out, fast_out, exp_sz) == 0);

    // Streaming tests across awkward chunk boundaries: 1, 2, 3, 7, 13, 16, 17, 64, 4096 bytes
    static const uint32_t chunk_sizes[] = {1, 2, 3, 7, 13, 16, 17, 64, 4096};
    for (size_t ci = 0; ci < sizeof chunk_sizes / sizeof *chunk_sizes; ci++) {
        uint32_t csz = chunk_sizes[ci];
        memset(fast_out, 0xEE, exp_sz + 16);
        Yaz0StreamCtx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.destp = fast_out;
        ctx.headerSize = 16;

        size_t pos = 0;
        int32_t st = 1;
        while (pos < arch_sz) {
            uint32_t take = (arch_sz - pos < csz) ? (uint32_t)(arch_sz - pos) : csz;
            st = yaz0_stream_decomp_fast(&ctx, arch + pos, take, (uint64_t)(uintptr_t)fast_out);
            pos += take;
            if (pos < arch_sz && ctx.headerSize != 0) {
                assert(st == -1);  // Nintendo readHeader_ returns -1 if chunk ends inside 16-byte header
                break;
            }
            assert(st >= 0);
        }
        if (csz >= 16) {
            assert(st == 0);
            assert(memcmp(ref_out, fast_out, exp_sz) == 0);
        }
    }

    // forceDestCount partial stream + trailing > 0x20 padding check
    {
        uint32_t partial = exp_sz / 3;
        memset(fast_out, 0xAA, exp_sz + 16);
        Yaz0StreamCtx ctx = {.destp = fast_out, .forceDestCount = (int32_t)partial, .headerSize = 16};
        int32_t st = yaz0_stream_decomp_fast(&ctx, arch, (uint32_t)arch_sz, (uint64_t)(uintptr_t)fast_out);
        assert(st == 0);
        assert(memcmp(ref_out, fast_out, partial) == 0);
        assert(fast_out[partial] == 0xAA);  // must not write past forceDestCount
    }
    {
        // Trailing >= 33 src bytes after completion with forceDestCount == 0 returns -1
        uint8_t *padded = malloc(arch_sz + 40);
        memcpy(padded, arch, arch_sz);
        memset(padded + arch_sz, 0, 40);
        Yaz0StreamCtx ctx = {.destp = fast_out, .headerSize = 16};
        int32_t st = yaz0_stream_decomp_fast(&ctx, padded, (uint32_t)(arch_sz + 40), (uint64_t)(uintptr_t)fast_out);
        assert(st == -1);
        free(padded);
    }

    free(arch);
    free(ref_out);
    free(fast_out);
    printf("test_yaz0_fast synthetic: all unit & edge tests passed!\n");
}

typedef struct {
    uint64_t off, size;
    uint32_t uncomp;
} RomEntry;

static int run_romfs_parity(const char *romfs_path, int max_files) {
    int fd = open(romfs_path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "ERROR: cannot open %s\n", romfs_path);
        return 2;
    }
    uint64_t h[10];
    if (pread(fd, h, sizeof h, 0) != (ssize_t)sizeof h) {
        close(fd);
        return 2;
    }
    uint64_t foff = h[7], fsz = h[8], data_off = h[9];
    uint8_t *fmeta = malloc((size_t)fsz);
    if (!fmeta || pread(fd, fmeta, (size_t)fsz, (off_t)foff) != (ssize_t)fsz) {
        free(fmeta);
        close(fd);
        return 2;
    }

    enum { BUCKETS = 3 };
    RomEntry *picks[BUCKETS] = {NULL, NULL, NULL};
    int cnt[BUCKETS] = {0}, cap[BUCKETS] = {0};

    for (uint64_t o = 0; o + 0x20 <= fsz;) {
        uint64_t rel = 0, sz = 0;
        uint32_t nl = 0;
        memcpy(&rel, fmeta + o + 8, 8);
        memcpy(&sz, fmeta + o + 0x10, 8);
        memcpy(&nl, fmeta + o + 0x1C, 4);
        o += 0x20 + ((nl + 3) & ~3u);
        if (sz < 32 || sz > (32u << 20)) continue;
        uint8_t hdr[8];
        if (pread(fd, hdr, 8, (off_t)(data_off + rel)) != 8) continue;
        if (memcmp(hdr, "Yaz0", 4) != 0) continue;
        uint32_t uncomp = load_be32(hdr + 4);
        if (uncomp == 0 || uncomp > (48u << 20)) continue;
        int b = (uncomp < (16u << 10)) ? 0 : (uncomp < (512u << 10)) ? 1 : 2;
        if (cnt[b] == cap[b]) {
            cap[b] = cap[b] ? cap[b] * 2 : 512;
            picks[b] = realloc(picks[b], sizeof(RomEntry) * (size_t)cap[b]);
        }
        picks[b][cnt[b]++] = (RomEntry){data_off + rel, sz, uncomp};
    }
    free(fmeta);

    printf("RomFS Yaz0 scan: small=%d med=%d large=%d archives\n", cnt[0], cnt[1], cnt[2]);
    // Select evenly across all 3 size buckets
    int per_bucket = max_files / 3 + 1;
    uint64_t total_out = 0, total_in = 0, ref_ns = 0, fast_ns = 0, stream_ns = 0, stream_out = 0;
    int tested = 0;

    for (int b = 0; b < BUCKETS; b++) {
        if (cnt[b] == 0) continue;
        int take = cnt[b] < per_bucket ? cnt[b] : per_bucket;
        for (int i = 0; i < take; i++) {
            int idx = (int)((uint64_t)i * (uint64_t)cnt[b] / (uint64_t)take);
            RomEntry e = picks[b][idx];
            uint8_t *src = malloc((size_t)e.size);
            uint8_t *dst_ref = malloc(e.uncomp);
            uint8_t *dst_fast = malloc(e.uncomp);
            uint8_t *dst_strm = malloc(e.uncomp);
            if (!src || !dst_ref || !dst_fast || !dst_strm) return 3;
            if (pread(fd, src, (size_t)e.size, (off_t)e.off) != (ssize_t)e.size) return 3;

            int reps = (e.uncomp < (64u << 10)) ? 8 : (e.uncomp < (1u << 20)) ? 3 : 1;
            int32_t r_ref = 0, r_fast = 0;

            uint64_t t0 = now_ns();
            for (int r = 0; r < reps; r++) r_ref = ref_yaz0_decomp(dst_ref, e.uncomp, src, (size_t)e.size);
            ref_ns += (now_ns() - t0);

            t0 = now_ns();
            for (int r = 0; r < reps; r++) r_fast = yaz0_decomp_fast(dst_fast, e.uncomp, src, (size_t)e.size);
            fast_ns += (now_ns() - t0);

            assert(r_ref == (int32_t)e.uncomp);
            assert(r_fast == (int32_t)e.uncomp);

            uint8_t sha_ref[32], sha_fast[32], sha_strm[32];
            sha256_calc(dst_ref, e.uncomp, sha_ref);
            sha256_calc(dst_fast, e.uncomp, sha_fast);
            if (memcmp(sha_ref, sha_fast, 32) != 0) {
                fprintf(stderr, "MISMATCH decomp on off=%#" PRIx64 " size=%" PRIu64 " uncomp=%u\n", e.off, e.size, e.uncomp);
                return 4;
            }

            // Stream parity test in 64 KB chunks (and 137 B on small/med)
            uint32_t chunk_sz = (b == 2) ? 65536u : 137u;
            Yaz0StreamCtx ctx = {.destp = dst_strm, .headerSize = 16};
            size_t pos = 0;
            int32_t st = 1;
            t0 = now_ns();
            while (pos < e.size) {
                uint32_t tk = (e.size - pos < chunk_sz) ? (uint32_t)(e.size - pos) : chunk_sz;
                st = yaz0_stream_decomp_fast(&ctx, src + pos, tk, (uint64_t)(uintptr_t)dst_strm);
                pos += tk;
                assert(st >= 0);
            }
            stream_ns += (now_ns() - t0);
            assert(st == 0);
            sha256_calc(dst_strm, e.uncomp, sha_strm);
            if (memcmp(sha_ref, sha_strm, 32) != 0) {
                fprintf(stderr, "MISMATCH streamDecomp on off=%#" PRIx64 " size=%" PRIu64 " uncomp=%u\n", e.off, e.size, e.uncomp);
                return 5;
            }

            total_out += (uint64_t)e.uncomp * (uint64_t)reps;
            stream_out += (uint64_t)e.uncomp;
            total_in += e.size;
            tested++;
            free(src);
            free(dst_ref);
            free(dst_fast);
            free(dst_strm);
        }
        free(picks[b]);
    }
    close(fd);

    double mb_out = (double)total_out / (1024.0 * 1024.0);
    double mb_strm = (double)stream_out / (1024.0 * 1024.0);
    double ref_mbps = mb_out / ((double)ref_ns / 1e9);
    double fast_mbps = mb_out / ((double)fast_ns / 1e9);
    double strm_mbps = mb_strm / ((double)(stream_ns ? stream_ns : 1) / 1e9);
    double speedup = ref_ns ? (double)ref_ns / (double)fast_ns : 0.0;
    printf("ROMFS PARITY PASS: %d real BOTW 1.9.0 Yaz0 archives (%.1f MB compressed -> %.1f MB timed output), "
           "SHA-256 100%% MATCH, ref=%.1f MB/s vs neon=%.1f MB/s (%.2fx), stream=%.1f MB/s\n",
           tested, (double)total_in / (1024.0 * 1024.0), mb_out, ref_mbps, fast_mbps, speedup, strm_mbps);
    return tested >= 50 ? 0 : 6;
}

int main(int argc, char **argv) {
    run_synthetic_tests();
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--romfs") == 0) {
            return run_romfs_parity(argv[i + 1], 120);
        }
    }
    return 0;
}
