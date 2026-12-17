// runtime/nso_load.h on the PC: the NSO loader against the one it replaced (the whole file read, then decompressed),
// on real modules (paths as arguments: exefs/main, sdk, subsdk0, rtld) and on made-up ones - stored and compressed
// segments mixed, overlapping LZ4 matches, cut and damaged files. WSL (liblz4 for the made-up streams):
//   gcc -O2 -g -Iruntime tools/test_nso_loader.c /usr/lib/x86_64-linux-gnu/liblz4.so.1 -o /tmp/test_nso && /tmp/test_nso <exefs>/main ...
#include <stdio.h>

#include "nso_load.h"

int LZ4_compress_default(const char *src, char *dst, int srcSize, int dstCapacity);  // (liblz4)
int LZ4_compressBound(int inputSize);

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- the loader before 15/12/2026 (runtime/loader.c), its LZ4 and its reads, as they were
static size_t old_lz4(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) { uint8_t b; do { b = *s++; lit += b; } while (b == 255); }
        if (d + lit > de || s + lit > se) break;
        memcpy(d, s, lit);
        d += lit; s += lit;
        if (s >= se) break;
        size_t off = s[0] | (s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) { uint8_t b; do { b = *s++; ml += b; } while (b == 255); }
        ml += 4;
        uint8_t *m = d - off;
        if (m < dst || d + ml > de) break;
        while (ml--) *d++ = *m++;
    }
    return d - dst;
}
static uint8_t *old_load(const uint8_t *raw, uint64_t *size_out) {
    uint32_t flags = *(uint32_t *)(raw + 0xC);
    uint32_t seg[3][3];
    for (int i = 0; i < 3; i++) memcpy(seg[i], raw + 0x10 + i * 0x10, 12);
    uint32_t bss = *(uint32_t *)(raw + 0x3C);
    uint64_t size = (seg[2][1] + seg[2][2] + bss + 0x3FFF) & ~0x3FFFull;
    uint8_t *img = calloc(1, size);
    for (int i = 0; i < 3; i++) {
        uint32_t csize = *(uint32_t *)(raw + 0x60 + i * 4);
        uint8_t *dst = img + seg[i][1];
        if (flags & (1 << i)) {
            size_t got = old_lz4(raw + seg[i][0], csize, dst, seg[i][2]);
            if (got != seg[i][2]) { free(img); return NULL; }
        } else memcpy(dst, raw + seg[i][0], seg[i][2]);
    }
    *size_out = size;
    return img;
}

