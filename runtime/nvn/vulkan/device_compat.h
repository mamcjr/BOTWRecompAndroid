// Features already requested unconditionally by this backend. Diagnose them before vkCreateDevice.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(VK_VERSION_1_0)
#include <vulkan/vulkan_core.h>
#endif

#define VK_BACKEND_PIPELINE_CACHE_MAX (64u * 1024u * 1024u)
static inline uint32_t vk_backend_read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
// Only the public header is checked; opaque driver payload integrity is not established here.
static inline VkBool32 vk_backend_cache_compatible(const uint8_t *p, size_t size, const VkPhysicalDeviceProperties *gpu) {
    if (!p || size < 32 || size > VK_BACKEND_PIPELINE_CACHE_MAX) return VK_FALSE;
    if (vk_backend_read_le32(p) != 32 || vk_backend_read_le32(p + 4) != VK_PIPELINE_CACHE_HEADER_VERSION_ONE ||
        vk_backend_read_le32(p + 8) != gpu->vendorID || vk_backend_read_le32(p + 12) != gpu->deviceID) return VK_FALSE;
    for (unsigned i = 0; i < VK_UUID_SIZE; i++) if (p[16 + i] != gpu->pipelineCacheUUID[i]) return VK_FALSE;
    return VK_TRUE;
}

static inline VkCompositeAlphaFlagBitsKHR vk_backend_composite_alpha(VkCompositeAlphaFlagsKHR supported) {
    const VkCompositeAlphaFlagBitsKHR preferred[] = {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR};
    for (unsigned i = 0; i < sizeof preferred / sizeof *preferred; i++)
        if (supported & preferred[i]) return preferred[i];
    return (VkCompositeAlphaFlagBitsKHR)0;
}

