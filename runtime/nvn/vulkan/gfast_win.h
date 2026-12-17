// Helper for placed-heap GMap descriptor windows on Android GPUs whose maxStorageBufferRange
// is smaller than the guest heap (e.g., 2047 MB vs 3120 MB on Adreno).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t lo, hi;
} GfastWinRange;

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