static uint64_t fnv(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static uint8_t *slurp(const char *path, uint64_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (uint64_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*n ? *n : 1);
    if (fread(p, 1, *n, f) != *n) { free(p); p = NULL; }
    fclose(f);
    return p;
}
static void spit(const char *path, const uint8_t *p, uint64_t n) {
    FILE *f = fopen(path, "wb");
    fwrite(p, 1, n, f);
    fclose(f);
}

// Loads path with the new loader (mode) into a fresh image: the image (NULL: refused) and why
static uint8_t *new_load(const char *path, int mode, NsoInfo *info, NsoStats *st, char *why, size_t cap) {
    int fd = open(path, O_RDONLY);
    struct stat sb;
    uint8_t hdr[NSO_HEADER];
    if (fd < 0 || fstat(fd, &sb)) { snprintf(why, cap, "open"); return NULL; }
    if ((uint64_t)sb.st_size < NSO_HEADER || !nso_pread_all(fd, hdr, sizeof hdr, 0)) memset(hdr, 0, sizeof hdr);
    if (nso_parse(hdr, (uint64_t)sb.st_size, info, why, cap)) { close(fd); return NULL; }
    uint8_t *img = calloc(1, info->image_size);
    if (nso_load_segments(fd, info, img, mode, st, why, cap)) { free(img); img = NULL; }
    close(fd);
    return img;
}

static const char *mode_name[] = {"read", "mmap", "whole"};

// One file: every mode equal to the old loader, byte for byte
static void compare_file(const char *path, bool expect_ok) {
    uint64_t n;
    uint8_t *raw = slurp(path, &n);
    CHECK(raw, "%s: can't read", path);
    if (!raw) return;
    uint64_t osize = 0;
    // (the old loader checked nothing: on a cut file it read past its buffer - ASan - so it runs on the good ones only)
    uint64_t to = nso_now_ns();
    uint8_t *old = expect_ok && n >= NSO_HEADER && !memcmp(raw, "NSO0", 4) ? old_load(raw, &osize) : NULL;
    if (old) printf("    old   decode from memory %.1f ms\n", (nso_now_ns() - to) / 1e6);
    for (int mode = 0; mode < 3; mode++) {
        NsoInfo info;
        NsoStats st;
        char why[256] = "";
        uint64_t t0 = nso_now_ns();
        uint8_t *img = new_load(path, mode, &info, &st, why, sizeof why);
        double ms = (nso_now_ns() - t0) / 1e6;
        if (!expect_ok) {
            CHECK(!img, "%s (%s): should be refused", path, mode_name[mode]);
            if (mode == 0) printf("  %s refused: %s\n", path, why);
            free(img);
            continue;
        }
        CHECK(img, "%s (%s): refused: %s", path, mode_name[mode], why);
        if (!img) continue;
        CHECK(old && osize == info.image_size && !memcmp(old, img, osize), "%s (%s): differs from the old loader", path, mode_name[mode]);
        if (mode == 0) {
            printf("  %s: image %.1f MB, hashes text %016llx ro %016llx data %016llx\n", path, info.image_size / 1e6,
                   (unsigned long long)fnv(img + info.seg[0].mem_off, info.seg[0].size),
                   (unsigned long long)fnv(img + info.seg[1].mem_off, info.seg[1].size),
                   (unsigned long long)fnv(img + info.seg[2].mem_off, info.seg[2].size));
        }
        printf("    %-5s own buffer %6.1f MB (whole file %6.1f MB), %.1f ms (read %.1f, LZ4 %.1f)\n", mode_name[mode],
               st.temp_bytes / 1e6, n / 1e6, ms, st.read_ns / 1e6, st.decode_ns / 1e6);
        free(img);
    }
    free(old);
    free(raw);
}

// A made-up NSO: three segments of the given contents, each stored or LZ4 (flags), into path; its bytes
static uint8_t *make_nso(const char *path, const uint8_t *seg[3], const uint32_t size[3], uint32_t flags, uint32_t bss, uint64_t *len) {
    uint8_t *out = calloc(1, NSO_HEADER + 3 * (uint64_t)LZ4_compressBound(1 << 24));
    memcpy(out, "NSO0", 4);
    memcpy(out + 0xC, &flags, 4);
    memcpy(out + 0x3C, &bss, 4);
    uint64_t at = NSO_HEADER;
    uint32_t mem = 0;
    for (int i = 0; i < 3; i++) {
        uint32_t stored = size[i];
        if (flags >> i & 1) stored = (uint32_t)LZ4_compress_default((const char *)seg[i], (char *)out + at, (int)size[i], LZ4_compressBound(1 << 24));
        else memcpy(out + at, seg[i], size[i]);
        uint32_t fo = (uint32_t)at;
        memcpy(out + 0x10 + i * 0x10, &fo, 4);
        memcpy(out + 0x14 + i * 0x10, &mem, 4);
        memcpy(out + 0x18 + i * 0x10, &size[i], 4);
        memcpy(out + 0x60 + i * 4, &stored, 4);
        at += stored;
        mem = (mem + size[i] + 0xFFF) & ~0xFFFu;
    }
    *len = at;
    spit(path, out, at);
    return out;
}

// --bench <nso>: each compressed segment decoded 7 times into the same (already touched) memory, old and new decoder
static int bench(const char *path) {
    uint64_t n;
    uint8_t *raw = slurp(path, &n);
    NsoInfo info;
    char why[256];
    if (!raw || nso_parse(raw, n, &info, why, sizeof why)) { printf("bench: %s\n", raw ? why : "can't read"); return 1; }
    for (int i = 0; i < 3; i++) {
        const NsoSeg *s = &info.seg[i];
        if (!s->lz4) continue;
        uint8_t *dst = malloc(s->size);
        memset(dst, 0, s->size);
        double best_old = 1e9, best_new = 1e9;
        for (int k = 0; k < 7; k++) {
            uint64_t t0 = nso_now_ns();
            size_t a = old_lz4(raw + s->file_off, s->csize, dst, s->size);
            uint64_t t1 = nso_now_ns();
            size_t b = nso_lz4_decompress(raw + s->file_off, s->csize, dst, s->size);
            uint64_t t2 = nso_now_ns();
            if (a != s->size || b != s->size) { printf("bench: decode failed\n"); return 1; }
            if ((t1 - t0) / 1e6 < best_old) best_old = (t1 - t0) / 1e6;
            if ((t2 - t1) / 1e6 < best_new) best_new = (t2 - t1) / 1e6;
        }
        printf("bench %s segment %d (%.1f -> %.1f MB): old %.1f ms, new %.1f ms (best of 7)\n", path, i, s->csize / 1e6, s->size / 1e6,
               best_old, best_new);
        free(dst);
    }
    free(raw);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--bench")) return bench(argv[2]);
    printf("real modules:\n");
    for (int i = 1; i < argc; i++) compare_file(argv[i], true);

    printf("made-up modules:\n");
    // contents: code-like random words with repeats (matches of every offset, overlapping runs)
    static uint8_t a[3][1 << 20];
    uint32_t rng = 12345;
    for (int s = 0; s < 3; s++)
        for (uint32_t i = 0; i < sizeof a[s]; i++) {
            rng = rng * 1103515245 + 12345;
            uint32_t r = rng >> 16;
            if (i > 64 && (r & 7) < 5) a[s][i] = a[s][i - 1 - (r >> 3) % (s == 0 ? 3 : 61)];  // (offset 1..3: overlaps)
            else a[s][i] = (uint8_t)r;
        }
    const uint8_t *segs[3] = {a[0], a[1], a[2]};
    uint32_t sizes[3] = {sizeof a[0], 300000, 77777};
    const char *tmp = "/tmp/test_nso_made";
    for (uint32_t flags = 0; flags < 8; flags++) {  // every mix of stored and compressed
        uint64_t len;
        uint8_t *f = make_nso(tmp, segs, sizes, flags, 0x1234, &len);
        printf("  flags %u:\n", flags);
        compare_file(tmp, true);
        if (flags == 7) {
            // cut short: every length that drops part of a segment is refused, not read past the end
            for (uint64_t cut = len - 1; cut > NSO_HEADER; cut -= len / 7) {
                spit(tmp, f, cut);
                compare_file(tmp, false);
            }
            // a compressed segment's size too small by one: the stream ends early, refused
            uint8_t *g = malloc(len);
            memcpy(g, f, len);
            uint32_t cs;
            memcpy(&cs, g + 0x60, 4);
            cs -= 1;
            memcpy(g + 0x60, &cs, 4);
            spit(tmp, g, len);
            compare_file(tmp, false);
            // garbage in the stream (a match offset of 0 / before the start): refused, nothing written out of bounds
            memcpy(g, f, len);
            for (uint64_t k = NSO_HEADER; k < NSO_HEADER + 64; k++) g[k] = 0xFF;
            spit(tmp, g, len);
            compare_file(tmp, false);
            // a segment that overlaps the one before it in memory
            memcpy(g, f, len);
            uint32_t mo = 16;
            memcpy(g + 0x14 + 0x10, &mo, 4);
            spit(tmp, g, len);
            compare_file(tmp, false);
            free(g);
        }
        free(f);
    }
    // the decoder alone: an overlapping run (offset 1, 2, 3) and a stream ending in literals
    {
        static uint8_t src[1 << 16], enc[1 << 17], dec[1 << 16];
        for (int off = 1; off <= 8; off++) {
            for (uint32_t i = 0; i < sizeof src; i++) src[i] = i < (uint32_t)off ? (uint8_t)(i * 37 + 1) : src[i - off];
            int n = LZ4_compress_default((const char *)src, (char *)enc, sizeof src, sizeof enc);
            size_t got = nso_lz4_decompress(enc, (size_t)n, dec, sizeof dec);
            size_t got_old = old_lz4(enc, (size_t)n, dec + 0, 0) ;  // (dstlen 0: old breaks at once, nothing written)
            (void)got_old;
            CHECK(got == sizeof src && !memcmp(src, dec, sizeof src), "run of period %d", off);
        }
    }
    printf(fails ? "test_nso_loader: %d FAILED\n" : "test_nso_loader: all passed\n", fails);
    return fails != 0;
}
