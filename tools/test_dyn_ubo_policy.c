#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include "../runtime/nvn/vulkan/dyn_ubo_policy.h"

static bool is_dyn(const VkBindingInfo *binds, int n, uint32_t set, uint32_t b) {
    for (int i = 0; i < n; i++) {
        if (binds[i].set == set && binds[i].binding == b)
            return binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    }
    return false;
}

int main(void) {
    // 1. Typical overloaded shader (36 UBOs across VS + FS, Mali limit = 32):
    //    k1 (binding 1) MUST stay static UNIFORM_BUFFER when exclude_k1=true;
    //    CBPATCH (23) MUST be dynamic (P0); VS/FS 3..16 & 2 balanced 1:1 (P1).
    VkBindingInfo binds[40];
    int n = 0;
    for (uint32_t b = 1; b <= 16; b++) {
        binds[n++] = (VkBindingInfo){.set = 0, .binding = b, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
        binds[n++] = (VkBindingInfo){.set = 1, .binding = b, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    }
    binds[n++] = (VkBindingInfo){.set = 0, .binding = 18, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    binds[n++] = (VkBindingInfo){.set = 1, .binding = 18, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    binds[n++] = (VkBindingInfo){.set = 0, .binding = CBPATCH_BUFFER_INDEX, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    binds[n++] = (VkBindingInfo){.set = 1, .binding = CBPATCH_BUFFER_INDEX, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    binds[n++] = (VkBindingInfo){.set = 0, .binding = 50, .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};

    VkBindingInfo b32[40];
    memcpy(b32, binds, sizeof binds);
    uint32_t used32 = vk_assign_dynamic_ubos(b32, n, 32, true);
    assert(used32 == 32);
    // P0 CBPATCH dynamic in both stages:
    assert(is_dyn(b32, n, 0, CBPATCH_BUFFER_INDEX) && is_dyn(b32, n, 1, CBPATCH_BUFFER_INDEX));
    // k1 binding 1 excluded in both stages:
    assert(!is_dyn(b32, n, 0, 1) && !is_dyn(b32, n, 1, 1));
    // P1 all 3..16 + 2 fit (28 + 2 = 30, + 2 CBPATCH = 32):
    for (uint32_t b = 2; b <= 16; b++) {
        assert(is_dyn(b32, n, 0, b) && is_dyn(b32, n, 1, b));
    }
    // Non-UBO sampler untouched:
    assert(b32[n - 1].type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);

    // 2. Tight budget (limit = 8): P0 takes both CBPATCH (2 slots), P1 interleaves VS/FS slots 3,4,5 (6 slots) -> total 8.
    VkBindingInfo b8[40];
    memcpy(b8, binds, sizeof binds);
    uint32_t used8 = vk_assign_dynamic_ubos(b8, n, 8, true);
    assert(used8 == 8);
    assert(is_dyn(b8, n, 0, CBPATCH_BUFFER_INDEX) && is_dyn(b8, n, 1, CBPATCH_BUFFER_INDEX));
    for (uint32_t b = 3; b <= 5; b++) {
        assert(is_dyn(b8, n, 0, b) && is_dyn(b8, n, 1, b));
    }
    assert(!is_dyn(b8, n, 0, 6) && !is_dyn(b8, n, 1, 6));
    assert(!is_dyn(b8, n, 0, 2) && !is_dyn(b8, n, 1, 2));

    // 3. exclude_k1 = false fallback (LARECOMP_NO_K1_SLAB): binding 1 eligible in P2 when spare slots exist.
    VkBindingInfo b40[40];
    memcpy(b40, binds, sizeof binds);
    uint32_t used40 = vk_assign_dynamic_ubos(b40, n, 64, false);
    assert(used40 == 36);
    assert(is_dyn(b40, n, 0, 1) && is_dyn(b40, n, 1, 1));
    assert(is_dyn(b40, n, 0, 18) && is_dyn(b40, n, 1, 18));

    // 4. limit = 0 (LARECOMP_NO_DYN_UBO): zero conversions.
    VkBindingInfo b0[40];
    memcpy(b0, binds, sizeof binds);
    assert(vk_assign_dynamic_ubos(b0, n, 0, true) == 0);
    assert(!is_dyn(b0, n, 0, CBPATCH_BUFFER_INDEX));

    printf("PASS: test_dyn_ubo_policy (P0 CBPATCH, 1:1 VS/FS interleave, k1 exclusion, fallback, limit=0)\n");
    return 0;
}
