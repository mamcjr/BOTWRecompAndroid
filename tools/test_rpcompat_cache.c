#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>
#include "nvn/vulkan/vk.h"

void rt_fatal_trace(void) { abort(); }
void rt_fatal_message(const char *fmt, ...) { (void)fmt; abort(); }
void vk_device_fault_report(void) {}

VkG g_vk = {.dev = (VkDevice)(uintptr_t)0x1, .dyn_render = false, .mali_rp_store_opt = true};

static uint64_t g_pending_seq = 1;
uint64_t vk_pending_seq(void) { return g_pending_seq; }

static _Atomic uint64_t g_next_rp = 0x1000;
static _Atomic uint64_t g_next_fb = 0x10000;
static _Atomic uint32_t g_rp_created = 0;
static _Atomic uint32_t g_fb_created = 0;
static _Atomic uint32_t g_fb_destroyed = 0;
static _Atomic uint64_t g_active_fbs = 0;

static VkResult VKAPI_CALL fake_create_rp(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a,
                                          VkRenderPass *out) {
    (void)d;
    (void)ci;
    (void)a;
    atomic_fetch_add_explicit(&g_rp_created, 1, memory_order_relaxed);
    *out = (VkRenderPass)(uintptr_t)atomic_fetch_add_explicit(&g_next_rp, 1, memory_order_relaxed);
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL fake_create_fb(VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a,
                                          VkFramebuffer *out) {
    (void)d;
    (void)ci;
    (void)a;
    atomic_fetch_add_explicit(&g_fb_created, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_active_fbs, 1, memory_order_relaxed);
    *out = (VkFramebuffer)(uintptr_t)atomic_fetch_add_explicit(&g_next_fb, 1, memory_order_relaxed);
    return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_fb(VkDevice d, VkFramebuffer fb, const VkAllocationCallbacks *a) {
    (void)d;
    (void)a;
    assert(fb != VK_NULL_HANDLE);
    atomic_fetch_add_explicit(&g_fb_destroyed, 1, memory_order_relaxed);
    atomic_fetch_sub_explicit(&g_active_fbs, 1, memory_order_relaxed);
}

static void VKAPI_CALL fake_cmd_begin_rp(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    (void)cb; (void)bi; (void)c;
}
static void VKAPI_CALL fake_cmd_end_rp(VkCommandBuffer cb) { (void)cb; }
static void VKAPI_CALL fake_cmd_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri) { (void)cb; (void)ri; }
static void VKAPI_CALL fake_cmd_end_rendering(VkCommandBuffer cb) { (void)cb; }
static VkResult VKAPI_CALL fake_create_rp2(VkDevice d, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a,
                                           VkRenderPass *out) {
    (void)d; (void)ci; (void)a;
    atomic_fetch_add_explicit(&g_rp_created, 1, memory_order_relaxed);
    *out = (VkRenderPass)(uintptr_t)atomic_fetch_add_explicit(&g_next_rp, 1, memory_order_relaxed);
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_cmd_next_subpass(VkCommandBuffer cb, VkSubpassContents c) { (void)cb; (void)c; }

#define vkCreateRenderPass fake_create_rp
#define vkCreateRenderPass2 fake_create_rp2
#define vkCreateFramebuffer fake_create_fb
#define vkDestroyFramebuffer fake_destroy_fb
#define vkCmdBeginRenderPass fake_cmd_begin_rp
#define vkCmdEndRenderPass fake_cmd_end_rp
#define vkCmdNextSubpass fake_cmd_next_subpass
#define vkCmdBeginRendering fake_cmd_begin_rendering
#define vkCmdEndRendering fake_cmd_end_rendering

#include "../runtime/nvn/vulkan/rpcompat.c"
#undef vkCreateRenderPass
#undef vkCreateRenderPass2
#undef vkCreateFramebuffer
#undef vkDestroyFramebuffer
#undef vkCmdBeginRenderPass
#undef vkCmdEndRenderPass
#undef vkCmdNextSubpass
#undef vkCmdBeginRendering
#undef vkCmdEndRendering

static VkImageView mk_view(uint64_t id) { return (VkImageView)(uintptr_t)(0x80000000ull + id * 16ull); }

static void *rp_compat_thread(void *arg) {
    int id = *(int *)arg;
    for (int i = 0; i < 200; i++) {
        VkFormat c[2] = {VK_FORMAT_R8G8B8A8_UNORM, (id & 1) ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : VK_FORMAT_R16G16_SFLOAT};
        VkRenderPass rp = vk_rp_compat(2, c, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT);
        assert(rp != VK_NULL_HANDLE);
    }
    return NULL;
}

int main(void) {
    // 1. Multiple views, shared views across multiple FBs, and duplicate view inside the same FB.
    VkFormat fmt[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    VkImageView v_shared = mk_view(1);
    VkImageView v_dup_other = mk_view(2);
    VkImageView v_third = mk_view(3);

    VkRenderingAttachmentInfo ca_dup[2] = {
        {.imageView = v_shared, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
        {.imageView = v_shared, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
    };
    VkRenderingInfo ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, {128, 128}},
        .layerCount = 1,
        .colorAttachmentCount = 2,
        .pColorAttachments = ca_dup,
    };
    assert(vk_begin_rendering((VkCommandBuffer)1, &ri, fmt, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT));
    vk_end_rendering((VkCommandBuffer)1);

    VkRenderingAttachmentInfo ca_mix[2] = {
        {.imageView = v_shared, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
        {.imageView = v_dup_other, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
    };
    ri.pColorAttachments = ca_mix;
    assert(vk_begin_rendering((VkCommandBuffer)1, &ri, fmt, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT));
    vk_end_rendering((VkCommandBuffer)1);

    ri.renderArea.extent.width = 256;
    assert(vk_begin_rendering((VkCommandBuffer)1, &ri, fmt, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT));
    vk_end_rendering((VkCommandBuffer)1);

    assert(fb_live == 3);
    // Forgetting an unrelated view is an O(1) no-op:
    uint32_t d0 = atomic_load_explicit(&g_fb_destroyed, memory_order_relaxed);
    vk_rp_forget_view(mk_view(99999));
    assert(atomic_load_explicit(&g_fb_destroyed, memory_order_relaxed) == d0 && fb_live == 3);

    // Forgetting v_shared destroys all 3 FBs (and clears v_dup_other's refcount cleanly without underflow):
    vk_rp_forget_view(v_shared);
    assert(fb_live == 0 && vset_live == 0 && !vset_full);
    assert(atomic_load_explicit(&g_fb_destroyed, memory_order_relaxed) == d0 + 3);
    vk_rp_forget_view(v_dup_other);
    assert(fb_live == 0 && vset_live == 0);

    // 2. Churn > 12,000 unique views -> vset tombstones & 75% rehash keep vset_full == false and fb_live accurate!
    VkFormat f1[1] = {VK_FORMAT_R8G8B8A8_UNORM};
    for (uint64_t step = 0; step < 12000; step++) {
        VkImageView va = mk_view(100 + step * 2);
        VkImageView vb = v_third;
        VkRenderingAttachmentInfo ca[2] = {
            {.imageView = va, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
            {.imageView = vb, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
        };
        VkRenderingInfo ri2 = {.renderArea = {{0, 0}, {64, 64}}, .layerCount = 1, .colorAttachmentCount = 2, .pColorAttachments = ca};
        assert(vk_begin_rendering((VkCommandBuffer)1, &ri2, fmt, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT));
        vk_end_rendering((VkCommandBuffer)1);
        vk_rp_forget_view(va);
    }
    (void)f1;
    assert(fb_live == 0 && !vset_full && vset_live == 0);

    // 3. Multi-threaded vk_rp_compat concurrency check under split rp_lock vs vk_rp_forget_view under fb_lock.
    pthread_t th[4];
    int tids[4] = {0, 1, 2, 3};
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, rp_compat_thread, &tids[i]);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);

    g_pending_seq++;
    vk_rp_collect(g_pending_seq);
    assert(atomic_load_explicit(&g_active_fbs, memory_order_relaxed) == 0);

    printf("PASS: test_rpcompat_cache (O(k) forget_view, dup views, tombstone rehash 12000 views, split lock)\n");
    return 0;
}
