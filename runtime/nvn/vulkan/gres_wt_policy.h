// Pure C policy helpers for O(1) write-tracking dirty-generation skipping on resident global-memory
// arena slots (GaRes) and forced invalidation across slot creation, merges, and window widening (#607/#731/#831).
// Included from runtime/nvn/vulkan/exec.c and standalone host/Bionic unit tests (tools/test_gres_wt_policy.c).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Returns true only when the write-tracking generation and vertex-cache dirty generation both prove
// no CPU write could have occurred to this resident slot since its last synced scan.
// Hard WT_HOT_TTL invariant: wt_gen is only stamped non-zero when plat_wt_range_has_hot() == false.
static inline bool gres_wt_can_skip(uint64_t pre_wt_gen, uint64_t slot_wt_gen, uint32_t slot_vc_seen_gen,
                                    uint32_t vc_last_dirty_gen, bool slot_wt_dirty_seen) {
    return pre_wt_gen != 0 && slot_wt_gen == pre_wt_gen && slot_vc_seen_gen >= vc_last_dirty_gen &&
           !slot_wt_dirty_seen;
}

// Returns true when gres_sync must perform a full-range scan rather than per-page filtering.
static inline bool gres_wt_needs_full_scan(int n_written_pages, int max_pages, bool slot_wt_dirty_seen,
                                           uint32_t slot_vc_seen_gen) {
    return n_written_pages < 0 || n_written_pages >= max_pages || slot_wt_dirty_seen || slot_vc_seen_gen == 0;
}

// Computes the next cached wt_gen stamp for a slot after scanning. Any concurrent WT generation bump
// or active hot page inside the slot forces wt_gen back to 0 so the next frame cannot skip blindly.
static inline uint64_t gres_wt_next_gen(uint64_t pre_wt_gen, uint64_t post_wt_gen, bool range_has_hot) {
    return (!range_has_hot && post_wt_gen != 0 && post_wt_gen == pre_wt_gen) ? post_wt_gen : 0;
}

// Force-invalidates a resident slot's write-tracking skip state whenever slots merge, widen, or are
// newly allocated. If checked_out is non-NULL, also clears the per-frame checked stamp so the slot
// cannot bypass gres_sync on the current frame (e.g., before a slot-to-slot merge copy or after a
// widened window expansion during inventory / arrow-menu transitions).
static inline void gres_wt_invalidate_slot(uint64_t *wt_gen_out, uint32_t *vc_seen_gen_out,
                                           bool *wt_dirty_seen_out, uint64_t *checked_out) {
    if (wt_gen_out) *wt_gen_out = 0;
    if (vc_seen_gen_out) *vc_seen_gen_out = 0;
    if (wt_dirty_seen_out) *wt_dirty_seen_out = true;
    if (checked_out) *checked_out = 0;
}
