#ifndef BOTW_VK_PRESENT_RETIRE_H
#define BOTW_VK_PRESENT_RETIRE_H

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#define VK_PR_MAX_IMAGES 16
typedef struct {
    VkDevice device;
    PFN_vkCreateFence create_fence;
    PFN_vkDestroyFence destroy_fence;
    PFN_vkGetFenceStatus fence_status;
    PFN_vkResetFences reset_fences;
    PFN_vkCreateSemaphore create_semaphore;
    PFN_vkDestroySemaphore destroy_semaphore;
} VkPrDispatch;

typedef enum { VK_PR_READY, VK_PR_PREPARED, VK_PR_PENDING, VK_PR_UNCERTAIN, VK_PR_UNQUEUED } VkPrState;
typedef struct { VkFence fence; VkSemaphore done; VkPrState state; } VkPrSlot;
typedef struct {
    uint64_t id;
    uint32_t count;
    bool retiring;
    VkPrDispatch vk;
    VkPrSlot slot[VK_PR_MAX_IMAGES];
} VkPrGeneration;

// Select a matching device extension only after its instance dependency has actually been
// enabled, and its VkPhysicalDeviceSwapchainMaintenance1Features bit queried as true.
const char *vk_pr_pick_extension(bool opted_in, bool feature, bool swapchain_enabled,
                                bool khr_surface_enabled, bool ext_surface_enabled,
                                bool physical_properties2_available,
                                const VkExtensionProperties *device_exts, uint32_t count);
// Adds exactly one per-generation fence while retaining existing display timing pNext nodes.
VkSwapchainPresentFenceInfoEXT vk_pr_present_info(const VkPresentInfoKHR *, const VkFence *);

// Owner-thread only; one native surface/swapchain generation, no handle reuse across generations.
// Pass enabled=true only after negotiating EXT or KHR swapchainMaintenance1 device feature.
VkResult vk_pr_init(VkPrGeneration *, bool enabled, VkPrDispatch, uint64_t generation, uint32_t image_count);
// Call before submitting work that signals done. VK_NOT_READY means do not submit or present yet.
VkResult vk_pr_prepare(VkPrGeneration *, uint32_t image, VkSemaphore *done, VkFence *fence);
// Cancels an unused prepare only if the renderer did not submit a signal operation for done.
void vk_pr_cancel_before_submit(VkPrGeneration *, uint32_t image);
// Call once after vkQueuePresentKHR returns (including errors), after a render signal submission.
void vk_pr_present_result(VkPrGeneration *, uint32_t image, VkResult);
// Prevent further prepares. Does not call any driver wait or destroy.
void vk_pr_begin_retire(VkPrGeneration *);
// Returns VK_SUCCESS only if all enqueued present fences completed and renderer independently
// attests completion of acquired image operations. VK_NOT_READY holds all resources intact.
VkResult vk_pr_poll_retirement(VkPrGeneration *, bool render_complete);
// Frees per-image synchronization handles only after successful poll. Does not own the swapchain.
VkResult vk_pr_destroy_retired(VkPrGeneration *, bool render_complete);
#endif
