// Host/Bionic unit tests for Safeguard 1: O(1) write-tracking dirty-generation skip policy
// and forced invalidation across resident slot creation, merges, and window widening (#607/#731/#831).
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "nvn/vulkan/gres_wt_policy.h"

typedef struct {
    uint64_t lo, hi, checked, wt_gen;
    uint32_t vc_seen_gen;
    bool wt_dirty_seen;
} FakeSlot;

int main(void) {
    // 1. Steady clean slot: skips iff pre_wt_gen != 0, wt_gen matches, vc_seen_gen >= vc_last_dirty_gen, !wt_dirty_seen.
    assert(gres_wt_can_skip(42, 42, 7, 7, false) == true);
    assert(gres_wt_can_skip(42, 42, 9, 7, false) == true);
    assert(gres_wt_can_skip(0, 0, 7, 7, false) == false);
    assert(gres_wt_can_skip(43, 42, 7, 7, false) == false);
    assert(gres_wt_can_skip(42, 42, 6, 7, false) == false);
    assert(gres_wt_can_skip(42, 42, 7, 7, true) == false);

    // 2. WT_HOT_TTL invariant: wt_gen is only stamped non-zero when range_has_hot == false and gen stayed stable.
    assert(gres_wt_next_gen(10, 10, false) == 10);
    assert(gres_wt_next_gen(10, 10, true) == 0);
    assert(gres_wt_next_gen(10, 11, false) == 0);
    assert(gres_wt_next_gen(0, 0, false) == 0);

    // 3. Full-scan predicate: negative/overflow page list, wt_dirty_seen, or unprimed vc_seen_gen == 0 forces full scan.
    assert(gres_wt_needs_full_scan(0, 4096, false, 5) == false);
    assert(gres_wt_needs_full_scan(12, 4096, false, 5) == false);
    assert(gres_wt_needs_full_scan(-1, 4096, false, 5) == true);
    assert(gres_wt_needs_full_scan(4096, 4096, false, 5) == true);
    assert(gres_wt_needs_full_scan(0, 4096, true, 5) == true);
    assert(gres_wt_needs_full_scan(0, 4096, false, 0) == true);

    // 4. Safeguard 1: slot merge / window widening (#607/#831 inventory & arrow-menu transitions).
    // Two previously clean slots merged into a widened slot must invalidate both source slots (forcing
    // pre-copy gres_sync even on the same frame) AND the widened output slot (preventing skip on widened gap).
    FakeSlot old_a = {.lo = 0x100000, .hi = 0x150000, .checked = 900, .wt_gen = 55, .vc_seen_gen = 12, .wt_dirty_seen = false};
    FakeSlot old_b = {.lo = 0x180000, .hi = 0x1d0000, .checked = 900, .wt_gen = 55, .vc_seen_gen = 12, .wt_dirty_seen = false};
    assert(gres_wt_can_skip(55, old_a.wt_gen, old_a.vc_seen_gen, 12, old_a.wt_dirty_seen));
    assert(gres_wt_can_skip(55, old_b.wt_gen, old_b.vc_seen_gen, 12, old_b.wt_dirty_seen));

    // Pre-copy invalidation on overlapped slots clears checked + wt_gen + vc_seen_gen and sets wt_dirty_seen.
    gres_wt_invalidate_slot(&old_a.wt_gen, &old_a.vc_seen_gen, &old_a.wt_dirty_seen, &old_a.checked);
    gres_wt_invalidate_slot(&old_b.wt_gen, &old_b.vc_seen_gen, &old_b.wt_dirty_seen, &old_b.checked);
    assert(old_a.checked == 0 && old_b.checked == 0);
    assert(!gres_wt_can_skip(55, old_a.wt_gen, old_a.vc_seen_gen, 12, old_a.wt_dirty_seen));
    assert(gres_wt_needs_full_scan(0, 4096, old_a.wt_dirty_seen, old_a.vc_seen_gen));

    // Widened merged slot [0x100000, 0x1d0000) covers previously untracked gap [0x150000, 0x180000).
    FakeSlot merged = {.lo = 0x100000, .hi = 0x1d0000, .checked = 900, .wt_gen = 55, .vc_seen_gen = 12, .wt_dirty_seen = false};
    gres_wt_invalidate_slot(&merged.wt_gen, &merged.vc_seen_gen, &merged.wt_dirty_seen, &merged.checked);
    assert(merged.checked == 0 && merged.wt_gen == 0 && merged.vc_seen_gen == 0 && merged.wt_dirty_seen);
    assert(!gres_wt_can_skip(55, merged.wt_gen, merged.vc_seen_gen, 12, merged.wt_dirty_seen));
    assert(gres_wt_needs_full_scan(0, 4096, merged.wt_dirty_seen, merged.vc_seen_gen));

    // Only after a full scan finishes with no hot pages in the widened span may wt_gen be stamped again.
    merged.vc_seen_gen = 12;
    merged.wt_dirty_seen = false;
    merged.wt_gen = gres_wt_next_gen(55, 55, false);
    assert(merged.wt_gen == 55);
    assert(gres_wt_can_skip(55, merged.wt_gen, merged.vc_seen_gen, 12, merged.wt_dirty_seen));

    // Non-merged brand-new slot (checked_out == NULL preserves same-frame checked while forcing next-frame full scan).
    FakeSlot fresh = {.lo = 0x200000, .hi = 0x240000, .checked = 901, .wt_gen = 55, .vc_seen_gen = 12, .wt_dirty_seen = false};
    gres_wt_invalidate_slot(&fresh.wt_gen, &fresh.vc_seen_gen, &fresh.wt_dirty_seen, NULL);
    assert(fresh.checked == 901 && fresh.wt_gen == 0 && fresh.vc_seen_gen == 0 && fresh.wt_dirty_seen);
    assert(!gres_wt_can_skip(55, fresh.wt_gen, fresh.vc_seen_gen, 12, fresh.wt_dirty_seen));
    assert(gres_wt_needs_full_scan(0, 4096, fresh.wt_dirty_seen, fresh.vc_seen_gen));

    puts("PASS: test_gres_wt_policy");
    return 0;
}
