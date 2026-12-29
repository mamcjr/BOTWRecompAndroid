// Classic VkRenderPass multi-subpass + VK_EXT_rasterization_order_attachment_access gating and helpers.
// Included from runtime/nvn/vulkan/device.c, runtime/nvn/vulkan/exec.c, runtime/nvn/vulkan/rpcompat.c,
// and tools/test_classic_roaa.c.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "dyn_vi.h"

enum {
    VK_RP_ROAA_NONE = 0,
    VK_RP_ROAA_SINGLE = 1,
    VK_RP_ROAA_SPLIT2 = 2,
};

// Enable classic VkRenderPass multi-subpass + EXT_ROAA by default only on verified ARM Mali r49+ drivers
// running classic VkRenderPass (!dyn_render).
static inline bool vk_classic_roaa_driver_default(uint32_t driver_id, const char *driver_info) {
    if (driver_id == VK_DRIVER_ID_ARM_PROPRIETARY) return vk_arm_driver_major(driver_info) >= 49;
    return false;
}

static inline bool vk_classic_roaa_want(uint32_t driver_id, const char *driver_info, bool have_driver_props,
                                        const char *env_val, bool no_env) {
    if (no_env) return false;
    if (env_val && *env_val) return atoi(env_val) != 0;
    return have_driver_props && vk_classic_roaa_driver_default(driver_id, driver_info);
}

static inline bool vk_classic_roaa_can_enable(bool want_roaa, bool dyn_render, bool sync2, bool have_rp2,
                                              bool have_roaa_ext, bool feat_roaa_color, uint32_t max_input_atts) {
    return want_roaa && !dyn_render && sync2 && have_rp2 && have_roaa_ext && feat_roaa_color && max_input_atts >= 1u;
}

// Look up the color attachment index (0..7) mapped to FS texture slot `tex_slot`, or -1 if none.
static inline int vk_local_read_slot_att(const uint8_t slots[8], const uint8_t atts[8], int tex_slot) {
    if (tex_slot < 0 || tex_slot >= 64) return -1;
    uint8_t want = (uint8_t)(tex_slot + 1);
    for (int i = 0; i < 8 && slots[i]; i++) {
        if (slots[i] == want) return (int)atts[i];
    }
    return -1;
}

// Bitmask of color attachments (0..7) both read via local read (`slots`/`atts`) and written (`write_bits`).
static inline uint8_t vk_local_read_self_write_mask(const uint8_t slots[8], const uint8_t atts[8], uint32_t write_bits) {
    uint8_t self_w = 0;
    for (int i = 0; i < 8 && slots[i]; i++) {
        uint8_t a = atts[i];
        if (a < 8u && ((write_bits >> a) & 1u)) self_w |= (uint8_t)(1u << a);
    }
    return self_w;
}

static inline bool vk_rp_subpass_is_roaa(uint8_t roaa_mode, uint8_t subpass) {
    return (roaa_mode == VK_RP_ROAA_SINGLE && subpass == 0) ||
           (roaa_mode == VK_RP_ROAA_SPLIT2 && subpass == 1);
}

static inline bool vk_rp_key_valid(uint8_t roaa_mode, uint8_t subpass) {
    return (roaa_mode == VK_RP_ROAA_NONE && subpass == 0) ||
           (roaa_mode == VK_RP_ROAA_SINGLE && subpass == 0) ||
           (roaa_mode == VK_RP_ROAA_SPLIT2 && subpass <= 1);
}
