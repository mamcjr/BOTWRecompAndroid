#include "present_retire.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

const char *vk_pr_pick_extension(bool opted_in, bool feature, bool swapchain_enabled,
                                bool khr_surface_enabled, bool ext_surface_enabled,
                                bool physical_properties2_available,
                                const VkExtensionProperties *device_exts, uint32_t count) {
    if (!opted_in || !feature || !swapchain_enabled || !physical_properties2_available || !device_exts)
        return NULL;
    // KHR is preferred where both independently complete dependency chains are advertised.
    static const char khr[] = "VK_KHR_swapchain_maintenance1";
    static const char ext[] = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
    bool ext_ok = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (khr_surface_enabled && !strcmp(device_exts[i].extensionName, khr)) return khr;
        if (ext_surface_enabled && !strcmp(device_exts[i].extensionName, ext)) ext_ok = true;
    }
    return ext_ok ? ext : NULL;
}

VkSwapchainPresentFenceInfoEXT vk_pr_present_info(const VkPresentInfoKHR *present, const VkFence *fence) {
    assert(present && present->swapchainCount == 1 && fence && *fence);
    return (VkSwapchainPresentFenceInfoEXT){.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT,
        .pNext = present->pNext, .swapchainCount = 1, .pFences = fence};
}

static void destroy_handles(VkPrGeneration *g) {
    for (uint32_t i = 0; i < g->count; ++i) {
        VkPrSlot *s = &g->slot[i];
        if (s->done) g->vk.destroy_semaphore(g->vk.device, s->done, NULL);
        if (s->fence) g->vk.destroy_fence(g->vk.device, s->fence, NULL);
    }
    *g = (VkPrGeneration){0};
}

VkResult vk_pr_init(VkPrGeneration *g, bool enabled, VkPrDispatch vk, uint64_t id, uint32_t n) {
    if (!enabled) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!g || g->id || !id || !n || n > VK_PR_MAX_IMAGES || !vk.device ||
        !vk.create_fence || !vk.destroy_fence || !vk.fence_status || !vk.reset_fences ||
        !vk.create_semaphore || !vk.destroy_semaphore) return VK_ERROR_INITIALIZATION_FAILED;
    *g = (VkPrGeneration){.id = id, .count = n, .vk = vk};
    const VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < n; ++i) {
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore sem = VK_NULL_HANDLE;
        VkResult r = vk.create_fence(vk.device, &fi, NULL, &fence);
        if (r == VK_SUCCESS) {
            g->slot[i].fence = fence;
            r = vk.create_semaphore(vk.device, &si, NULL, &sem);
        }
        if (r != VK_SUCCESS) {
            destroy_handles(g); // nothing has been submitted
            return r;
        }
        g->slot[i].done = sem;
    }
    return VK_SUCCESS;
}

VkResult vk_pr_prepare(VkPrGeneration *g, uint32_t i, VkSemaphore *done, VkFence *fence) {
    if (!g || g->retiring || i >= g->count || !done || !fence) return VK_ERROR_INITIALIZATION_FAILED;
    VkPrSlot *s = &g->slot[i];
    if (s->state == VK_PR_PENDING) {
        VkResult r = g->vk.fence_status(g->vk.device, s->fence);
        if (r != VK_SUCCESS) return r;
        r = g->vk.reset_fences(g->vk.device, 1, &s->fence);
        if (r != VK_SUCCESS) { s->state = VK_PR_UNCERTAIN; g->retiring = true; return r; }
        s->state = VK_PR_READY;
    }
    if (s->state != VK_PR_READY) return VK_NOT_READY;
    s->state = VK_PR_PREPARED;
    *done = s->done;
    *fence = s->fence;
    return VK_SUCCESS;
}

void vk_pr_cancel_before_submit(VkPrGeneration *g, uint32_t i) {
    assert(i < g->count && g->slot[i].state == VK_PR_PREPARED);
    g->slot[i].state = VK_PR_READY;
}

void vk_pr_present_result(VkPrGeneration *g, uint32_t i, VkResult result) {
    assert(i < g->count && g->slot[i].state == VK_PR_PREPARED);
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
        g->slot[i].state = VK_PR_PENDING;
    } else {
        // QueuePresent OOM guarantees no operations were enqueued and sync is unaffected.
        // Render submission still owns the semaphore until render_complete below; never reuse it.
        // OUT_OF_DATE/SURFACE_LOST do enqueue waits and still need their present fences.
        g->slot[i].state = result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY
            ? VK_PR_UNQUEUED : VK_PR_UNCERTAIN;
        g->retiring = true;
    }
}

void vk_pr_begin_retire(VkPrGeneration *g) { g->retiring = true; }

VkResult vk_pr_poll_retirement(VkPrGeneration *g, bool render_complete) {
    if (!g || !g->id || !g->retiring) return VK_ERROR_INITIALIZATION_FAILED;
    if (!render_complete) return VK_NOT_READY;
    for (uint32_t i = 0; i < g->count; ++i) {
        VkPrSlot *s = &g->slot[i];
        if (s->state == VK_PR_PREPARED) return VK_NOT_READY;
        if (s->state == VK_PR_PENDING || s->state == VK_PR_UNCERTAIN) {
            VkResult r = g->vk.fence_status(g->vk.device, s->fence);
            if (r != VK_SUCCESS) return r;
            s->state = VK_PR_READY; // retiring prevents any reuse, no need to reset
        }
    }
    return VK_SUCCESS;
}

VkResult vk_pr_destroy_retired(VkPrGeneration *g, bool render_complete) {
    VkResult r = vk_pr_poll_retirement(g, render_complete);
    if (r == VK_SUCCESS) destroy_handles(g);
    return r;
}
