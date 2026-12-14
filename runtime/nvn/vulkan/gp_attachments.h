// Optional GPUPROF_AT metadata for NVN passes. These are API requests, not physical tile transactions.
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

typedef struct {
    uint32_t w, h, samples, slots, dropped, active, load, clear, store, folded, explicit_full, explicit_other;
    VkFormat formats[10];  // color slots 0..7, depth and stencil (possibly the same image)
} GpAttachments;

static inline void gp_attachment(GpAttachments *p, unsigned i, const VkRenderingAttachmentInfo *a, VkFormat format) {
    if (!a || !a->imageView) return;
    uint32_t bit = 1u << i;
    p->formats[i] = format;
    p->active |= bit;
    if (a->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) p->load |= bit;
    if (a->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) p->clear |= bit;
    if (a->storeOp == VK_ATTACHMENT_STORE_OP_STORE) p->store |= bit;
}

static inline void gp_attachments_begin(GpAttachments *p, const VkRenderingInfo *ri, const VkFormat *colors,
                                        VkFormat depth, VkFormat stencil, uint32_t samples, uint32_t dropped, uint32_t folded) {
    *p = (GpAttachments){.w = ri->renderArea.extent.width, .h = ri->renderArea.extent.height, .samples = samples,
                         .slots = ri->colorAttachmentCount, .dropped = dropped, .folded = folded};
    for (uint32_t i = 0; i < p->slots && i < 8; ++i)
        gp_attachment(p, i, &ri->pColorAttachments[i], colors[i]);
    gp_attachment(p, 8, ri->pDepthAttachment, depth);
    gp_attachment(p, 9, ri->pStencilAttachment, stencil);
}

static inline void gp_attachments_clear(GpAttachments *p, VkRect2D rect, const VkClearAttachment *a) {
    uint32_t bits = 0;
    if ((a->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) && a->colorAttachment < 8) bits |= 1u << a->colorAttachment;
    if (a->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) bits |= 1u << 8;
    if (a->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) bits |= 1u << 9;
    if (!rect.offset.x && !rect.offset.y && rect.extent.width == p->w && rect.extent.height == p->h)
        p->explicit_full |= bits;
    else
        p->explicit_other |= bits;
}
