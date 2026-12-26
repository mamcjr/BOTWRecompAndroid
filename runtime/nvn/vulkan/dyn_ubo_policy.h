// Dynamic uniform buffer assignment priority policy under device maxDescriptorSetUniformBuffersDynamic limits.
// Included from runtime/nvn/vulkan/exec.c and tools/test_dyn_ubo_policy.c.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "render_hotpath.h"

static inline bool vk_dyn_ubo_is_k1(const VkBindingInfo *b, bool exclude_k1) {
    return exclude_k1 && b->binding == 1u;
}

// Upgrade UNIFORM_BUFFER bindings in `binds[0..nbinds-1]` up to `limit` total dynamic slots:
//   P0: CBPATCH_BUFFER_INDEX (23) across sets
//   P1: Interleaved 1:1 VS(set 0) / FS(set 1) game UBOs 3..16, then 2
//   P2: Remaining UBO bindings (e.g. 18, 19, 24, 0, plus binding 1 if !exclude_k1)
// Returns number of dynamic UBO bindings assigned.
static inline uint32_t vk_assign_dynamic_ubos(VkBindingInfo *binds, int nbinds, uint32_t limit, bool exclude_k1) {
    if (!binds || nbinds <= 0 || limit == 0) return 0;
    uint32_t used = 0;

    // Count any bindings already marked dynamic before re-applying (safety against double-call).
    for (int i = 0; i < nbinds; i++) {
        if (binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) used++;
    }

    // P0: CBPATCH (binding 23) - changes whenever cbwin_bind patches rows.
    for (int i = 0; i < nbinds && used < limit; i++) {
        if (binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && binds[i].binding == CBPATCH_BUFFER_INDEX) {
            binds[i].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            used++;
        }
    }

    // P1a: Interleaved 1:1 VS(set 0) / FS(set 1) for hot user constant buffers 3..16.
    for (uint32_t ubo_b = 3u; ubo_b <= 16u && used < limit; ubo_b++) {
        for (uint32_t set = 0; set <= 1u && used < limit; set++) {
            for (int i = 0; i < nbinds && used < limit; i++) {
                if (binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                    binds[i].set == set && binds[i].binding == ubo_b) {
                    binds[i].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                    used++;
                }
            }
        }
    }

    // P1b: Interleaved 1:1 VS(set 0) / FS(set 1) for binding 2.
    for (uint32_t set = 0; set <= 1u && used < limit; set++) {
        for (int i = 0; i < nbinds && used < limit; i++) {
            if (binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                binds[i].set == set && binds[i].binding == 2u) {
                binds[i].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                used++;
            }
        }
    }

    // P2: Remaining UBOs (runtime tables 18/19/24, binding 0, or k1 binding 1 if !exclude_k1), excluding k1 when cached.
    for (int i = 0; i < nbinds && used < limit; i++) {
        if (binds[i].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) continue;
        if (vk_dyn_ubo_is_k1(&binds[i], exclude_k1)) continue;
        binds[i].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        used++;
    }

    return used;
}
