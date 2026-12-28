#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan_core.h>

#include "nvn/vulkan/mali_barriers.h"

int main(void) {
    const uint32_t arm_id = VK_DRIVER_ID_ARM_PROPRIETARY;
    const char *r49 = "v1.r49p1-03bet0";
    const char *r48 = "v1.r48p0-01eac0";
    const char *why = NULL;

    // 1. Gating defaults & env overrides
    assert(vk_mali_narrow_barriers_want(arm_id, r49, true, NULL, true, &why) == true);
    assert(vk_mali_narrow_barriers_want(arm_id, r49, true, "0", true, &why) == false);
    assert(vk_mali_narrow_barriers_want(arm_id, r49, true, "1", true, &why) == true);
    assert(vk_mali_narrow_barriers_want(arm_id, r49, true, "1", false, &why) == false);
    assert(vk_mali_narrow_barriers_want(arm_id, r48, true, NULL, true, &why) == false);
    assert(vk_mali_narrow_barriers_want(VK_DRIVER_ID_MESA_TURNIP, "Turnip", true, NULL, true, &why) == false);
    assert(vk_mali_narrow_barriers_want(VK_DRIVER_ID_QUALCOMM_PROPRIETARY, "Adreno", true, NULL, true, &why) == false);
    assert(vk_mali_narrow_barriers_want(VK_DRIVER_ID_MESA_TURNIP, "Turnip", true, "1", true, &why) == true);
    assert(vk_mali_narrow_barriers_want(arm_id, r49, false, NULL, true, &why) == false);

    // 2. Initial reset fails closed to FULL, then narrows RT -> non-VS-read passes while preserving unseen_by_nonfrag.
    MaliBarrierTracker tr;
    vk_mali_bar_reset(&tr);
    VkMemoryBarrier2 mb;
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_FULL);
    assert(!tr.nonfrag_hazard && !tr.unseen_by_nonfrag && tr.frag_producers == 0);

    // Next pass with clean state is elided (MALI_BAR_NONE).
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_NONE);

    // Pass 1 ends (frag color/DS write only). Pass 2 (no VS/nonfrag read) narrows cleanly!
    vk_mali_bar_on_pass_end(&tr, false);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_NARROW_FRAG);
    assert(mb.srcStageMask == (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT));
    assert((mb.dstStageMask & (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT)) == 0);
    assert(mb.dstStageMask == (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT));
    assert(tr.unseen_by_nonfrag == true);
    assert(tr.frag_producers == 0);

    // 3. Multi-pass chain: Pass 2 writes RT, followed by WB read -> Pass 3 (no VS read) gets WAR ALL_TRANSFER source.
    vk_mali_bar_on_pass_end(&tr, false);
    vk_mali_bar_on_wb_read(&tr);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_NARROW_FRAG);
    assert((mb.srcStageMask & VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT) != 0);
    assert((mb.srcAccessMask & VK_ACCESS_2_TRANSFER_WRITE_BIT) == 0);

    // Pass 4 reads RT in VS (`pass_needs_nonfrag=true`) while unseen_by_nonfrag was preserved across narrow chain!
    assert(vk_mali_bar_pass_entry_plan(&tr, true, &mb) == MALI_BAR_FULL);
    assert(!tr.unseen_by_nonfrag);

    // 4. Pass with nonfrag store (gmem store or tess/geom) forces MALI_BAR_FULL on next pass.
    vk_mali_bar_on_pass_end(&tr, true);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_FULL);

    // 5. Image clear narrows to fragment-only and propagates unseen_by_nonfrag.
    vk_mali_bar_on_img_clear(&tr);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_NARROW_FRAG);
    assert(mb.srcStageMask == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
    assert(mb.srcAccessMask == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    assert(vk_mali_bar_pass_entry_plan(&tr, true, &mb) == MALI_BAR_FULL);

    // 6. Non-fragment producer (compute/copy) forces FULL, cleared cleanly by on_full.
    vk_mali_bar_on_nonfrag_prod(&tr);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_FULL);
    assert(vk_mali_bar_pass_entry_plan(&tr, false, &mb) == MALI_BAR_NONE);

    // 7. Write-back pre-copy & coalesced host-read barrier masks.
    VkMemoryBarrier2 pre_clean = vk_mali_wb_pre_copy_barrier(&tr);
    assert((pre_clean.srcStageMask & VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT) == 0);
    assert(pre_clean.dstStageMask == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
    assert(pre_clean.dstAccessMask == VK_ACCESS_2_TRANSFER_READ_BIT);

    vk_mali_bar_on_nonfrag_prod(&tr);
    VkMemoryBarrier2 pre_dirty = vk_mali_wb_pre_copy_barrier(&tr);
    assert(pre_dirty.srcStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

    VkMemoryBarrier2 host_mb = vk_mali_wb_host_read_barrier();
    assert(host_mb.srcStageMask == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
    assert(host_mb.srcAccessMask == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    assert(host_mb.dstStageMask == VK_PIPELINE_STAGE_2_HOST_BIT);
    assert(host_mb.dstAccessMask == VK_ACCESS_2_HOST_READ_BIT);

    printf("PASS: test_narrow_barriers (gating, 2-domain tracker, unseen_by_nonfrag, WB WAR, clear, nonfrag fallback)\n");
    return 0;
}
