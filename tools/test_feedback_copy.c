// Link just the snapshot path from the Android renderer, with a fake allocator and device.
#include <assert.h>
#include "../runtime/nvn/vulkan/vk.h"
#define vk_image_init_layout(cb, img, aspect) assert(img)
#include "../runtime/nvn/vulkan/exec.c"

VkG g_vk;
static bool is_radv = true;
static VkResult support, alloc_result;
static int attempts, queries;
static VkImageUsageFlags seen[2];
static uint32_t max_width = 3900;
static const VkImageUsageFlags normal = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
static const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

bool vk_driver_is_radv(void) { return is_radv; }
void vk_device_fault_report(void) { abort(); }
void rt_fatal_message(const char *format, ...) { fprintf(stderr, "%s\n", format); abort(); }
void vk_defer_image(VkImage img, VmaAllocation mem) { abort(); }
void vk_views_forget(TexBackend *b) { abort(); }

static VkResult query(VkPhysicalDevice gpu, VkFormat format, VkImageType type, VkImageTiling tiling,
                      VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *p) {
    assert(usage == (normal | color) && type == VK_IMAGE_TYPE_2D && tiling == VK_IMAGE_TILING_OPTIMAL && !flags);
    ++queries;
    *p = (VkImageFormatProperties){.maxExtent = {max_width, 1800, 1}, .sampleCounts = VK_SAMPLE_COUNT_1_BIT};
    return support;
}
PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties = query;

VkResult vmaCreateImage(VmaAllocator a, const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai,
                        VkImage *img, VmaAllocation *mem, VmaAllocationInfo *info) {
    assert(attempts < 2);
    seen[attempts++] = ci->usage;
    if (attempts == 1 && alloc_result) return alloc_result;
    *img = (VkImage)(uintptr_t)1;
    return VK_SUCCESS;
}

static void check(TexBackend src, int expected_queries, int enable) {
    NvnTexture key = {0};
    memset(snaps, 0, sizeof snaps);
    nsnaps = queries = attempts = 0;
    TexBackend *d = snapshot_image(&key, &src);
    assert(d->image && d->format == src.format && d->width == src.width && d->height == src.height);
    assert(d->layers == src.layers && d->levels == src.levels && d->samples == src.samples);
    assert(snapshot_image(&key, &src) == d);
    assert(queries == expected_queries && attempts == (alloc_result ? 2 : 1));
    assert(seen[0] == (normal | (enable ? color : 0)));
    if (alloc_result) assert(seen[1] == normal);
}

int main(void) {
    const char *env = "LARECOMP_VK_SNAPSHOT_COLOR";
    g_vk.props.vendorID = 0x144D;
    g_vk.props.deviceID = 0x04600200;
    TexBackend src = {.format=VK_FORMAT_R8G8B8A8_UNORM, .width=3900, .height=1800,
        .levels=1, .layers=1, .samples=1, .depth=1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    setenv(env, "0", 1); check(src, 0, 0);
    setenv(env, "1", 1); check(src, 1, 1);
    unsetenv(env); check(src, 1, 1);  // (the default)
    is_radv = false; check(src, 0, 0); is_radv = true;
    g_vk.props.deviceID = 0x02600200; check(src, 1, 1); g_vk.props.deviceID = 0x04600200;  // (Xclipse 940 and 960)
    g_vk.props.vendorID++; check(src, 0, 0); g_vk.props.vendorID--;
    src.width = src.height = 512; check(src, 0, 0); src.width = 3900; src.height = 1800;
    src.depth = 3; check(src, 0, 0); src.depth = 1;
    src.layers = 8; check(src, 0, 0); src.layers = 1;
    src.levels = 4; check(src, 0, 0); src.levels = 1;
    src.samples = 4; check(src, 0, 0); src.samples = 1;
    src.aspect = VK_IMAGE_ASPECT_DEPTH_BIT; check(src, 0, 0); src.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    src.format = VK_FORMAT_R16_SFLOAT; check(src, 0, 0);
    const VkFormat formats[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
                                 VK_FORMAT_R32_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32};
    for (int i = 0; i < 4; ++i) { src.format = formats[i]; check(src, 1, 1); }
    max_width = 3000; check(src, 1, 0); max_width = 3900;
    support = VK_ERROR_FORMAT_NOT_SUPPORTED; check(src, 1, 0); support = VK_SUCCESS;
    alloc_result = VK_ERROR_OUT_OF_DEVICE_MEMORY; check(src, 1, 1);
    alloc_result = VK_ERROR_OUT_OF_HOST_MEMORY; check(src, 1, 1);
    alloc_result = VK_ERROR_FORMAT_NOT_SUPPORTED; check(src, 1, 1);
    puts("snapshot allocation PASS");
}