static inline VkImageUsageFlags vk_backend_swapchain_usage(VkImageUsageFlags supported) {
    if (!(supported & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return 0;
    // Rendering requires color attachment; transfer-source is only for window screenshots. No transfer-dst commands.
    return VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (supported & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

static inline VkBool32 vk_backend_queue_supported(const VkQueueFamilyProperties *queue, VkResult result, VkBool32 present) {
    const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    return result == VK_SUCCESS && present && queue->queueCount && (queue->queueFlags & required) == required;
}

// Samplers use VK_FORMAT_UNDEFINED, so both bits are needed for the existing custom-border path.
static inline VkBool32 vk_backend_border_supported(const VkPhysicalDeviceCustomBorderColorFeaturesEXT *features) {
    return features->customBorderColors && features->customBorderColorWithoutFormat;
}

static inline const char *vk_missing_backend_feature(const VkPhysicalDeviceVulkan11Features *v11,
                                                     const VkPhysicalDeviceVulkan12Features *v12,
                                                     const VkPhysicalDeviceVulkan13Features *v13) {
    (void)v11;  // (16-bit storage is optional: no shader declares it, and the Adreno 610 under Turnip lacks it)
    if (!v12->timelineSemaphore) return "timelineSemaphore";
    if (!v12->samplerMirrorClampToEdge) return "samplerMirrorClampToEdge";
    // (scalarBlockLayout: optional - no shader of ours needs it, device.c OPT_SBL; dynamicRendering: optional -
    // classic render passes without it, rpcompat.c; synchronization2, demote and terminate optional too: device.c
    // OPT_SYNC2 / OPT_DEMOTE / OPT_TERM)
    if (!v13->maintenance4) return "maintenance4";
    return 0;
}

static inline bool vk_compat_is_digit(char c) { return c >= '0' && c <= '9'; }
static inline bool vk_compat_is_alnum(char c) {
    return vk_compat_is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// Parse ARM proprietary Mali major revision token ("v1.r49p1..." -> 49, "r38p1..." -> 38); -1 if absent.
static inline int vk_arm_driver_major(const char *info) {
    if (!info) return -1;
    for (const char *p = info; *p; p++) {
        if (*p != 'r') continue;
        if (p > info && vk_compat_is_alnum(p[-1])) continue;
        if (!vk_compat_is_digit(p[1])) continue;
        unsigned long ver = 0;
        const char *q = p + 1;
        while (vk_compat_is_digit(*q)) {
            if (ver < 100000ul) ver = ver * 10ul + (unsigned long)(*q - '0');
            q++;
        }
        if (*q == 'p' && vk_compat_is_digit(q[1])) return (int)ver;
    }
    return -1;
}

static inline const char *vk_compat_skip_ws(const char *s) {
    while (s && (*s == ' ' || (*s >= '\t' && *s <= '\r'))) s++;
    return s;
}

// Parse an optional integer env switch ("0" -> false, nonzero digits -> true). Rejects empty or trailing garbage.
static inline bool vk_compat_parse_env_bool(const char *s, bool *out) {
    if (!s || !out) return false;
    s = vk_compat_skip_ws(s);
    if (!*s) return false;
    if (*s == '+' || *s == '-') s++;
    if (!vk_compat_is_digit(*s)) return false;
    bool nonzero = false;
    while (vk_compat_is_digit(*s)) {
        if (*s != '0') nonzero = true;
        s++;
    }
    s = vk_compat_skip_ws(s);
    if (*s) return false;
    *out = nonzero;
    return true;
}

static inline bool vk_dyn_render_auto_default(uint32_t driver_id, const char *driver_info, bool have_driver_props) {
    return !(have_driver_props && driver_id == VK_DRIVER_ID_ARM_PROPRIETARY && vk_arm_driver_major(driver_info) >= 49);
}

// Default dynamic rendering off on ARM Mali proprietary r49+ (vkCmdBeginRendering triggers
// per-pass Scudo mmap/munmap churn in libGLES_mali.so; classic VkRenderPass avoids it).
// Precedence: valid LARECOMP_NO_DYNAMIC_RENDERING env > settings (0=off, 1=on, -1=auto) > driver auto default.
static inline bool vk_dyn_render_want(bool supported, uint32_t driver_id, const char *driver_info,
                                      bool have_driver_props, const char *no_dr_env, int setting,
                                      const char **reason_out) {
    if (!supported) {
        if (reason_out) *reason_out = "the driver lacks it";
        return false;
    }
    bool off = false;
    if (vk_compat_parse_env_bool(no_dr_env, &off)) {
        if (reason_out) *reason_out = off ? "LARECOMP_NO_DYNAMIC_RENDERING=1" : "LARECOMP_NO_DYNAMIC_RENDERING=0";
        return !off;
    }
    if (setting >= 0) {
        if (reason_out) *reason_out = "settings";
        return setting != 0;
    }
    if (!vk_dyn_render_auto_default(driver_id, driver_info, have_driver_props)) {
        if (reason_out) *reason_out = "Mali r49+ default";
        return false;
    }
    if (reason_out) *reason_out = "default";
    return true;
}

// VK_EXT_image_compression_control for the targets a draw samples while drawing into them (textures.c vk_tex_drop_dcc),
// on RADV: each made again once without DCC, in place of the feedback loop layout (vk_feedback_loop_want), which
// decompressed them at every pass - ~7 ms of GPU a frame at 3900x1800 on the Xclipse 960. A valid
// LARECOMP_VK_INPLACE_NODCC (1 / 0) overrides the driver.
static inline bool vk_inplace_nodcc_want(uint32_t driver_id, bool feature, const char *env, const char **reason_out) {
    const char *why;
    bool on = false, forced = false;
    if (!feature) why = "the driver lacks it";
    else if (vk_compat_parse_env_bool(env, &forced)) on = forced, why = forced ? "LARECOMP_VK_INPLACE_NODCC=1" : "LARECOMP_VK_INPLACE_NODCC=0";
    else on = driver_id == VK_DRIVER_ID_MESA_RADV, why = on ? "RADV" : "not RADV";
    if (reason_out) *reason_out = why;
    return on;
}

// VK_EXT_attachment_feedback_loop_layout for the draws that sample a target they write (exec.c fbl_setup), on RADV: its
// GENERAL layout keeps a target's DCC compressed, and sampled while drawn into there its blocks came out as garbage (dark
// stains on BOTW's ground at night, Xclipse 960). It needs the driver's feature, dynamic rendering and synchronization2
// (exec.c's attachments and barriers), and the targets not made without DCC instead (nodcc: vk_inplace_nodcc_want). A
// valid LARECOMP_VK_FEEDBACK_LOOP (1 / 0) overrides the driver and nodcc.
static inline bool vk_feedback_loop_want(uint32_t driver_id, bool feature, bool dyn_render, bool sync2, bool nodcc,
                                         const char *env, const char **reason_out) {
    const char *why;
    bool on = false, forced = false;
    if (!feature) why = "the driver lacks it";
    else if (!dyn_render) why = "no dynamic rendering";
    else if (!sync2) why = "no synchronization2";
    else if (vk_compat_parse_env_bool(env, &forced)) on = forced, why = forced ? "LARECOMP_VK_FEEDBACK_LOOP=1" : "LARECOMP_VK_FEEDBACK_LOOP=0";
    else if (nodcc) why = "the targets without DCC instead";
    else on = driver_id == VK_DRIVER_ID_MESA_RADV, why = on ? "RADV" : "not RADV";
    if (reason_out) *reason_out = why;
    return on;
}
