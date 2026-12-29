// Helper for placed-heap GMap descriptor windows on Android GPUs whose maxStorageBufferRange
// is smaller than the guest heap (e.g., 2047 MB vs 3120 MB on Adreno).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t lo, hi;
} GfastWinRange;

// Sorted ranges, those that overlap or nearly touch made one (a small gap costs less than another table entry).
static inline int gfast_merge(GfastWinRange *r, int n) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && r[i].lo <= r[m - 1].hi + 4096) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    return m;
}

// Build a descriptor window [out_base, out_base + out_reach) and populate gmap_tab from sorted,
// non-overlapping, heap-relative ranges. Any ranges completely inside [0, full_reach) are already
// reachable via gmem_, so if the full span from ranges[0].lo exceeds the window reach, the window
// anchors at the first range whose end exceeds full_reach.
static inline int gfast_win_build(const GfastWinRange *ranges, int m, uint64_t gmem_size, uint64_t max_range,
                                  uint64_t align, int gmap_max, uint32_t *gmap_tab, uint64_t *out_base,
                                  uint64_t *out_reach) {
    uint64_t max_r = max_range & ~3ull;
    uint64_t full_reach = gmem_size < max_r ? gmem_size : max_r;
    uint64_t al = align == 0 ? 256ull : (align < 4 ? 4ull : align);
    if (!ranges || m <= 0 || gmap_max <= 0 || !gmem_size || !max_r) {
        if (gmap_tab && gmap_max >= 0) gmap_tab[gmap_max * 4] = 0;
        if (out_base) *out_base = 0;
        if (out_reach) *out_reach = full_reach;
        return 0;
    }
    int start = 0;
    uint64_t base = (ranges[0].lo / al) * al;
    uint64_t win_reach = (gmem_size - base) < max_r ? (gmem_size - base) : max_r;
    if (ranges[m - 1].hi - base > win_reach) {
        for (int i = 0; i < m; i++) {
            if (ranges[i].hi > full_reach) {
                start = i;
                base = (ranges[start].lo / al) * al;
                win_reach = (gmem_size - base) < max_r ? (gmem_size - base) : max_r;
                break;
            }
        }
    }
    int k = 0;
    bool complete = true;
    for (int i = start; i < m; i++) {
        if (ranges[i].hi <= base || ranges[i].lo < base) continue;
        if (k >= gmap_max || ranges[i].hi - base > win_reach) {
            complete = false;
            break;
        }
        gmap_tab[k * 4 + 0] = (uint32_t)ranges[i].lo;
        gmap_tab[k * 4 + 1] = (uint32_t)(ranges[i].hi - ranges[i].lo);
        gmap_tab[k * 4 + 2] = (uint32_t)((ranges[i].lo - base) >> 2);
        k++;
    }
    if (!complete || k == 0) {
        gmap_tab[gmap_max * 4] = 0;
        if (out_base) *out_base = 0;
        if (out_reach) *out_reach = full_reach;
        return 0;
    }
    gmap_tab[gmap_max * 4] = (uint32_t)k;
    if (out_base) *out_base = base;
    if (out_reach) *out_reach = win_reach;
    return k;
}

// No window reaches every range (a 128 MB maxStorageBufferRange, Turnip on Adreno 7xx: the particles' buffers span
// ~175 MB): the ranges are copied into a buffer instead, and the table points into the copy. all: every range the
// shader reads (storage and uniform buffers), rw: those it may write (storage buffers) - both sorted and merged with the
// same gap, so that each rw range lies in one of all. in: the copies heap -> buffer, one per table entry. back: the
// copies buffer -> heap after a storing shader, the rw ranges alone: a uniform buffer written back would undo what the
// CPU wrote into it meanwhile. Too many ranges, or more than cap bytes: rw alone; that too: 0 (nothing in the table).
typedef struct {
    uint64_t heap, buf, size;
} GfastCopy;

static inline int gfast_copy_build(const GfastWinRange *all, int na, const GfastWinRange *rw, int nw, uint64_t cap,
                                   int gmap_max, uint32_t *gmap_tab, GfastCopy *in, GfastCopy *back, int *nback) {
    *nback = 0;
    gmap_tab[gmap_max * 4] = 0;
    for (int pass = 0; pass < 2; pass++) {
        const GfastWinRange *r = pass ? rw : all;
        int n = pass ? nw : na;
        uint64_t total = 0;
        for (int i = 0; i < n; i++) total += (r[i].hi - r[i].lo + 255) & ~255ull;
        if (n <= 0 || n > gmap_max || total > cap) continue;
        uint64_t off = 0;
        int w = 0;
        for (int i = 0; i < n; i++) {
            uint64_t len = r[i].hi - r[i].lo;
            in[i] = (GfastCopy){r[i].lo, off, len};
            gmap_tab[i * 4 + 0] = (uint32_t)r[i].lo;
            gmap_tab[i * 4 + 1] = (uint32_t)len;
            gmap_tab[i * 4 + 2] = (uint32_t)(off >> 2);
            for (; w < nw && rw[w].lo >= r[i].lo && rw[w].hi <= r[i].hi; w++)
                back[(*nback)++] = (GfastCopy){rw[w].lo, off + (rw[w].lo - r[i].lo), rw[w].hi - rw[w].lo};
            off += (len + 255) & ~255ull;
        }
        gmap_tab[gmap_max * 4] = (uint32_t)n;
        return n;
    }
    return 0;
}
