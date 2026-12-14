#include <assert.h>
#include <stdio.h>
#include "nvn/vulkan/gp_attachments.h"

int main(void) {
    VkRenderingAttachmentInfo a = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = (VkImageView)(uintptr_t)1,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo color[3] = {a, a, {0}}, stencil = a;
    color[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    stencil.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    stencil.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0,0},{128,96}}, .layerCount = 1,
        .colorAttachmentCount = 3, .pColorAttachments = color, .pDepthAttachment = &a, .pStencilAttachment = &stencil};
    VkFormat f[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_UNDEFINED};
    GpAttachments p;
    gp_attachments_begin(&p, &ri, f, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, 1, 4, 1);
    assert(p.slots == 3 && p.dropped == 4 && p.active == 0x303 && p.folded == 1);
    assert(p.load == 0x101 && p.clear == 2 && p.store == 0x103);
    assert(p.formats[1] == f[1] && !p.formats[2] && p.formats[8] == p.formats[9]);
    VkClearAttachment ca = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 1};
    gp_attachments_clear(&p, ri.renderArea, &ca);
    ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    gp_attachments_clear(&p, (VkRect2D){{1,0},{127,96}}, &ca);
    assert(p.explicit_full == 2 && p.explicit_other == 0x300);
    ri.colorAttachmentCount = 0;
    ri.pStencilAttachment = NULL;
    gp_attachments_begin(&p, &ri, NULL, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED, 4, 0, 0);
    assert(p.active == 0x100 && p.samples == 4 && !p.explicit_full && !p.explicit_other && !p.formats[1]);
    puts("PASS: attachment masks, clear coverage and reset");
}
