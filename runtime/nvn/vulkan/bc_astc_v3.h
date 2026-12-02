#pragma once

#include "vk.h"

#ifdef __ANDROID__
#define BC_ASTC_BATCH_BLOCKS 4096u  // 16 bytes per BC block keeps vkCmdUpdateBuffer at or below 64 KiB

static inline bool vk_bc_astc_v3_is_format(VkFormat f) {
    return f == VK_FORMAT_ASTC_4x4_UNORM_BLOCK || f == VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
}

static inline VkFormat vk_bc_astc_v3_color_format(VkFormat bc) {
    switch (bc) {
    case VK_FORMAT_BC2_UNORM_BLOCK:
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case VK_FORMAT_BC2_SRGB_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    default: return VK_FORMAT_UNDEFINED;
    }
}

void vk_bc_astc_v3_init(void);
VkFormat vk_bc_astc_v3_format(VkFormat bc, const VkImageCreateInfo *image);
void vk_bc_astc_v3_upload(VkCommandBuffer cb, VkImage image, VkFormat bc, const uint8_t *blocks,
                          VkBufferImageCopy region);
#endif
