#include "../runtime/nvn/vulkan/present_retire.h"
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int id, allocs, destroyed, fail_on;
static VkResult fences[128];
#define FAKE(type, v) ((type)(uintptr_t)(v))
#define ID(h) ((size_t)(uintptr_t)(h))

static VkResult create_fence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *cb, VkFence *f) {
    assert(d && ci->sType == VK_STRUCTURE_TYPE_FENCE_CREATE_INFO && !ci->flags && !cb);
    if (++allocs == fail_on) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *f = FAKE(VkFence, ++id);
    fences[ID(*f)] = VK_NOT_READY;
    return VK_SUCCESS;
}
static void destroy_fence(VkDevice d, VkFence f, const VkAllocationCallbacks *cb) {
    assert(d && f && !cb);
    ++destroyed;
}
static VkResult fence_status(VkDevice d, VkFence f) {
    assert(d && f);
    return fences[ID(f)];
}
static VkResult reset_fences(VkDevice d, uint32_t n, const VkFence *f) {
    assert(d && n == 1 && fences[ID(*f)] == VK_SUCCESS);
    fences[ID(*f)] = VK_NOT_READY;
    return VK_SUCCESS;
}
static VkResult create_sem(VkDevice d, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *cb, VkSemaphore *s) {
    assert(d && ci->sType == VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO && !ci->flags && !cb);
    if (++allocs == fail_on) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *s = FAKE(VkSemaphore, ++id);
    return VK_SUCCESS;
}
static void destroy_sem(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *cb) {
    assert(d && s && !cb);
    ++destroyed;
}

int main(void) {
    const VkExtensionProperties exts[] = {{VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME, 1},
        {"VK_KHR_swapchain_maintenance1", 1}};
    assert(!vk_pr_pick_extension(false, true, true, true, true, true, exts, 2));
    assert(!vk_pr_pick_extension(true, false, true, true, true, true, exts, 2));
    assert(!vk_pr_pick_extension(true, true, false, true, true, true, exts, 2));
    assert(!vk_pr_pick_extension(true, true, true, false, false, true, exts, 2));
    assert(!vk_pr_pick_extension(true, true, true, true, true, false, exts, 2));
    assert(!vk_pr_pick_extension(true, true, true, true, false, true, exts, 1));
    assert(!strcmp(vk_pr_pick_extension(true, true, true, true, true, true, exts, 2), "VK_KHR_swapchain_maintenance1"));
    assert(!strcmp(vk_pr_pick_extension(true, true, true, false, true, true, exts, 2), exts[0].extensionName));

    const VkPrDispatch d = {FAKE(VkDevice, 1), create_fence, destroy_fence, fence_status, reset_fences, create_sem, destroy_sem};
    VkPrGeneration a = {0}, b = {0};
    assert(vk_pr_init(&a, false, d, 1, 2) == VK_ERROR_FEATURE_NOT_PRESENT && allocs == 0);
    assert(vk_pr_init(&a, true, d, 1, VK_PR_MAX_IMAGES + 1) == VK_ERROR_INITIALIZATION_FAILED && allocs == 0);
    fail_on = 4;
    assert(vk_pr_init(&a, true, d, 1, 2) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(a.id == 0 && destroyed == 3);
    fail_on = 0;
    assert(vk_pr_init(&a, true, d, 1, 2) == VK_SUCCESS);
    assert(vk_pr_init(&b, true, d, 2, 2) == VK_SUCCESS);
    VkSemaphore sa, sb;
    VkFence fa, fb;
    assert(vk_pr_prepare(&a, 0, &sa, &fa) == VK_SUCCESS);
    assert(vk_pr_prepare(&b, 0, &sb, &fb) == VK_SUCCESS);
    assert(sa != sb && fa != fb);
    const VkPresentTimesInfoGOOGLE times = {.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
    const VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = &times, .swapchainCount = 1};
    const VkSwapchainPresentFenceInfoEXT fi = vk_pr_present_info(&pi, &fa);
    assert(fi.pNext == &times && fi.pFences == &fa && fi.swapchainCount == 1);
    vk_pr_begin_retire(&b);
    assert(vk_pr_destroy_retired(&b, true) == VK_NOT_READY); // outstanding prepared call
    vk_pr_cancel_before_submit(&b, 0);
    assert(vk_pr_destroy_retired(&b, true) == VK_SUCCESS);
    vk_pr_present_result(&a, 0, VK_SUBOPTIMAL_KHR);
    assert(vk_pr_prepare(&a, 0, &sa, &fa) == VK_NOT_READY);
    fences[ID(fa)] = VK_SUCCESS; // compositor releases present payloads
    assert(vk_pr_prepare(&a, 0, &sa, &fa) == VK_SUCCESS);
    assert(fences[ID(fa)] == VK_NOT_READY); // reset before reusing
    vk_pr_present_result(&a, 0, VK_ERROR_SURFACE_LOST_KHR);
    assert(vk_pr_prepare(&a, 1, &sa, &fa) == VK_ERROR_INITIALIZATION_FAILED);
    int before = destroyed;
    assert(vk_pr_destroy_retired(&a, true) == VK_NOT_READY); // render drain isn't a present fence
    assert(destroyed == before);
    fences[ID(fa)] = VK_SUCCESS;
    assert(vk_pr_destroy_retired(&a, false) == VK_NOT_READY); // present fence is not render drain
    assert(vk_pr_destroy_retired(&a, true) == VK_SUCCESS);
    assert(a.id == 0 && destroyed == id);
    const VkResult unqueued[] = {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY};
    for (unsigned i = 0; i < sizeof unqueued / sizeof *unqueued; ++i) {
        assert(vk_pr_init(&a, true, d, 3 + i, 1) == VK_SUCCESS);
        assert(vk_pr_prepare(&a, 0, &sa, &fa) == VK_SUCCESS);
        vk_pr_present_result(&a, 0, unqueued[i]);
        assert(a.slot[0].state == VK_PR_UNQUEUED && a.retiring);
        assert(vk_pr_prepare(&a, 0, &sa, &fa) == VK_ERROR_INITIALIZATION_FAILED);
        assert(vk_pr_destroy_retired(&a, false) == VK_NOT_READY);
        assert(vk_pr_destroy_retired(&a, true) == VK_SUCCESS); // no present fence can signal after OOM
    }
    puts("present retirement: capability gate, rollback, per-generation handles, pNext, reuse, loss and unqueued OOM cases passed");
}
