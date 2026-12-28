// ARM Mali CSF pass-entry barrier narrowing and write-back barrier coalescing.
// Included from runtime/nvn/vulkan/device.c, runtime/nvn/vulkan/exec.c, and tools/test_narrow_barriers.c.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if !defined(VK_VERSION_1_0)
#include <vulkan/vulkan_core.h>
#endif

#include "dyn_vi.h"

enum {
    MALI_PROD_COLOR_DS = 1u << 0,
    MALI_PROD_WB_READ = 1u << 1,
    MALI_PROD_IMG_CLEAR = 1u << 2,
};

typedef enum {
    MALI_BAR_NONE = 0,
    MALI_BAR_NARROW_FRAG = 1,
    MALI_BAR_FULL = 2,
} MaliPassBarrierPlan;

typedef struct {
    uint32_t frag_producers;
    bool nonfrag_hazard;
    bool unseen_by_nonfrag;
} MaliBarrierTracker;

static inline bool vk_mali_narrow_barriers_driver_default(uint32_t driver_id, const char *driver_info) {
    if (driver_id == VK_DRIVER_ID_ARM_PROPRIETARY) return vk_arm_driver_major(driver_info) >= 49;
    return false;
}

static inline bool vk_mali_narrow_barriers_want(uint32_t driver_id, const char *driver_info, bool have_driver_props,
                                                const char *env_val, bool sync2, const char **why_out) {
    if (!sync2) {
        if (why_out) *why_out = "no synchronization2";
        return false;
    }
    if (env_val && *env_val) {
        bool en = atoi(env_val) != 0;
        if (why_out) *why_out = en ? "LARECOMP_MALI_NARROW_BARRIERS" : "LARECOMP_MALI_NARROW_BARRIERS=0";
        return en;
    }
    if (!have_driver_props) {
        if (why_out) *why_out = "no driver properties";
        return false;
    }
    bool def = vk_mali_narrow_barriers_driver_default(driver_id, driver_info);
    if (why_out) *why_out = def ? "ARM Mali r49+ default" : "driver excluded by default";
    return def;
}

static inline void vk_mali_bar_reset(MaliBarrierTracker *t) {
    if (!t) return;
    t->frag_producers = 0;
    t->nonfrag_hazard = true;
    t->unseen_by_nonfrag = true;
}

static inline void vk_mali_bar_on_full(MaliBarrierTracker *t) {
    if (!t) return;
    t->frag_producers = 0;
    t->nonfrag_hazard = false;
    t->unseen_by_nonfrag = false;
}

static inline void vk_mali_bar_on_pass_end(MaliBarrierTracker *t, bool had_nonfrag_store) {
    if (!t) return;
    t->frag_producers |= MALI_PROD_COLOR_DS;
    t->unseen_by_nonfrag = true;
    if (had_nonfrag_store) t->nonfrag_hazard = true;
}

static inline void vk_mali_bar_on_wb_read(MaliBarrierTracker *t) {
    if (!t) return;
    t->frag_producers |= MALI_PROD_WB_READ;
}

static inline void vk_mali_bar_on_img_clear(MaliBarrierTracker *t) {
    if (!t) return;
    t->frag_producers |= MALI_PROD_IMG_CLEAR;
    t->unseen_by_nonfrag = true;
}

static inline void vk_mali_bar_on_nonfrag_prod(MaliBarrierTracker *t) {
    if (!t) return;
    t->nonfrag_hazard = true;
    t->unseen_by_nonfrag = true;
}

static inline MaliPassBarrierPlan vk_mali_bar_pass_entry_plan(MaliBarrierTracker *t, bool pass_needs_nonfrag,
                                                              VkMemoryBarrier2 *mb_out) {
    if (!t || t->nonfrag_hazard || (pass_needs_nonfrag && t->unseen_by_nonfrag)) {
        if (t) vk_mali_bar_on_full(t);
        if (mb_out) {
            *mb_out = (VkMemoryBarrier2){
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            };
        }
        return MALI_BAR_FULL;
    }
    if (!t->frag_producers) {
        if (mb_out) memset(mb_out, 0, sizeof *mb_out);
        return MALI_BAR_NONE;
    }
    VkPipelineStageFlags2 src_s = 0;
    VkAccessFlags2 src_a = 0;
    if (t->frag_producers & MALI_PROD_COLOR_DS) {
        src_s |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                 VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        src_a |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    if (t->frag_producers & (MALI_PROD_WB_READ | MALI_PROD_IMG_CLEAR)) {
        src_s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        if (t->frag_producers & MALI_PROD_IMG_CLEAR) src_a |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    t->frag_producers = 0;
    if (mb_out) {
        *mb_out = (VkMemoryBarrier2){
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = src_s,
            .srcAccessMask = src_a,
            .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT |
                             VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT |
                             VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        };
    }
    return MALI_BAR_NARROW_FRAG;
}

static inline VkMemoryBarrier2 vk_mali_wb_pre_copy_barrier(const MaliBarrierTracker *t) {
    bool full_src = !t || t->nonfrag_hazard;
    return (VkMemoryBarrier2){
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = full_src ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                 : (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT),
        .srcAccessMask = full_src ? VK_ACCESS_2_MEMORY_WRITE_BIT
                                  : (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                     VK_ACCESS_2_TRANSFER_WRITE_BIT),
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
    };
}

static inline VkMemoryBarrier2 vk_mali_wb_host_read_barrier(void) {
    return (VkMemoryBarrier2){
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
        .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
    };
}
