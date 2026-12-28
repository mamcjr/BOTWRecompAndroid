// A render target made without MUTABLE_FORMAT (create_image: fixed_fmt) keeps its own format for views outside its
// format list; vk_view_format is what both the view and the pass / pipeline formats use. Includes the implementation;
// unrelated sections are discarded at link.
#include <stdio.h>
#include "../runtime/nvn/vulkan/textures.c"
#include "../runtime/settings.h"

VkG g_vk;
Settings g_settings;
PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties;
void rt_fatal_trace(void) { abort(); }
void bc_eac_warmup_start(void) {}

static int failures;

static void check(const char *name, VkFormat got, VkFormat want) {
    printf("%s %s: %d (want %d)\n", got == want ? "ok  " : "FAIL", name, got, want);
    failures += got != want;
}

int main(void) {
    NvnTexture t = {.format = 0x25};  // RGBA8_UNORM render target, sRGB twin allowed (Mali RT: create_image)
    TexBackend b = {.format = VK_FORMAT_R8G8B8A8_UNORM, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .fixed_fmt = true,
                    .view_alt = VK_FORMAT_R8G8B8A8_SRGB};
    NvnTextureView uint_view = {.format = 0x27, .setmask = 4}, srgb_view = {.format = 0x38, .setmask = 4};
    // begin_pass before: the requested format whenever the texture's own format is the image's
    VkFormat before = vk_format(uint_view.format);
    printf("(before the fix, begin_pass named %d for the RGBA8_UINT view)\n", before);
    check("fixed RT, UINT view (not in its list): its own format", vk_view_format(&t, &b, &uint_view), VK_FORMAT_R8G8B8A8_UNORM);
    check("fixed RT, sRGB twin view", vk_view_format(&t, &b, &srgb_view), VK_FORMAT_R8G8B8A8_SRGB);
    check("fixed RT, no view", vk_view_format(&t, &b, NULL), VK_FORMAT_R8G8B8A8_UNORM);
    b.fixed_fmt = false;
    check("mutable image, UINT view", vk_view_format(&t, &b, &uint_view), VK_FORMAT_R8G8B8A8_UINT);
    // Fixed FP16 RT without sRGB twin keeps FP16 format across sRGB/UINT views
    TexBackend b_hdr = {.format = VK_FORMAT_R16G16B16A16_SFLOAT, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                        .fixed_fmt = true};
    check("HDR FP16 promoted RT, sRGB view", vk_view_format(&t, &b_hdr, &srgb_view), VK_FORMAT_R16G16B16A16_SFLOAT);
    check("HDR FP16 promoted RT, UINT view", vk_view_format(&t, &b_hdr, &uint_view), VK_FORMAT_R16G16B16A16_SFLOAT);
    if (failures) { printf("test_view_format: %d case(s) failed\n", failures); return 1; }
    printf("test_view_format: all passed\n");
    return 0;
}
