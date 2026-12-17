// NSO modules from a file into their image (runtime/loader.c load_nso; tools/test_nso_loader.c runs it on the PC).
// Before 15/12/2026 the whole file was read into one buffer and the segments decompressed from it: TOTK 1.4.3's main is
// a 35.7 MB file for a 61 MB image, and the copy stayed until its last segment was done. Now the header (0x100 bytes)
// is read and checked first - offsets, sizes and the image's layout against the file - and then:
// - NSO_LOAD_READ (the default): a segment stored as it is read straight into the image; a compressed one read into a
//   buffer the size of the largest compressed segment (main's text: 28.4 MB), reused, freed at the end;
// - NSO_LOAD_MMAP: the file mapped read-only, each segment decompressed from the mapping (file pages, not the app's
//   own memory: the system can drop them), unmapped right after;
// - NSO_LOAD_WHOLE: the file read whole first, as before (the control for an A/B).
// LZ4 blocks as Nintendo stores them; overlapping matches (offset < length) repeat what was just written, byte order.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { NSO_LOAD_READ, NSO_LOAD_MMAP, NSO_LOAD_WHOLE };
enum { NSO_HEADER = 0x100, NSO_MAX_IMAGE = 1u << 30 };

typedef struct {
    uint32_t file_off, mem_off, size, csize;
    bool lz4;
} NsoSeg;

typedef struct {
    NsoSeg seg[3];  // text, ro, data
    uint32_t bss;
    uint64_t image_size;  // (data's end + bss, 16 KB pages)
    uint64_t file_size;
    uint8_t build_id[8];
} NsoInfo;

typedef struct {
    uint64_t temp_bytes;      // the most of our own memory held for the file at once
    uint64_t stored_bytes;    // bytes in the file the segments take
    uint64_t read_ns, decode_ns;
} NsoStats;

static inline uint64_t nso_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// LZ4 block -> dst; the bytes written (short of dstlen: the stream ended early or was damaged)
static inline size_t nso_lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (s >= se) return (size_t)(d - dst);
                b = *s++;
                lit += b;
            } while (b == 255);
        }
        if (lit > (size_t)(de - d) || lit > (size_t)(se - s)) break;
        memcpy(d, s, lit);
        d += lit, s += lit;
        if (s >= se) break;  // (the last sequence: literals only)
        if (se - s < 2) break;
        size_t off = (size_t)s[0] | ((size_t)s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) {
            uint8_t b;
            do {
                if (s >= se) return (size_t)(d - dst);
                b = *s++;
                ml += b;
            } while (b == 255);
        }
        ml += 4;
        if (!off || off > (size_t)(d - dst) || ml > (size_t)(de - d)) break;
        const uint8_t *m = d - off;
        while (ml--) *d++ = *m++;
    }
    return (size_t)(d - dst);
}

// The header (h: NSO_HEADER bytes of a file of file_size) checked: 0 and info filled, or -1 and why
static inline int nso_parse(const uint8_t *h, uint64_t file_size, NsoInfo *info, char *why, size_t cap) {
    memset(info, 0, sizeof *info);
    if (file_size < NSO_HEADER || memcmp(h, "NSO0", 4)) { snprintf(why, cap, "not an NSO (%llu bytes)", (unsigned long long)file_size); return -1; }
    uint32_t flags;
    memcpy(&flags, h + 0xC, 4);
    memcpy(&info->bss, h + 0x3C, 4);
    memcpy(info->build_id, h + 0x40, 8);
    info->file_size = file_size;
    uint64_t end = 0;
    for (int i = 0; i < 3; i++) {
        NsoSeg *s = &info->seg[i];
        memcpy(&s->file_off, h + 0x10 + i * 0x10, 4);
        memcpy(&s->mem_off, h + 0x14 + i * 0x10, 4);
        memcpy(&s->size, h + 0x18 + i * 0x10, 4);
        memcpy(&s->csize, h + 0x60 + i * 4, 4);
        s->lz4 = flags >> i & 1;
        uint64_t stored = s->lz4 ? s->csize : s->size;
        if (s->file_off < NSO_HEADER && stored) { snprintf(why, cap, "segment %d starts inside the header", i); return -1; }
        if ((uint64_t)s->file_off + stored > file_size) {
            snprintf(why, cap, "segment %d (%llu bytes at %#x) runs past the end of the file (%llu bytes): incomplete?", i,
                     (unsigned long long)stored, s->file_off, (unsigned long long)file_size);
            return -1;
        }
        if (s->lz4 && s->size && !s->csize) { snprintf(why, cap, "segment %d: compressed, no bytes", i); return -1; }
        if ((uint64_t)s->mem_off < end) { snprintf(why, cap, "segment %d overlaps the one before it", i); return -1; }
        end = (uint64_t)s->mem_off + s->size;
    }
    if (!info->seg[0].size) { snprintf(why, cap, "no code"); return -1; }
    info->image_size = (end + info->bss + 0x3FFF) & ~0x3FFFull;
    if (info->image_size > NSO_MAX_IMAGE) { snprintf(why, cap, "image of %llu bytes", (unsigned long long)info->image_size); return -1; }
    return 0;
}

