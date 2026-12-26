// O(N) radix sort for vc_flush() pending range keys (4 KiB page-aligned heap offsets).
// Included from runtime/nvn/vulkan/exec.c and tools/test_vc_radix_sort.c.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void vc_flush_insertion_sort_idx(uint64_t *pages, uint32_t *idx, int n) {
    for (int i = 1; i < n; i++) {
        uint64_t kp = pages[i];
        uint32_t ki = idx ? idx[i] : 0;
        int j = i - 1;
        while (j >= 0 && pages[j] > kp) {
            pages[j + 1] = pages[j];
            if (idx) idx[j + 1] = idx[j];
            j--;
        }
        pages[j + 1] = kp;
        if (idx) idx[j + 1] = ki;
    }
}

static inline void vc_flush_radix_pass(const uint64_t *src_p, const uint32_t *src_i, uint64_t *dst_p, uint32_t *dst_i,
                                       int n, uint64_t base, unsigned shift, bool page_shifted) {
    uint32_t count[1024] = {0};
    for (int i = 0; i < n; i++) {
        uint64_t d = page_shifted ? ((src_p[i] - base) >> 12) : src_p[i];
        count[(d >> shift) & 1023u]++;
    }
    uint32_t sum = 0;
    for (int b = 0; b < 1024; b++) {
        uint32_t c = count[b];
        count[b] = sum;
        sum += c;
    }
    for (int i = 0; i < n; i++) {
        uint64_t d = page_shifted ? ((src_p[i] - base) >> 12) : src_p[i];
        uint32_t pos = count[(d >> shift) & 1023u]++;
        dst_p[pos] = src_p[i];
        if (dst_i) dst_i[pos] = src_i[i];
    }
}

static inline void vc_flush_radix_sort_indexed(uint64_t *pages, uint32_t *idx, int n, uint64_t *scratch_p,
                                               uint32_t *scratch_i) {
    if (!pages || n <= 1) return;
    if (n <= 16) {
        vc_flush_insertion_sort_idx(pages, idx, n);
        return;
    }
    uint64_t min_p = pages[0], max_p = pages[0], diff_bits = 0;
    for (int i = 1; i < n; i++) {
        uint64_t v = pages[i];
        diff_bits |= (v ^ min_p);
        if (v < min_p) min_p = v;
        if (v > max_p) max_p = v;
    }
    if (min_p == max_p) return;

    if (!scratch_p) {
        vc_flush_insertion_sort_idx(pages, idx, n);
        return;
    }

    // Fast path for 4 KiB page-aligned spans where low 12 bits are identical:
    // 2 passes cover up to (1 << 20) pages (4 GiB); 3 passes cover up to (1 << 30) pages (4 TiB).
    if ((diff_bits & 0xFFFull) == 0 && (max_p - min_p) < (1ull << 42)) {
        uint64_t page_span = (max_p - min_p) >> 12;
        if (page_span < (1ull << 20)) {
            vc_flush_radix_pass(pages, idx, scratch_p, scratch_i, n, min_p, 0u, true);
            vc_flush_radix_pass(scratch_p, scratch_i, pages, idx, n, min_p, 10u, true);
            return;
        }
        // 3 passes write to scratch_p, then copy back (or do 4th trivial copy-free when possible):
        vc_flush_radix_pass(pages, idx, scratch_p, scratch_i, n, min_p, 0u, true);
        vc_flush_radix_pass(scratch_p, scratch_i, pages, idx, n, min_p, 10u, true);
        vc_flush_radix_pass(pages, idx, scratch_p, scratch_i, n, min_p, 20u, true);
        memcpy(pages, scratch_p, (size_t)n * sizeof(uint64_t));
        if (idx && scratch_i) memcpy(idx, scratch_i, (size_t)n * sizeof(uint32_t));
        return;
    }

    // Full 64-bit fallback (up to 7 passes of 10 bits).
    unsigned passes = 0;
    uint64_t mv = max_p;
    do { passes++; mv >>= 10; } while (mv && passes < 7u);
    uint64_t *cur_p = pages, *alt_p = scratch_p;
    uint32_t *cur_i = idx, *alt_i = scratch_i;
    for (unsigned pass = 0, shift = 0; pass < passes && shift < 64u; pass++, shift += 10u) {
        vc_flush_radix_pass(cur_p, cur_i, alt_p, alt_i, n, 0, shift, false);
        uint64_t *tp = cur_p; cur_p = alt_p; alt_p = tp;
        uint32_t *ti = cur_i; cur_i = alt_i; alt_i = ti;
    }
    if (cur_p != pages) {
        memcpy(pages, cur_p, (size_t)n * sizeof(uint64_t));
        if (idx && cur_i) memcpy(idx, cur_i, (size_t)n * sizeof(uint32_t));
    }
}

static inline void vc_flush_radix_sort(uint64_t *pages, int n, uint64_t *scratch) {
    vc_flush_radix_sort_indexed(pages, NULL, n, scratch, NULL);
}