static inline bool nso_pread_all(int fd, uint8_t *dst, uint64_t n, uint64_t off) {
    while (n) {
        ssize_t r = pread(fd, dst, n > (1u << 30) ? (1u << 30) : (size_t)n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        dst += r, n -= (uint64_t)r, off += (uint64_t)r;
    }
    return true;
}

// The three segments into image (image_size bytes, zeroed: the BSS stays so). 0, or -1 and why.
static inline int nso_load_segments(int fd, const NsoInfo *info, uint8_t *image, int mode, NsoStats *st, char *why, size_t cap) {
    memset(st, 0, sizeof *st);
    uint64_t maxc = 0;
    for (int i = 0; i < 3; i++) {
        const NsoSeg *s = &info->seg[i];
        st->stored_bytes += s->lz4 ? s->csize : s->size;
        if (s->lz4 && s->csize > maxc) maxc = s->csize;
    }
    const uint8_t *whole = NULL;
    uint8_t *buf = NULL;
    bool own_map = false;
    void *map = MAP_FAILED;
    uint64_t t0 = nso_now_ns();
    if (mode == NSO_LOAD_MMAP) {
        map = mmap(NULL, (size_t)info->file_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map == MAP_FAILED) mode = NSO_LOAD_READ;  // (not a file that maps: read it)
        else whole = (const uint8_t *)map, madvise(map, (size_t)info->file_size, MADV_SEQUENTIAL);
    }
    if (mode == NSO_LOAD_WHOLE) {
        buf = (uint8_t *)malloc((size_t)info->file_size);
        if (!buf || !nso_pread_all(fd, buf, info->file_size, 0)) { free(buf); snprintf(why, cap, "read failed"); return -1; }
        whole = buf;
        st->temp_bytes = info->file_size;
    } else if (mode == NSO_LOAD_READ && maxc) {
        // (a mapping of its own, not malloc: given back to the system when done. A freed malloc block this big stayed
        // resident after the load on the POCO - RssAnon +28 MB against the whole-file mode, 15/12)
        void *m = mmap(NULL, (size_t)maxc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) { snprintf(why, cap, "no memory for %llu bytes", (unsigned long long)maxc); return -1; }
        buf = (uint8_t *)m;
        own_map = true;
        st->temp_bytes = maxc;
    }
    st->read_ns += nso_now_ns() - t0;
    int rc = 0;
    for (int i = 0; i < 3 && !rc; i++) {
        const NsoSeg *s = &info->seg[i];
        uint8_t *dst = image + s->mem_off;
        uint64_t t1 = nso_now_ns();
        if (!s->lz4) {
            if (whole) memcpy(dst, whole + s->file_off, s->size);
            else if (!nso_pread_all(fd, dst, s->size, s->file_off)) { snprintf(why, cap, "segment %d: read failed", i); rc = -1; }
            st->read_ns += nso_now_ns() - t1;
            continue;
        }
        const uint8_t *src = whole ? whole + s->file_off : buf;
        if (!whole && !nso_pread_all(fd, buf, s->csize, s->file_off)) { snprintf(why, cap, "segment %d: read failed", i); rc = -1; break; }
        uint64_t t2 = nso_now_ns();
        st->read_ns += t2 - t1;
        size_t got = nso_lz4_decompress(src, s->csize, dst, s->size);
        st->decode_ns += nso_now_ns() - t2;
        if (got != s->size) { snprintf(why, cap, "segment %d: LZ4 gave %zu of %u bytes", i, got, s->size); rc = -1; }
        if (map != MAP_FAILED) {  // (done with those file pages: the whole pages inside this segment)
            uintptr_t a = ((uintptr_t)(whole + s->file_off) + 4095) & ~(uintptr_t)4095;
            uintptr_t b = (uintptr_t)(whole + s->file_off + s->csize) & ~(uintptr_t)4095;
            if (b > a) madvise((void *)a, b - a, MADV_DONTNEED);
        }
    }
    if (map != MAP_FAILED) munmap(map, (size_t)info->file_size);
    if (own_map) munmap(buf, (size_t)maxc);
    else free(buf);
    return rc;
}
