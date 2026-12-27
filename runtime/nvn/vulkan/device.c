// Vulkan device, window, swapchain and presentation (counterpart of the window/present half of metal.m).
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <pthread.h>
#include <sys/resource.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <sys/system_properties.h>
#endif

#include "../../benchmark_perf.h"
#include "../../paths.h"
#include "../../settings.h"
#include "../../ui/menu.h"
#include "vk.h"
#include "hdr_tonemap.h"
#include "s2nsr.h"
#include "s2nfg.h"
#include "dyn_vi.h"
#include "warm_cache_fastpath.h"
#include "timing_trace.h"
#include "device_compat.h"
#include "../output_scale.h"
#include "../renderer.h"

static size_t g_pcache_loaded_bytes;  // (the pipeline cache file read at start: the autosave's first size to grow from)

VkG g_vk;
#ifdef __ANDROID__
// (2026-12-11, from LASRecompAndroid 94a33fe8 / Swap2-Native) The pipeline cache, one file per driver:
// cache/vk_pipelines-<driverVersion>-<cache UUID>.bin. One file for all threw the whole cache away each time the player
// switched between a driver of their own (Settings > Video > Driver) and the system's: the other driver's file was
// read, refused, then overwritten. "-fp0": compiled with the host's FPCR (vk_fp_host below); the old single file may hold
// pipelines compiled with the game's flush-to-zero, so it is not read, only removed after this driver's first save.
static char pcache_path[96];
static const char *pcache_file(void) {
    if (!pcache_path[0]) {
        const uint8_t *u = g_vk.props.pipelineCacheUUID;
        snprintf(pcache_path, sizeof pcache_path, "cache/vk_pipelines-%08x-%02x%02x%02x%02x%02x%02x%02x%02x-fp0.bin",
                 g_vk.props.driverVersion, u[0], u[1], u[2], u[3], u[12], u[13], u[14], u[15]);
    }
    return pcache_path;
}
const char *vk_pipeline_cache_file(void) { return pcache_file(); }
#define PCACHE_FILE pcache_file()
#else
#define PCACHE_FILE "cache/vk_pipelines.bin"
#endif
static SDL_Window *window;
static atomic_bool ui_ready;
static VkDebugUtilsMessengerEXT messenger;
static PFN_vkSetHdrMetadataEXT pfn_set_hdr_metadata;
#ifdef __ANDROID__
static void vk_dyn_render_note_start(bool supported, bool auto_on, bool active);
#endif

// Diagnostic byte search helper used on request (e.g. LARECOMP_FIND_HEX).
static const void *rt_memmem(const void *data, size_t size, const void *pattern, size_t length) {
    const uint8_t *bytes = (const uint8_t *)data;
    if (!length) return data;
    if (length > size) return NULL;
    for (size_t i = 0; i <= size - length; i++)
        if (bytes[i] == *(const uint8_t *)pattern && !memcmp(bytes + i, pattern, length))
            return bytes + i;
    return NULL;
}

// ================================================================== instance / device
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    static int n;
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && n++ < 500) LOG("[vk] %s\n", d->pMessage);
    return VK_FALSE;
}

// LARECOMP_VK_VALIDATION=1: Khronos validation layer (MSYS2 package vulkan-validation-layers)
static void create_instance(void) {
#ifdef __ANDROID__
    vk_android_load();
#endif
    Uint32 n_sdl = 0;
    const char *const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_sdl);
    const char *ext[16];
    uint32_t n_ext = 0;
    for (Uint32 i = 0; i < n_sdl && n_ext < 14; i++) ext[n_ext++] = sdl_ext[i];
    bool validate = getenv("LARECOMP_VK_VALIDATION") != NULL;
    if (validate) ext[n_ext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "LARecomp",
                             .pEngineName = "LARecomp", .apiVersion = VK_API_VERSION_1_3};
    uint32_t iec = 0;
    if (vkEnumerateInstanceExtensionProperties(NULL, &iec, NULL) == VK_SUCCESS && iec) {
        VkExtensionProperties *iep = calloc(iec, sizeof *iep);
        if (iep && vkEnumerateInstanceExtensionProperties(NULL, &iec, iep) == VK_SUCCESS) {
            for (uint32_t j = 0; j < iec; j++) {
                if (!strcmp(iep[j].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
                    bool dup = false;
                    for (uint32_t k = 0; k < n_ext; k++) if (!strcmp(ext[k], VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) dup = true;
                    if (!dup && n_ext < (uint32_t)(sizeof ext / sizeof ext[0])) {
                        ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
                        dup = true;
                    }
                    g_vk.ext_swapchain_colorspace = dup;
                    break;
                }
            }
        }
        free(iep);
    }
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                               .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext,
                               .enabledLayerCount = validate ? 1 : 0, .ppEnabledLayerNames = layers};
    VkResult r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    if (r != VK_SUCCESS && validate) {
        LOG("[vk] validation layer unavailable (%d); continuing without\n", r);
        ci.enabledLayerCount = 0;
        ci.enabledExtensionCount--;
        validate = false;
        r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    }
    if (r != VK_SUCCESS) FATAL("vkCreateInstance: %d (is a Vulkan 1.3 driver installed?)\n", r);
#ifdef __ANDROID__
    volkLoadInstance(g_vk.inst);
#endif
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT f =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = debug_cb};
        if (f) f(g_vk.inst, &mi, NULL, &messenger);
    }
}

static bool has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return true;
    return false;
}

// Discrete GPU first (LARECOMP_GPU=<index> picks one), needs Vulkan 1.3 and a queue that can present.
#ifdef __ANDROID__
// Drivers below Vulkan 1.3 (many phones' own, e.g. Mali up to Android 13-15): what of 1.2 / 1.3 the backend uses, as
// extensions. The backend then runs exactly its 1.3 code: the extensions' functions take the core names' place
// (compat_aliases, volk's pointers) and their structures are the same. `below`: the version from which it is core.
// After LASRecomp-Android-Plus by Nycolazs (MIT, runtime/nvn/vulkan/device.c COMPAT_EXT / compat_ok / compat_aliases).
// optional: without it the backend still runs - all of a group or none of it (Mali's older drivers: LAS Recomp's
// issue #2), each with its own way:
//   OPT_DR      dynamic rendering - classic render passes (rpcompat.c)
//   OPT_SYNC2   synchronization2 - Vulkan 1.0's barriers and submissions (sync1_*, below)
//   OPT_EDS     extended dynamic state - cull, winding, topology, depth / stencil tests baked into each pipeline (exec.c
//               PipeKey.fx; extended dynamic state 2 left out with it)
//   OPT_EDS2    extended dynamic state 2 - depth bias and primitive restart as pipeline state (exec.c; Qualcomm's driver
//               on Adreno 7xx)
//   OPT_DEMOTE / OPT_TERM - only SPIR-V 1.6 (Vulkan 1.3) uses them; older SPIR-V's discard is OpKill (shaders.c)
//   OPT_SBL     scalar block layout - no shader of ours needs it: guest blocks are std140 / std430 arrays of uvec4 and
//               uint (maxwell/translate.c), the backend's own vec4s (shaders.c); frame generation is left off without it
enum { OPT_NONE, OPT_DR, OPT_SYNC2, OPT_EDS, OPT_EDS2, OPT_DEMOTE, OPT_TERM, OPT_SBL, OPT_N };
static const char *const OPT_WITHOUT[OPT_N] = {"", "render passes", "Vulkan 1.0 barriers", "states baked into pipelines",
                                               "depth bias and primitive restart in pipelines", "not needed below 1.3",
                                               "not needed below 1.3", "not needed (no frame generation)"};
static const struct { const char *name; uint32_t below; uint8_t optional; } COMPAT_EXT[] = {
    {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_DR},
    {VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_API_VERSION_1_2, OPT_DR},  // (dynamic rendering needs these two)
    {VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_API_VERSION_1_2, OPT_DR},
    {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_SYNC2},
    {VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_EDS},
    {VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_EDS2},  // (Qualcomm's on Adreno 7xx: not there)
    {VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_DEMOTE},
    {VK_KHR_SHADER_TERMINATE_INVOCATION_EXTENSION_NAME, VK_API_VERSION_1_3, OPT_TERM},
    {VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_API_VERSION_1_2},
    {VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, VK_API_VERSION_1_2},
    {VK_KHR_8BIT_STORAGE_EXTENSION_NAME, VK_API_VERSION_1_2},
    {VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME, VK_API_VERSION_1_2, OPT_SBL},
    {VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME, VK_API_VERSION_1_2},
};
#define N_COMPAT_EXT (sizeof COMPAT_EXT / sizeof *COMPAT_EXT)
// (the fatal messages below: this check stops the app before the start screen, where Settings > Files > Choose driver
// is - the app icon's long-press shortcut reaches it, DriverPickActivity.java)
#define DRIVER_HINT "Another driver may have it - on Adreno GPUs, a Turnip driver: long-press the app icon, then Choose " \
                    "driver. "
// (ahead of them: a chosen driver that couldn't be used, so the system's ran - android_driver.c)
static const char *rejected_note(void) {
    static char s[256];
    const char *r = vk_driver_rejected();
    if (!*r) return "";
    snprintf(s, sizeof s, "The chosen driver (%s) couldn't be used on this GPU, so the phone's own driver ran. "
             "Choose a build made for this GPU.\n\n", r);
    return s;
}
static char g_compat_missing[640];  // (what a rejected GPU lacked: the fatal message names it all)

// Whether a device below 1.3 has every extension it needs (missing ones logged)
static bool compat_ok(VkPhysicalDevice pd, uint32_t api) {
    if (api < VK_API_VERSION_1_1) {
        snprintf(g_compat_missing, sizeof g_compat_missing, "Vulkan 1.1");
        return false;
    }
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, ep);
    bool ok = true;
    g_compat_missing[0] = 0;  // (every one missing, so a report names them all at once)
    for (size_t i = 0; i < N_COMPAT_EXT; i++)
        if (api < COMPAT_EXT[i].below && !has_ext(ep, ne, COMPAT_EXT[i].name)) {
            if (COMPAT_EXT[i].optional) {  // (its group's other way)
                LOG("[vk-cap]   no %s: %s\n", COMPAT_EXT[i].name, OPT_WITHOUT[COMPAT_EXT[i].optional]);
                continue;
            }
            LOG("[vk-cap]   missing %s\n", COMPAT_EXT[i].name);
            size_t l = strlen(g_compat_missing);
            snprintf(g_compat_missing + l, sizeof g_compat_missing - l, "%s%s", l ? ", " : "", COMPAT_EXT[i].name);
            ok = false;
        }
    free(ep);
    return ok;
}

// Whether a device below 1.3 has every extension of an optional group
static bool compat_group(VkExtensionProperties *ep, uint32_t ne, uint32_t api, int group) {
    for (size_t i = 0; i < N_COMPAT_EXT; i++)
        if (COMPAT_EXT[i].optional == group && api < COMPAT_EXT[i].below && !has_ext(ep, ne, COMPAT_EXT[i].name)) return false;
    return true;
}

static bool env_on(const char *name) { const char *v = getenv(name); return v && atoi(v); }
bool vk_driver_is_turnip(void);  // (defined below: the gpu-heap automatic looks at the driver before that)

// ---- synchronization2 without it (Mali's older drivers): Vulkan 1.0's barriers, submissions and timestamps. The
// stage / access bits below 32 are 1.0's own; the split-up ones above map to the 1.0 bit they came from. (From LAS
// Recomp for Android, device.c sync1_*.)
static VkPipelineStageFlags sync1_stages(VkPipelineStageFlags2 s, bool src) {
    VkPipelineStageFlags r = (VkPipelineStageFlags)(s & 0xFFFFFFFFull);
    if (s & (VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
             VK_PIPELINE_STAGE_2_CLEAR_BIT)) r |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (s & (VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT)) r |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    if (s & VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT) r |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    return r ? r : src ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;  // (NONE)
}
static VkAccessFlags sync1_access(VkAccessFlags2 a) {
    VkAccessFlags r = (VkAccessFlags)(a & 0xFFFFFFFFull);
    if (a & (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT)) r |= VK_ACCESS_SHADER_READ_BIT;
    if (a & VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) r |= VK_ACCESS_SHADER_WRITE_BIT;
    return r;
}
// (1.0 has one stage pair per call: one call per barrier)
static VKAPI_ATTR void VKAPI_CALL sync1_barrier(VkCommandBuffer cb, const VkDependencyInfo *d) {
    for (uint32_t i = 0; i < d->memoryBarrierCount; i++) {
        const VkMemoryBarrier2 *m = &d->pMemoryBarriers[i];
        VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sync1_access(m->srcAccessMask),
                             .dstAccessMask = sync1_access(m->dstAccessMask)};
        vkCmdPipelineBarrier(cb, sync1_stages(m->srcStageMask, true), sync1_stages(m->dstStageMask, false), d->dependencyFlags,
                             1, &b, 0, NULL, 0, NULL);
    }
    for (uint32_t i = 0; i < d->bufferMemoryBarrierCount; i++) {
        const VkBufferMemoryBarrier2 *m = &d->pBufferMemoryBarriers[i];
        VkBufferMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = sync1_access(m->srcAccessMask),
                                   .dstAccessMask = sync1_access(m->dstAccessMask), .srcQueueFamilyIndex = m->srcQueueFamilyIndex,
                                   .dstQueueFamilyIndex = m->dstQueueFamilyIndex, .buffer = m->buffer, .offset = m->offset,
                                   .size = m->size};
        vkCmdPipelineBarrier(cb, sync1_stages(m->srcStageMask, true), sync1_stages(m->dstStageMask, false), d->dependencyFlags,
                             0, NULL, 1, &b, 0, NULL);
    }
    for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) {
        const VkImageMemoryBarrier2 *m = &d->pImageMemoryBarriers[i];
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sync1_access(m->srcAccessMask),
                                  .dstAccessMask = sync1_access(m->dstAccessMask), .oldLayout = m->oldLayout,
                                  .newLayout = m->newLayout, .srcQueueFamilyIndex = m->srcQueueFamilyIndex,
                                  .dstQueueFamilyIndex = m->dstQueueFamilyIndex, .image = m->image,
                                  .subresourceRange = m->subresourceRange};
        vkCmdPipelineBarrier(cb, sync1_stages(m->srcStageMask, true), sync1_stages(m->dstStageMask, false), d->dependencyFlags,
                             0, NULL, 0, NULL, 1, &b);
    }
}
static VKAPI_ATTR void VKAPI_CALL sync1_timestamp(VkCommandBuffer cb, VkPipelineStageFlags2 s, VkQueryPool pool, uint32_t q) {
    VkPipelineStageFlags f = !s ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                           : (s & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : sync1_stages(s, false);
    vkCmdWriteTimestamp(cb, (VkPipelineStageFlagBits)(f & -f), pool, q);  // (one stage: the earliest bit)
}
// (timeline values through VkTimelineSemaphoreSubmitInfo; a binary semaphore's value is ignored)
#define SYNC1_MAX 8
static VKAPI_ATTR VkResult VKAPI_CALL sync1_submit(VkQueue queue, uint32_t n, const VkSubmitInfo2 *si, VkFence fence) {
    if (n > SYNC1_MAX) n = SYNC1_MAX;  // (the backend submits one at a time)
    VkSubmitInfo s[SYNC1_MAX];
    VkTimelineSemaphoreSubmitInfo tl[SYNC1_MAX];
    VkSemaphore wsem[SYNC1_MAX][SYNC1_MAX], ssem[SYNC1_MAX][SYNC1_MAX];
    uint64_t wval[SYNC1_MAX][SYNC1_MAX], sval[SYNC1_MAX][SYNC1_MAX];
    VkPipelineStageFlags wst[SYNC1_MAX][SYNC1_MAX];
    VkCommandBuffer cbs[SYNC1_MAX][SYNC1_MAX];
    for (uint32_t i = 0; i < n; i++) {
        const VkSubmitInfo2 *a = &si[i];
        uint32_t nw = a->waitSemaphoreInfoCount < SYNC1_MAX ? a->waitSemaphoreInfoCount : SYNC1_MAX;
        uint32_t nc = a->commandBufferInfoCount < SYNC1_MAX ? a->commandBufferInfoCount : SYNC1_MAX;
        uint32_t ns = a->signalSemaphoreInfoCount < SYNC1_MAX ? a->signalSemaphoreInfoCount : SYNC1_MAX;
        for (uint32_t j = 0; j < nw; j++) {
            wsem[i][j] = a->pWaitSemaphoreInfos[j].semaphore;
            wval[i][j] = a->pWaitSemaphoreInfos[j].value;
            wst[i][j] = sync1_stages(a->pWaitSemaphoreInfos[j].stageMask, false);
        }
        for (uint32_t j = 0; j < nc; j++) cbs[i][j] = a->pCommandBufferInfos[j].commandBuffer;
        for (uint32_t j = 0; j < ns; j++) {
            ssem[i][j] = a->pSignalSemaphoreInfos[j].semaphore;
            sval[i][j] = a->pSignalSemaphoreInfos[j].value;
        }
        tl[i] = (VkTimelineSemaphoreSubmitInfo){.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                                .waitSemaphoreValueCount = nw, .pWaitSemaphoreValues = wval[i],
                                                .signalSemaphoreValueCount = ns, .pSignalSemaphoreValues = sval[i]};
        s[i] = (VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tl[i], .waitSemaphoreCount = nw,
                              .pWaitSemaphores = wsem[i], .pWaitDstStageMask = wst[i], .commandBufferCount = nc,
                              .pCommandBuffers = cbs[i], .signalSemaphoreCount = ns, .pSignalSemaphores = ssem[i]};
    }
    return vkQueueSubmit(queue, n, s, fence);
}

// ---- extended dynamic state without it: these states are baked into each pipeline (exec.c PipeKey.fx), so the
// backend's calls setting them do nothing
static VKAPI_ATTR void VKAPI_CALL eds_cull(VkCommandBuffer cb, VkCullModeFlags v) { (void)cb, (void)v; }
static VKAPI_ATTR void VKAPI_CALL eds_front(VkCommandBuffer cb, VkFrontFace v) { (void)cb, (void)v; }
static VKAPI_ATTR void VKAPI_CALL eds_topology(VkCommandBuffer cb, VkPrimitiveTopology v) { (void)cb, (void)v; }
static VKAPI_ATTR void VKAPI_CALL eds_bool(VkCommandBuffer cb, VkBool32 v) { (void)cb, (void)v; }
static VKAPI_ATTR void VKAPI_CALL eds_compare(VkCommandBuffer cb, VkCompareOp v) { (void)cb, (void)v; }
static VKAPI_ATTR void VKAPI_CALL eds_stencil_op(VkCommandBuffer cb, VkStencilFaceFlags f, VkStencilOp a, VkStencilOp b,
                                                 VkStencilOp c, VkCompareOp d) {
    (void)cb, (void)f, (void)a, (void)b, (void)c, (void)d;
}

#ifdef __ANDROID__
// ================================================================== the host's FPCR on Vulkan's side
// (2026-12-11, from LASRecompAndroid 2d4996cf / Swap2-Native) The game's code sets FPCR itself (MSR FPCR is lifted to
// rt_set_fpcr: its SDK's threads run with flush-to-zero), it stays set through the NVN calls the game makes on its
// threads, and Linux copies it to a thread created there. So the driver's shader compiler (in this process) ran with the
// game's flush-to-zero: on Qualcomm's driver (891.11) pipelines compiled so give other results than the same SPIR-V
// compiled with FPCR 0 (a lit scene ~2^12 too bright at a bloom pass, Swap2-Native). Here every pipeline and shader
// module creation (wrapped in volk's table), vkCreateDevice, shaderc and the host threads that compile or translate run
// with FPCR 0 and put the caller's back. LARECOMP_VK_GUEST_FPCR=1 (diagnostic): the inherited FPCR kept.
static inline uint64_t fp_get(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline void fp_set(uint64_t v) { __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static bool fp_guest_kept(void) {
    static int kept = -1;
    if (kept < 0) { const char *e = getenv("LARECOMP_VK_GUEST_FPCR"); kept = e && atoi(e) != 0; }
    return kept;
}
uint64_t vk_fp_host(const char *where) {
    uint64_t v = fp_get();
    if (!v) return 0;
    static atomic_int logged;
    if (!atomic_exchange(&logged, 1))
        LOG("[vk] %s: started with the game's FPCR 0x%llx, %s\n", where, (unsigned long long)v,
            fp_guest_kept() ? "kept (LARECOMP_VK_GUEST_FPCR)" : "the host's (0) set");
    if (fp_guest_kept()) return 0;
    fp_set(0);
    return v;
}
void vk_fp_put(uint64_t v) { if (v) fp_set(v); }
void vk_fp_thread(const char *name) { (void)vk_fp_host(name); }

static PFN_vkCreateGraphicsPipelines real_create_graphics;
static PFN_vkCreateComputePipelines real_create_compute;
static PFN_vkCreateShaderModule real_create_module;
static VKAPI_ATTR VkResult VKAPI_CALL fp_create_graphics(VkDevice d, VkPipelineCache c, uint32_t n,
                                                          const VkGraphicsPipelineCreateInfo *ci,
                                                          const VkAllocationCallbacks *a, VkPipeline *p) {
    uint64_t f = vk_fp_host("a pipeline");
    VkResult r = real_create_graphics(d, c, n, ci, a, p);
    vk_fp_put(f);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL fp_create_compute(VkDevice d, VkPipelineCache c, uint32_t n,
                                                         const VkComputePipelineCreateInfo *ci,
                                                         const VkAllocationCallbacks *a, VkPipeline *p) {
    uint64_t f = vk_fp_host("a pipeline");
    VkResult r = real_create_compute(d, c, n, ci, a, p);
    vk_fp_put(f);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL fp_create_module(VkDevice d, const VkShaderModuleCreateInfo *ci,
                                                        const VkAllocationCallbacks *a, VkShaderModule *m) {
    uint64_t f = vk_fp_host("a shader module");
    VkResult r = real_create_module(d, ci, a, m);
    vk_fp_put(f);
    return r;
}
static void fp_wrap_compiles(void) {  // (after volkLoadDevice: every caller goes through volk's pointers)
    real_create_graphics = vkCreateGraphicsPipelines, vkCreateGraphicsPipelines = fp_create_graphics;
    real_create_compute = vkCreateComputePipelines, vkCreateComputePipelines = fp_create_compute;
    real_create_module = vkCreateShaderModule, vkCreateShaderModule = fp_create_module;
}
#endif

static void compat_aliases(void) {  // (after volkLoadDevice)
    if (g_vk.api < VK_API_VERSION_1_3) {
        vkCmdBeginRendering = vkCmdBeginRenderingKHR;
        vkCmdEndRendering = vkCmdEndRenderingKHR;
        vkCmdPipelineBarrier2 = vkCmdPipelineBarrier2KHR;
        vkQueueSubmit2 = vkQueueSubmit2KHR;
        vkCmdWriteTimestamp2 = vkCmdWriteTimestamp2KHR;
        vkCmdSetCullMode = vkCmdSetCullModeEXT;
        vkCmdSetFrontFace = vkCmdSetFrontFaceEXT;
        vkCmdSetPrimitiveTopology = vkCmdSetPrimitiveTopologyEXT;
        vkCmdSetDepthTestEnable = vkCmdSetDepthTestEnableEXT;
        vkCmdSetDepthWriteEnable = vkCmdSetDepthWriteEnableEXT;
        vkCmdSetDepthCompareOp = vkCmdSetDepthCompareOpEXT;
        vkCmdSetStencilTestEnable = vkCmdSetStencilTestEnableEXT;
        vkCmdSetStencilOp = vkCmdSetStencilOpEXT;
        vkCmdSetPrimitiveRestartEnable = vkCmdSetPrimitiveRestartEnableEXT;
        vkCmdSetDepthBiasEnable = vkCmdSetDepthBiasEnableEXT;
    }
    if (g_vk.api < VK_API_VERSION_1_2) {
        vkWaitSemaphores = vkWaitSemaphoresKHR;
        vkGetSemaphoreCounterValue = vkGetSemaphoreCounterValueKHR;
        vkSignalSemaphore = vkSignalSemaphoreKHR;
    }
    if (!g_vk.sync2) {  // (the backend's synchronization2 calls, translated: sync1_*)
        vkCmdPipelineBarrier2 = sync1_barrier;
        vkQueueSubmit2 = sync1_submit;
        vkCmdWriteTimestamp2 = sync1_timestamp;
    }
    if (!g_vk.eds) {  // (the states are in the pipelines: exec.c PipeKey.fx)
        vkCmdSetCullMode = eds_cull;
        vkCmdSetFrontFace = eds_front;
        vkCmdSetPrimitiveTopology = eds_topology;
        vkCmdSetDepthTestEnable = vkCmdSetDepthWriteEnable = vkCmdSetStencilTestEnable = eds_bool;
        vkCmdSetDepthCompareOp = eds_compare;
        vkCmdSetStencilOp = eds_stencil_op;
    }
    if (!g_vk.eds2)  // (exec.c doesn't call them then: depth bias always on, primitive restart in PipeKey)
        vkCmdSetPrimitiveRestartEnable = vkCmdSetDepthBiasEnable = eds_bool;
}

// (Android: a GPU whose queues can't present is skipped rather than fatal, and the fatal message says what to report;
// below 1.3, a GPU with the extensions above)
static void pick_device(void) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_vk.inst, &n, NULL);
    if (!n) FATAL("no Vulkan device\n");
    VkPhysicalDevice *pd = calloc(n, sizeof *pd);
    vkEnumeratePhysicalDevices(g_vk.inst, &n, pd);
    int want = getenv("LARECOMP_GPU") ? atoi(getenv("LARECOMP_GPU")) : -1, best = -1, best_score = -1;
    uint32_t best_queue = UINT32_MAX;
    bool have_api = false;
    // LARECOMP_VK_API=1.1 / 1.2 (test): use a newer device as that version - the extensions' path on a phone at hand
    // (drivers keep listing the extensions their version promoted)
    const char *force = getenv("LARECOMP_VK_API");
    uint32_t cap = force && !strcmp(force, "1.1") ? VK_API_VERSION_1_1 : force && !strcmp(force, "1.2") ? VK_API_VERSION_1_2 : 0;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        LOG("[vk] gpu %u: %s (api %u.%u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        if (cap && p.apiVersion > cap) p.apiVersion = cap;
        if (p.apiVersion < VK_API_VERSION_1_3 && !compat_ok(pd[i], p.apiVersion)) {
            LOG("[vk-cap] skipping %s: Vulkan %u.%u without what the renderer needs of 1.3\n", p.deviceName,
                VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion));
            continue;
        }
        have_api = true;
        uint32_t nq = 0, present_queue = UINT32_MAX;
        vkGetPhysicalDeviceQueueFamilyProperties(pd[i], &nq, NULL);
        VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
        if (nq && !qp) FATAL("could not allocate Vulkan queue information\n");
        vkGetPhysicalDeviceQueueFamilyProperties(pd[i], &nq, qp);
        for (uint32_t q = 0; q < nq; q++) {
            VkBool32 present = VK_FALSE;
            VkResult result = vkGetPhysicalDeviceSurfaceSupportKHR(pd[i], q, g_vk.surface, &present);
            if (result != VK_SUCCESS) LOG("[vk-cap] gpu %u queue %u surface query failed: %d\n", i, q, result);
            if (vk_backend_queue_supported(&qp[q], result, present)) { present_queue = q; break; }
        }
        free(qp);
        if (present_queue == UINT32_MAX) {
            LOG("[vk-cap] skipping %s: no graphics+compute queue can present to this surface\n", p.deviceName);
            continue;
        }
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if ((int)i == want) score = 100;
        if (score > best_score) { best_score = score; best = (int)i; best_queue = present_queue; }
    }
    if (env_on("LARECOMP_TEST_DRIVER_ERROR")) {  // (test: the driver error and its dialog, platform/android.c)
        best = -1, have_api = false;
        snprintf(g_compat_missing, sizeof g_compat_missing, "LARECOMP_TEST_DRIVER_ERROR");
    }
    if (best < 0 && have_api)
        FATAL("%sNo Vulkan GPU has a graphics+compute queue that can present to the screen. Check the selected driver "
              "(long-press the app icon: Choose driver, or System driver).\n", rejected_note());
    if (best < 0)
        FATAL("%sThis phone's Vulkan driver is too old for the game: it needs Vulkan 1.3, or 1.1 / 1.2 with extensions "
              "(missing: %s). " DRIVER_HINT "Otherwise, report your phone model and Android version.\n",
              rejected_note(), g_compat_missing[0] ? g_compat_missing : "Vulkan 1.1");
    g_vk.phys = pd[best];
    free(pd);
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    g_vk.qfam = best_queue;
    uint32_t api = cap && g_vk.props.apiVersion > cap ? cap : g_vk.props.apiVersion;
    g_vk.api = api < VK_API_VERSION_1_3 ? VK_MAKE_API_VERSION(0, 1, VK_API_VERSION_MINOR(api), 0) : VK_API_VERSION_1_3;
    LOG("[vk] using %s (Vulkan %u.%u%s)\n", g_vk.props.deviceName, VK_API_VERSION_MAJOR(g_vk.api),
        VK_API_VERSION_MINOR(g_vk.api), g_vk.api < VK_API_VERSION_1_3 ? " with extensions for 1.3" : "");
}
#else
static void pick_device(void) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_vk.inst, &n, NULL);
    if (!n) FATAL("no Vulkan device\n");
    VkPhysicalDevice *pd = calloc(n, sizeof *pd);
    vkEnumeratePhysicalDevices(g_vk.inst, &n, pd);
    int want = getenv("LARECOMP_GPU") ? atoi(getenv("LARECOMP_GPU")) : -1, best = -1, best_score = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        LOG("[vk] gpu %u: %s (api %u.%u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        if (p.apiVersion < VK_API_VERSION_1_3) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if ((int)i == want) score = 100;
        if (score > best_score) { best_score = score; best = (int)i; }
    }
    if (best < 0) FATAL("no Vulkan 1.3 device\n");
    g_vk.phys = pd[best];
    free(pd);
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, qp);
    g_vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &present);
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) { g_vk.qfam = i; break; }
    }
    free(qp);
    if (g_vk.qfam == UINT32_MAX) FATAL("no graphics+present queue\n");
    LOG("[vk] using %s\n", g_vk.props.deviceName);
}
#endif

static bool g_fault_ext;
// After VK_ERROR_DEVICE_LOST: what the driver says faulted (VK_EXT_device_fault), into the log.
static void fault_dump(void) {
    PFN_vkGetDeviceFaultInfoEXT get = (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetDeviceFaultInfoEXT");
    if (!get) return;
    VkDeviceFaultCountsEXT c = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    VkResult fr = get(g_vk.dev, &c, NULL);
    if (fr != VK_SUCCESS) { LOG("[vk] device fault: no info (%d)\n", fr); return; }
    VkDeviceFaultAddressInfoEXT addr[16];
    VkDeviceFaultVendorInfoEXT vend[16];
    if (c.addressInfoCount > 16) c.addressInfoCount = 16;
    if (c.vendorInfoCount > 16) c.vendorInfoCount = 16;
    c.vendorBinarySize = 0;
    VkDeviceFaultInfoEXT info = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, .pAddressInfos = addr, .pVendorInfos = vend};
    if (get(g_vk.dev, &c, &info) != VK_SUCCESS && 0) return;
    LOG("[vk] device fault: %s\n", info.description);
    static const char *const kind[] = {"none", "read invalid", "write invalid", "execute invalid", "ip unknown", "ip invalid", "ip valid"};
    for (uint32_t i = 0; i < c.addressInfoCount; i++)
        LOG("[vk]   address %s %#llx (precision %#llx)\n", addr[i].addressType < 7 ? kind[addr[i].addressType] : "?",
            (unsigned long long)addr[i].reportedAddress, (unsigned long long)addr[i].addressPrecision);
    for (uint32_t i = 0; i < c.vendorInfoCount; i++)
        LOG("[vk]   vendor: %s (code %#llx data %#llx)\n", vend[i].description, (unsigned long long)vend[i].vendorFaultCode,
            (unsigned long long)vend[i].vendorFaultData);
}
void vk_device_fault_report(void) {
    static int once;
    if (once++ || !g_fault_ext) return;
    fault_dump();
}
#ifdef __ANDROID__
// The same on demand, for the freeze watchdog (watchdog.c) after a long stall: a driver that has lost the device without
// telling the caller (no VK_ERROR_DEVICE_LOST yet) may still have a fault to report. Its helper thread calls this.
void vk_device_fault_probe(void) {
    if (!g_fault_ext) { LOG("[watchdog] VK_EXT_device_fault is not enabled\n"); return; }
    fault_dump();
}
#endif

#ifdef __ANDROID__
// The display's vsync for the frame pacer (nvn/objects.c). The pacer's 30 fps grid had no tie to the display: its
// phase was wherever the last long frame (a load, a menu) left it, and when that put the queueBuffer within ~1.5 ms
// before the compositor's latch, frames went out alternately one vsync late and one early (50 / 16.7 ms at 60 Hz,
// 41.7 / 25 ms at 120 Hz) for minutes, at a steady 30 fps. VK_GOOGLE_display_timing (Android's own swapchain, any
// GPU) gives the vsync period and when earlier frames reached the screen; the pacer keeps each frame queued half a
// vsync before one (backend_vsync_offset). LARECOMP_PACE_VSYNC=0: off, the extension not even enabled.
static bool display_timing;
static bool g_driver_props;
// Huawei Maleoon (vendor 0x19e5): classic render passes on Automatic. The 920C crashed in its vkCmdBeginRendering
// on entering the world in all five #240 logs (0.5.3 with each 16-bit depth, 0.6.0 with copies instead of in-place
// reads: the same driver frames, "accessing 0x28"), the 920 likewise (#301: its driver said "info.imageViews[0] =
// null" just before). The 910, without dynamic rendering, plays in the world on render passes (#636). The Dynamic
// rendering setting On, or LARECOMP_NO_DYNAMIC_RENDERING=0, brings it back for a test.
static bool dyn_render_maleoon_off(const char *no_dr_env, int setting) {
    bool v;
    return g_vk.props.vendorID == 0x19e5 && setting < 0 && !vk_compat_parse_env_bool(no_dr_env, &v);
}
#endif

static void create_device(void) {
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, ep);
    if (getenv("LARECOMP_VK_LIST_EXT"))  // (=1: the driver's device extensions, for comparing drivers)
        for (uint32_t i = 0; i < ne; i++) LOG("[vk] device extension %s %u\n", ep[i].extensionName, ep[i].specVersion);
#ifdef __ANDROID__
    // An advertised extension does not imply every optional feature bit is supported.
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border_have = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisor_have = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceFaultFeaturesEXT fault_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable_have = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vids_have = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 optional = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
#define QUERY_OPTIONAL(name, feature) do { if (has_ext(ep, ne, name)) { \
        feature.pNext = optional.pNext; optional.pNext = &feature; } } while (0)
    QUERY_OPTIONAL(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, border_have);
    if (has_ext(ep, ne, VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME) || has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME))
        divisor_have.pNext = optional.pNext, optional.pNext = &divisor_have;  // (KHR or EXT: one structure, the same sType)
    QUERY_OPTIONAL(VK_EXT_DEVICE_FAULT_EXTENSION_NAME, fault_have);
    QUERY_OPTIONAL(VK_KHR_MAINTENANCE_5_EXTENSION_NAME, maintenance5_have);
    QUERY_OPTIONAL(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME, executable_have);
    QUERY_OPTIONAL(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME, vids_have);
#undef QUERY_OPTIONAL
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &optional);
#endif
    const char *ext[48];
    uint32_t n_ext = 0;
    ext[n_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
#ifdef __ANDROID__
    // (below 1.3: pick_device checked the required ones are there; an optional group goes in only whole - dynamic
    // rendering's three, for one). Test switches, each that group's other way on any driver (below 1.3 also as if its
    // extensions were missing, as on Mali's): LARECOMP_NO_DYNAMIC_RENDERING=1/0, LARECOMP_NO_SYNC2=1, LARECOMP_NO_EDS=1
    // (extended dynamic state 2 too), LARECOMP_NO_EDS2=1
    // (VkPhysicalDeviceDriverProperties: core from 1.2, before that its own extension, only queried)
    bool driver_props = g_vk.api >= VK_API_VERSION_1_2 || has_ext(ep, ne, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
    g_driver_props = driver_props;
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                              .pNext = driver_props ? &driver : NULL};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &properties);
    if (!driver_props) snprintf(driver.driverName, sizeof driver.driverName, "unknown");
    const char *no_dr_env = getenv("LARECOMP_NO_DYNAMIC_RENDERING");
    bool no_s2 = env_on("LARECOMP_NO_SYNC2"), no_eds = env_on("LARECOMP_NO_EDS");
    bool no_eds2 = no_eds || env_on("LARECOMP_NO_EDS2");
    bool cg[OPT_N];
    for (int g = 0; g < OPT_N; g++) cg[g] = g_vk.api >= VK_API_VERSION_1_3 || compat_group(ep, ne, g_vk.api, g);
    // Keep physical-device support separate from whether OPT_DR extensions are enabled below 1.3.
    bool dr_ext_ok = cg[OPT_DR];
    if (g_vk.api < VK_API_VERSION_1_3) {
        int dr_set = dyn_render_maleoon_off(no_dr_env, g_settings.dyn_render) ? 0 : g_settings.dyn_render;
        cg[OPT_DR] &= vk_dyn_render_want(cg[OPT_DR], (uint32_t)driver.driverID, driver.driverInfo, driver_props,
                                         no_dr_env, dr_set, NULL);
        cg[OPT_SYNC2] &= !no_s2, cg[OPT_EDS] &= !no_eds, cg[OPT_EDS2] &= !no_eds2;
    }
    for (size_t i = 0; i < N_COMPAT_EXT; i++)
        if (g_vk.api < COMPAT_EXT[i].below && cg[COMPAT_EXT[i].optional]) ext[n_ext++] = COMPAT_EXT[i].name;
#endif
    g_vk.custom_border = has_ext(ep, ne, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
#ifdef __ANDROID__
    if (g_vk.custom_border && !vk_backend_border_supported(&border_have)) {
        LOG("[vk-cap] custom border disabled: renderer needs customBorderColors and customBorderColorWithoutFormat\n");
        g_vk.custom_border = false;
    }
#endif
    if (g_vk.custom_border) ext[n_ext++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    {   // Instance divisors above 1 (vk_divisor.h): KHR when listed, else EXT, with feature and reported limits.
        VkDivisorQuery dq = {.has_ext = has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME),
                             .env = getenv("LARECOMP_VK_DIVISOR")};
#ifdef __ANDROID__
        dq.has_khr = has_ext(ep, ne, VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
        dq.feature_known = true;
        dq.feature = divisor_have.vertexAttributeInstanceRateDivisor;
        VkPhysicalDeviceVertexAttributeDivisorPropertiesKHR pk = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_KHR};
        VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT pe = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        if (dq.has_khr) pk.pNext = p2.pNext, p2.pNext = &pk;
        if (dq.has_ext) pe.pNext = p2.pNext, p2.pNext = &pe;
        if (p2.pNext) vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        dq.khr_max = pk.maxVertexAttribDivisor, dq.khr_nonzero_first = pk.supportsNonZeroFirstInstance;
        dq.ext_max = pe.maxVertexAttribDivisor;
#endif
        g_vk.divisor_caps = vk_divisor_decide(&dq);
        g_vk.divisor = g_vk.divisor_caps.path != VK_DIVISOR_NONE;
        LOG("[vk-cap] instance divisor: %s - %s (KHR %s, EXT %s, feature %s, max %u, non-zero firstInstance %s)\n",
            vk_divisor_path_name(g_vk.divisor_caps.path), g_vk.divisor_caps.reason, dq.has_khr ? "listed" : "no",
            dq.has_ext ? "listed" : "no", !dq.feature_known ? "not queried" : dq.feature ? "yes" : "no",
            g_vk.divisor_caps.max_divisor, g_vk.divisor_caps.nonzero_first ? "yes" : "no");
        if (g_vk.divisor_caps.path == VK_DIVISOR_KHR) ext[n_ext++] = VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
        if (g_vk.divisor_caps.path == VK_DIVISOR_EXT) ext[n_ext++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    }
#ifdef __ANDROID__
    // BOTW draws points (one draw a frame) from a vertex shader that writes no PointSize: their size is undefined without
    // maintenance5, and 1 with it. Mali-G925 draws 1 pixel either way (measured). LARECOMP_NO_MAINTENANCE5=1: not asked for.
    bool maintenance5 = maintenance5_have.maintenance5 && (g_vk.api >= VK_API_VERSION_1_3 || cg[OPT_DR]) &&
                        !env_on("LARECOMP_NO_MAINTENANCE5");
    if (maintenance5) ext[n_ext++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
#endif
    g_vk.host_import = has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);  // guest heap as a GPU buffer (exec.c)
#ifdef __ANDROID__
    // Samsung's Xclipse driver accepts the import, then fails the first submission (VK_ERROR_UNKNOWN on a Galaxy S26,
    // reported to LASRecomp-Android-Plus; LAS Recomp for Android 4a8749f turned it off on every GPU). Here only on
    // Xclipse: without it BOTW's heap goes through CPU copies (~4 GB every 2 s), and Mali drivers may take it.
    // LARECOMP_VK_HOST_IMPORT=0 / 1: off / on on any GPU.
    // Mali (ARM, vendor 0x13B5) whose driver offers the import (r54p1 and later): with it and the global-memory arena
    // (exec.c gres_init) the game's text went missing from every menu and the title art had grey blocks (Mali-G2-Ultra
    // r56p0, issue #44; Mali-G1-Ultra r54p1, #121 - both reporters' own tests, all there with both off), and the 3 GB
    // heap imported at once got the app killed for memory and froze Android (Mali-G610 r56p0, #118). Both off on those
    // unless LARECOMP_VK_HOST_IMPORT / LARECOMP_VK_NO_GRES say otherwise; the Mali drivers without the extension (r49p1
    // and older) already go through CPU copies, and keep the arena. Driver compatibility's "Game memory on the GPU" =
    // Off (gpu_heap 0) also leaves the import off on any driver but Turnip (whose Off is the placed heap's alone).
    bool mali = g_vk.props.vendorID == 0x13B5;
    if (g_vk.host_import) {
        const char *e = getenv("LARECOMP_VK_HOST_IMPORT");
        bool xclipse = strstr(g_vk.props.deviceName, "Xclipse") || g_vk.props.vendorID == 0x144D;  // (Samsung)
        bool by_setting = g_settings.gpu_heap == 0 && !vk_driver_is_turnip();
        if (mali && !e) setenv("LARECOMP_VK_NO_GRES", "1", 0);
        if (e ? !atoi(e) : xclipse || mali || by_setting) {
            g_vk.host_import = false;
            LOG("[vk] guest heap import left off (%s)\n", e ? "LARECOMP_VK_HOST_IMPORT=0" :
                xclipse ? "Xclipse: its first submission fails" :
                mali ? "Mali: the game's text went missing, and memory ran out" : "settings: game memory on the GPU off");
        }
    }
#endif
    if (g_vk.host_import) ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    bool fault = has_ext(ep, ne, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);  // device-lost diagnostics (vk_device_fault_report)
#ifdef __ANDROID__
    if (fault && !fault_have.deviceFault) {
        LOG("[vk-cap] device-fault diagnostics disabled: deviceFault unavailable\n");
        fault = false;
    }
#endif
    if (fault) ext[n_ext++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
    g_fault_ext = fault;
#ifdef __ANDROID__
    // LARECOMP_SHADER_STATS=1: each graphics pipeline's compiled shaders described in the log (registers, waves,
    // spills, instructions: exec.c build_pipeline), for finding what makes a translated shader slow on this GPU
    g_vk.exec_stats = getenv("LARECOMP_SHADER_STATS") &&
                      has_ext(ep, ne, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) && executable_have.pipelineExecutableInfo;
    if (g_vk.exec_stats) ext[n_ext++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
    // ... or by exporting device memory as a file (a dma-buf) and mapping that at the heap's address ourselves: the same
    // result on drivers without placed maps or the host import (Mali, Xclipse; exec.c vk_heap_place - after
    // legendszaonandroid's VULKAN_BACKEND.md, MIT). Before the placed ones: those two are dropped by count below.
    g_vk.mem_fd = has_ext(ep, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                  (g_vk.api >= VK_API_VERSION_1_1 || has_ext(ep, ne, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME));
    if (g_vk.mem_fd) ext[n_ext++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    // (a dma-buf, the other file type: where the opaque one takes no memory the CPU can use - Xclipse 530, #234)
    g_vk.mem_dmabuf = g_vk.mem_fd && has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    if (g_vk.mem_dmabuf) ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    // S2NSR / S2NFG: the buffers shared with the NPU (npu_client.c); only where the app started its helper
    if (getenv("LARECOMP_NPU_SOCK") && has_ext(ep, ne, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) &&
        has_ext(ep, ne, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) {
        ext[n_ext++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;  // (required by the next one)
        ext[n_ext++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
    }
    // (which ways this driver could export memory at all: a report from a Mali or an Xclipse says what to try next -
    // the option did nothing on a Mali-G720 r49p1 with no word in the log, #249)
    LOG("[vk-cap] memory export: fd %s, dma-buf %s, Android hardware buffer %s, placed maps %s, host import %s\n",
        g_vk.mem_fd ? "yes" : "no", has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) ? "yes" : "no",
        has_ext(ep, ne, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) ? "yes" : "no",
        has_ext(ep, ne, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME) ? "yes" : "no",
        has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) ? "yes" : "no");
    // the guest heap as GPU memory mapped at its own address (exec.c vk_heap_place; Turnip has it)
    g_vk.map_placed =has_ext(ep, ne, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);
    if (g_vk.map_placed) {
        ext[n_ext++] = VK_KHR_MAP_MEMORY_2_EXTENSION_NAME;
        ext[n_ext++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;
    }
    const char *pv = getenv("LARECOMP_PACE_VSYNC");
    display_timing = has_ext(ep, ne, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME) && (!pv || atoi(pv));
    if (display_timing) ext[n_ext++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
    // (frame generation, lsfg/: its shaders read unbound slots - null descriptors)
    bool robustness2 = has_ext(ep, ne, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) && !env_on("LARECOMP_NO_ROBUSTNESS2");
    bool have_dyn_vi = has_ext(ep, ne, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
#endif
    bool have_hdr_metadata = has_ext(ep, ne, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    free(ep);
    ep = NULL;

    // features the backend relies on (all present on current desktop drivers)
    VkPhysicalDeviceFeatures2 have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
#ifdef __ANDROID__
    VkPhysicalDeviceVulkan13Features h13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features h12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &h13};
    VkPhysicalDeviceVulkan11Features h11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &h12};
    have.pNext = &h11;
    // Below 1.3 the Vulkan13 structure (below 1.2 the 11 / 12 ones too) isn't valid: the extensions' own structures are
    // asked instead and copied into h11 / h12 / h13, so what follows reads them as on 1.3
    VkPhysicalDeviceDynamicRenderingFeaturesKHR q_dr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
    VkPhysicalDeviceSynchronization2FeaturesKHR q_s2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT q_eds = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT q_eds2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeaturesEXT q_dem = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES_EXT};
    VkPhysicalDeviceShaderTerminateInvocationFeaturesKHR q_term = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES_KHR};
    VkPhysicalDeviceTimelineSemaphoreFeatures q_tl = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceShaderFloat16Int8Features q_i8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
                                                      .pNext = &q_tl};
    VkPhysicalDevice8BitStorageFeatures q_b8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, .pNext = &q_i8};
    VkPhysicalDeviceScalarBlockLayoutFeatures q_sbl = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES,
                                                       .pNext = &q_b8};
    VkPhysicalDevice16BitStorageFeatures q_b16 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
                                                  .pNext = &q_sbl};
    if (g_vk.api < VK_API_VERSION_1_3) {
        // (the 1.1 / 1.2 structures at the end of the extensions' chain, q_term -> ... -> q_dr: hung on q_term they
        // cut the rest off - Turnip forced to 1.2 answered terminate only, and setup stopped on extendedDynamicState).
        // Only the groups whose extensions are there.
        h12.pNext = NULL;
        if (!cg[OPT_SBL]) q_b16.pNext = &q_b8;  // (no extension: its structure left out of the query)
        void *q = g_vk.api >= VK_API_VERSION_1_2 ? (void *)&h11 : (void *)&q_b16;
#define QCHAIN(on, s) do { if (on) { (s).pNext = q; q = &(s); } } while (0)
        QCHAIN(dr_ext_ok, q_dr);
        QCHAIN(cg[OPT_SYNC2], q_s2);
        QCHAIN(cg[OPT_EDS], q_eds);
        QCHAIN(cg[OPT_EDS2], q_eds2);
        QCHAIN(cg[OPT_DEMOTE], q_dem);
        QCHAIN(cg[OPT_TERM], q_term);
#undef QCHAIN
        have.pNext = q;
    }
#endif
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &have);
#ifdef __ANDROID__
    if (g_vk.api < VK_API_VERSION_1_3) {
        h13.dynamicRendering = dr_ext_ok && q_dr.dynamicRendering;
        h13.synchronization2 = cg[OPT_SYNC2] && q_s2.synchronization2;
        h13.shaderDemoteToHelperInvocation = cg[OPT_DEMOTE] && q_dem.shaderDemoteToHelperInvocation;
        h13.shaderTerminateInvocation = cg[OPT_TERM] && q_term.shaderTerminateInvocation;
        h13.maintenance4 = VK_TRUE;  // (only for 1.3's SPIR-V 1.6 LocalSizeId: older SPIR-V, shaders.c, doesn't use it)
        if (g_vk.api < VK_API_VERSION_1_2) {
            h11.storageBuffer16BitAccess = q_b16.storageBuffer16BitAccess;
            h12.timelineSemaphore = q_tl.timelineSemaphore;
            h12.shaderInt8 = q_i8.shaderInt8;
            h12.storageBuffer8BitAccess = q_b8.storageBuffer8BitAccess;
            h12.uniformAndStorageBuffer8BitAccess = q_b8.uniformAndStorageBuffer8BitAccess;
            h12.scalarBlockLayout = cg[OPT_SBL] && q_sbl.scalarBlockLayout;
            h12.samplerMirrorClampToEdge = VK_TRUE;  // (its extension has no feature bit: compat_ok found it)
        }
        LOG("[vk] compat features: eds %u eds2 %u dynamic-rendering %u sync2 %u demote %u terminate %u\n",
            q_eds.extendedDynamicState, q_eds2.extendedDynamicState2, q_dr.dynamicRendering, q_s2.synchronization2,
            q_dem.shaderDemoteToHelperInvocation, q_term.shaderTerminateInvocation);
    }
    // Without synchronization2: Vulkan 1.0's barriers and submissions (sync1_*). Without extended dynamic state: cull,
    // winding, topology and the depth / stencil tests baked into each pipeline (exec.c PipeKey.fx), and extended dynamic
    // state 2's two with them; without only that one, depth bias and primitive restart are pipeline state (exec.c). On
    // 1.3 all are core: only the test switches leave them out.
    g_vk.sync2 = h13.synchronization2 && !no_s2;
    g_vk.eds = (g_vk.api >= VK_API_VERSION_1_3 || (cg[OPT_EDS] && q_eds.extendedDynamicState)) && !no_eds;
    g_vk.eds2 = g_vk.eds && (g_vk.api >= VK_API_VERSION_1_3 || (cg[OPT_EDS2] && q_eds2.extendedDynamicState2)) && !no_eds2;
    if (!g_vk.sync2) LOG("[vk] no synchronization2%s: Vulkan 1.0 barriers and submissions\n", no_s2 ? " (LARECOMP_NO_SYNC2)" : "");
    if (!g_vk.eds) LOG("[vk] no extended dynamic state%s: states baked into pipelines\n", no_eds ? " (LARECOMP_NO_EDS)" : "");
    else if (!g_vk.eds2) LOG("[vk] no extended dynamic state 2: depth bias and primitive restart in the pipelines\n");
    // Dynamic rendering where the driver has it; without, classic render passes (rpcompat.c).
    // Default off on ARM Mali r49+ (vkCmdBeginRendering triggers Scudo mmap/munmap churn in the driver);
    // LARECOMP_NO_DYNAMIC_RENDERING=0 forces dynamic rendering on, =1 forces classic render passes on any driver.
    bool dr_supported = h13.dynamicRendering != VK_FALSE;
    int dr_setting = g_settings.dyn_render;
    const char *dr_reason = NULL;
    no_dr_env = getenv("LARECOMP_NO_DYNAMIC_RENDERING");
    bool maleoon_off = dyn_render_maleoon_off(no_dr_env, dr_setting);  // (Automatic on a Maleoon: off, #240 #301)
    bool dr_auto = dr_supported && g_vk.props.vendorID != 0x19e5 &&
                   vk_dyn_render_auto_default((uint32_t)driver.driverID, driver.driverInfo, driver_props);
    g_vk.dyn_render = vk_dyn_render_want(dr_supported, (uint32_t)driver.driverID, driver.driverInfo,
                                         driver_props, no_dr_env, maleoon_off ? 0 : dr_setting, &dr_reason);
    if (maleoon_off && dr_supported) dr_reason = "automatic: Huawei Maleoon, #240";
    vk_dyn_render_note_start(dr_supported, dr_auto, g_vk.dyn_render);
    bool dr_env_valid = false;
    bool dr_env_off = false;
    dr_env_valid = vk_compat_parse_env_bool(no_dr_env, &dr_env_off);
    (void)dr_env_off;
    if (!g_vk.dyn_render)
        LOG("[vk] no dynamic rendering (%s): classic render passes\n", dr_reason);
    else if (dr_env_valid || dr_setting == 1)
        LOG("[vk] dynamic rendering enabled (%s)\n", dr_reason);
    LOG("[vk-cap] gpu %s vendor %#x device %#x api %u.%u.%u driver-id %u name %s info %s\n",
        g_vk.props.deviceName, g_vk.props.vendorID, g_vk.props.deviceID, VK_API_VERSION_MAJOR(g_vk.props.apiVersion),
        VK_API_VERSION_MINOR(g_vk.props.apiVersion), VK_API_VERSION_PATCH(g_vk.props.apiVersion),
        (unsigned)driver.driverID, driver.driverName, driver.driverInfo);
    LOG("[vk-cap] storage16 %u timeline %u mirror-clamp %u scalar %u dynamic-rendering %u sync2 %u demote %u terminate %u maintenance4 %u int64 %u int8 %u storage8 %u uniform-storage8 %u BC %u ASTC %u timestamps %u\n",
        h11.storageBuffer16BitAccess, h12.timelineSemaphore, h12.samplerMirrorClampToEdge, h12.scalarBlockLayout,
        h13.dynamicRendering, h13.synchronization2, h13.shaderDemoteToHelperInvocation, h13.shaderTerminateInvocation,
        h13.maintenance4, have.features.shaderInt64, h12.shaderInt8, h12.storageBuffer8BitAccess,
        h12.uniformAndStorageBuffer8BitAccess, have.features.textureCompressionBC, have.features.textureCompressionASTC_LDR,
        g_vk.props.limits.timestampComputeAndGraphics);
    {   // (test) LARECOMP_VK_STORAGE_RANGE_MB=128: act as a driver whose storage buffers reach no further (Turnip on Adreno 7xx)
        const char *e = getenv("LARECOMP_VK_STORAGE_RANGE_MB");
        uint64_t mb = e ? strtoull(e, NULL, 10) : 0;
        if (mb >= 128 && mb << 20 < g_vk.props.limits.maxStorageBufferRange) g_vk.props.limits.maxStorageBufferRange = (uint32_t)(mb << 20);
    }
    {   // (for driver compatibility reports: how far a storage buffer reaches and the memory types, vulkan/exec.c)
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
        char types[256] = "";
        size_t n = 0;
        for (uint32_t i = 0; i < mp.memoryTypeCount && n < sizeof types - 16; i++)
            n += (size_t)snprintf(types + n, sizeof types - n, " %u:0x%x", i, (unsigned)mp.memoryTypes[i].propertyFlags);
        LOG("[vk-cap] storage range %llu MB, storage offset alignment %llu, memory types%s\n",
            (unsigned long long)(g_vk.props.limits.maxStorageBufferRange >> 20),
            (unsigned long long)g_vk.props.limits.minStorageBufferOffsetAlignment, types);
    }
    const char *missing = vk_missing_backend_feature(&h11, &h12, &h13);
    if (missing) FATAL("%sVulkan driver on %s lacks a feature required by this renderer: %s. " DRIVER_HINT "\n"
                       "Driver: %s. Include this message, phone model and app version in your bug report.\n",
                       rejected_note(), g_vk.props.deviceName, missing, driver.driverName);
#endif
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
        .vertexAttributeInstanceRateDivisor = VK_TRUE, .vertexAttributeInstanceRateZeroDivisor = VK_FALSE};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, .customBorderColors = VK_TRUE,
        .customBorderColorWithoutFormat = VK_TRUE, .pNext = g_vk.divisor ? &div : NULL};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = g_vk.dyn_render, .synchronization2 = VK_TRUE,
                                            .shaderDemoteToHelperInvocation = VK_TRUE, .shaderTerminateInvocation = VK_TRUE,
                                            .maintenance4 = VK_TRUE,
                                            .pNext = g_vk.custom_border ? (void *)&cbc : g_vk.divisor ? (void *)&div : NULL};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .timelineSemaphore = VK_TRUE, .shaderInt8 = VK_TRUE, .samplerMirrorClampToEdge = VK_TRUE,
                                            .uniformAndStorageBuffer8BitAccess = VK_TRUE, .storageBuffer8BitAccess = VK_TRUE,
                                            .scalarBlockLayout = h12.scalarBlockLayout, .pNext = &f13};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                            .storageBuffer16BitAccess = VK_TRUE, .pNext = &f12};
    VkPhysicalDeviceFaultFeaturesEXT ff = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, .deviceFault = VK_TRUE,
                                           .pNext = &f11};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = fault ? (void *)&ff : (void *)&f11};
    VkPhysicalDeviceFeatures *b = &f.features, *h = &have.features;
#ifdef __ANDROID__
    {   // Adreno has no uniformAndStorageBuffer8BitAccess, and no shader uses 8-bit uniform buffers
        // (docs/las/ANDROID-PORT.md, Fase 0): the 8-bit features only when the driver has them
        f12.shaderInt8 = h12.shaderInt8;
        f12.uniformAndStorageBuffer8BitAccess = h12.uniformAndStorageBuffer8BitAccess;
        f12.storageBuffer8BitAccess = h12.storageBuffer8BitAccess;
        // nor 16-bit storage: no translated or built-in shader declares it, and the Adreno 610 under Turnip lacks it
        // (LAS Recomp's issue #4). LARECOMP_VK_NO_STORAGE16=1 (test): as if it lacked it.
        if (env_on("LARECOMP_VK_NO_STORAGE16"))
            h11.storageBuffer16BitAccess = VK_FALSE, LOG("[vk] 16-bit storage left off (LARECOMP_VK_NO_STORAGE16)\n");
        f11.storageBuffer16BitAccess = h11.storageBuffer16BitAccess;
        // synchronization2, demote and terminate as the driver has them (optional below 1.3: device.c OPT_*)
        f13.synchronization2 = g_vk.sync2;
        f13.shaderDemoteToHelperInvocation = h13.shaderDemoteToHelperInvocation;
        f13.shaderTerminateInvocation = h13.shaderTerminateInvocation;
    }
    // Below 1.3: the same features through the extensions' structures (1.2: its own 11 / 12 ones and the 1.3
    // extensions'; 1.1: the extensions' for both), ahead of the optional ones f13 led to - only those in use
    VkPhysicalDeviceDynamicRenderingFeaturesKHR e_dr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR,
                                                        .dynamicRendering = VK_TRUE};
    VkPhysicalDeviceSynchronization2FeaturesKHR e_s2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR,
                                                        .synchronization2 = VK_TRUE};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT e_eds = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, .extendedDynamicState = VK_TRUE};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT e_eds2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, .extendedDynamicState2 = VK_TRUE};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeaturesEXT e_dem = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES_EXT,
        .shaderDemoteToHelperInvocation = VK_TRUE};
    VkPhysicalDeviceShaderTerminateInvocationFeaturesKHR e_term = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES_KHR,
        .shaderTerminateInvocation = VK_TRUE};
    VkPhysicalDeviceTimelineSemaphoreFeatures e_tl = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
                                                      .timelineSemaphore = VK_TRUE};
    VkPhysicalDeviceShaderFloat16Int8Features e_i8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
                                                      .shaderInt8 = h12.shaderInt8, .pNext = &e_tl};
    VkPhysicalDevice8BitStorageFeatures e_b8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES,
                                                .storageBuffer8BitAccess = h12.storageBuffer8BitAccess,
                                                .uniformAndStorageBuffer8BitAccess = h12.uniformAndStorageBuffer8BitAccess,
                                                .pNext = &e_i8};
    VkPhysicalDeviceScalarBlockLayoutFeatures e_sbl = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES,
                                                       .scalarBlockLayout = VK_TRUE, .pNext = &e_b8};
    VkPhysicalDevice16BitStorageFeatures e_b16 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
                                                  .storageBuffer16BitAccess = h11.storageBuffer16BitAccess,
                                                  .pNext = h12.scalarBlockLayout ? (void *)&e_sbl : (void *)&e_b8};
    if (g_vk.api < VK_API_VERSION_1_3) {
        void *x = f13.pNext;  // (the 1.3 extensions' in use, ahead of the optional ones f13 led to)
#define ECHAIN(on, s) do { if (on) { (s).pNext = x; x = &(s); } } while (0)
        ECHAIN(g_vk.dyn_render, e_dr);
        ECHAIN(g_vk.sync2, e_s2);
        ECHAIN(g_vk.eds, e_eds);
        ECHAIN(g_vk.eds2, e_eds2);
        ECHAIN(h13.shaderDemoteToHelperInvocation, e_dem);
        ECHAIN(h13.shaderTerminateInvocation, e_term);
#undef ECHAIN
        e_tl.pNext = x;
        void *head = &e_b16;
        if (g_vk.api >= VK_API_VERSION_1_2) {
            f12.pNext = x;  // (f11 -> f12 -> the 1.3 extensions'; f13 left out)
            head = &f11;
        }
        ff.pNext = head;
        f.pNext = fault ? (void *)&ff : head;
    }
#endif
    b->independentBlend = h->independentBlend;
    b->dualSrcBlend = h->dualSrcBlend;
    b->fillModeNonSolid = h->fillModeNonSolid;
    b->samplerAnisotropy = h->samplerAnisotropy;
    g_vk.aniso = h->samplerAnisotropy != VK_FALSE;
    g_vk.max_aniso = g_vk.props.limits.maxSamplerAnisotropy;
    b->textureCompressionBC = h->textureCompressionBC;
#ifdef __ANDROID__
    b->textureCompressionASTC_LDR = h->textureCompressionASTC_LDR;  // (Adreno: the game's ASTC textures as they are)
    b->textureCompressionETC2 = h->textureCompressionETC2;          // (Mali / EAC R11/RG11: LARECOMP_BC_EAC)
#endif
    b->shaderInt64 = h->shaderInt64;
    g_vk.shader_int64 = h->shaderInt64;
    b->depthBiasClamp = h->depthBiasClamp;
    b->depthClamp = h->depthClamp;
    b->largePoints = h->largePoints;
    b->wideLines = h->wideLines;
    b->imageCubeArray = h->imageCubeArray;
    b->sampleRateShading = h->sampleRateShading;
    b->fragmentStoresAndAtomics = h->fragmentStoresAndAtomics;
    b->vertexPipelineStoresAndAtomics = h->vertexPipelineStoresAndAtomics;
    b->robustBufferAccess = h->robustBufferAccess;  // guest shaders index cbufs freely: keep OOB reads harmless
    b->shaderClipDistance = h->shaderClipDistance;
    // (frame generation, lsfg/: its shaders take 16-bit floats and storage images of any format, unformatted writes)
    b->shaderStorageImageExtendedFormats = h->shaderStorageImageExtendedFormats;
    b->shaderStorageImageWriteWithoutFormat = h->shaderStorageImageWriteWithoutFormat;
#ifdef __ANDROID__
    if (g_vk.api >= VK_API_VERSION_1_2) f12.shaderFloat16 = h12.shaderFloat16;
    // (and scalar block layout: Lossless.dll's SPIR-V isn't ours to check, so without it no frame generation)
    g_vk.lsfg_features = g_vk.api >= VK_API_VERSION_1_2 && h12.shaderFloat16 && h12.scalarBlockLayout &&
                         h->shaderStorageImageExtendedFormats &&
                         h->shaderStorageImageWriteWithoutFormat;
#endif
#ifdef __ANDROID__
    if (!h->shaderInt64) LOG("[vk] no shaderInt64: translating shader address/carry math to 32-bit words\n");
#else
    if (!h->shaderInt64) LOG("[vk] warning: no shaderInt64 (64-bit address math in shaders)\n");
#endif
#ifdef __ANDROID__
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    if (g_vk.map_placed) {
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT pf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &pf};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &q);
        VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 qp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &qp);
        g_vk.placed_align = pp.minPlacedMemoryMapAlignment;
        if (pf.memoryMapPlaced) {
            placed.memoryMapPlaced = VK_TRUE;
            placed.pNext = f.pNext;
            f.pNext = &placed;
        } else {
            g_vk.map_placed = false;
            n_ext -= 2;  // (the two map extensions were the last added)
        }
    }
    VkPhysicalDeviceRobustness2FeaturesEXT rb2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    if (robustness2) {  // (null descriptors only - frame generation's; the robust accesses stay off)
        VkPhysicalDeviceRobustness2FeaturesEXT q2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q2};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &q);
        if (q2.nullDescriptor) {
            rb2.nullDescriptor = VK_TRUE;
            rb2.pNext = f.pNext;
            f.pNext = &rb2;
            ext[n_ext++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
            g_vk.null_descriptors = true;
        }
    }
    VkPhysicalDeviceMaintenance5FeaturesKHR m5 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, .maintenance5 = VK_TRUE};
    if (maintenance5) { m5.pNext = f.pNext; f.pNext = &m5; LOG("[vk-cap] maintenance5 on\n"); }
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pex = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, .pipelineExecutableInfo = VK_TRUE};
    if (g_vk.exec_stats) { pex.pNext = f.pNext; f.pNext = &pex; }
    // Move vertex attribute/binding layout from PipeKey to vkCmdSetVertexInputEXT to cut permutation churn.
    // Enabled by default on Turnip and ARM proprietary Mali r49+ (LARECOMP_DYN_VI=1/0 overrides, LARECOMP_NO_DYN_VI=1: off).
    const char *dvi = getenv("LARECOMP_DYN_VI");
    bool no_dvi = env_on("LARECOMP_NO_DYN_VI");
    bool want_dvi = vk_dyn_vi_want((uint32_t)driver.driverID, driver.driverInfo, driver_props, dvi, no_dvi);
    g_vk.dyn_vi = want_dvi && g_vk.eds && have_dyn_vi && vids_have.vertexInputDynamicState &&
                  g_vk.props.limits.maxVertexInputBindings > 16;  // ZERO_BINDING = 16
    const char *dvi_why = no_dvi ? "LARECOMP_NO_DYN_VI"
        : (dvi && *dvi && !want_dvi) ? "LARECOMP_DYN_VI=0"
        : !want_dvi ? (driver_props ? "driver excluded by default" : "no driver properties")
        : !g_vk.eds ? "no extendedDynamicState"
        : !have_dyn_vi ? "missing extension"
        : !vids_have.vertexInputDynamicState ? "feature disabled"
        : g_vk.props.limits.maxVertexInputBindings <= 16 ? "maxVertexInputBindings <= 16"
        : (dvi && *dvi) ? "LARECOMP_DYN_VI" : "driver default";
    LOG("[vk-cap] dynamic vertex input: %s (%s)\n", g_vk.dyn_vi ? "on" : "off", dvi_why);
    // Huawei's Maleoon 910 fails the pipelines whose vertex binding numbers have gaps ("Vertex buffer binding is not
    // continuous", VK_ERROR_OUT_OF_HOST_MEMORY), and the characters' parts drawn with them were missing (#636).
    // A driver with 16 vertex bindings has no binding 16 (ZERO_BINDING, where unbound attributes read (0, 0, 0, 1)):
    // MaliSX2 (MALI_MAX_VBS 16) wrote past its binding array in its release builds, and BOTW's skinned meshes came
    // out stretched across the screen on the Mali-G68. Numbered without gaps, the zero binding takes the first free
    // slot. LARECOMP_VB_COMPACT=1/0 overrides.
    const char *vbc = getenv("LARECOMP_VB_COMPACT");
    uint32_t max_vb = g_vk.props.limits.maxVertexInputBindings;
    bool maleoon = g_vk.props.vendorID == 0x19e5, few_vb = max_vb <= ZERO_BINDING;
    g_vk.vb_compact = !g_vk.dyn_vi && (vbc && *vbc ? atoi(vbc) != 0 : maleoon || few_vb);
    LOG("[vk-cap] vertex bindings: %u, %s (%s)\n", max_vb, g_vk.vb_compact ? "without gaps" : "by stream",
        g_vk.dyn_vi ? "dynamic vertex input" : vbc && *vbc ? "LARECOMP_VB_COMPACT" : maleoon ? "Maleoon"
        : few_vb ? "binding 16 out of range" : "driver default");
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vids = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT,
        .vertexInputDynamicState = VK_TRUE};
    if (g_vk.dyn_vi) {
        ext[n_ext++] = VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME;
        vids.pNext = f.pNext;
        f.pNext = &vids;
    }
    // Enable Vulkan 1.3 pipelineCreationCacheControl on verified Mali r49+ drivers so warm cache hits resolve inline
    // without skipping frames (LARECOMP_VK_CACHE_CTRL=1/0 overrides, LARECOMP_VK_NO_CACHE_CTRL=1: off).
    const char *pcc_env = getenv("LARECOMP_VK_CACHE_CTRL");
    bool no_pcc = env_on("LARECOMP_VK_NO_CACHE_CTRL");
    bool no_pcache = getenv("LARECOMP_VK_NO_PIPELINE_CACHE") != NULL;
    VkBool32 pcc_enable_v13 = VK_FALSE;
    const char *pcc_why = NULL;
    g_vk.pipe_cache_ctrl = vk_pipe_cache_ctrl_select(
        g_vk.api, h13.pipelineCreationCacheControl, (uint32_t)driver.driverID, driver.driverInfo,
        driver_props, pcc_env, no_pcc, no_pcache, &pcc_enable_v13, &pcc_why);
    if (g_vk.api >= VK_API_VERSION_1_3)
        f13.pipelineCreationCacheControl = pcc_enable_v13;
    LOG("[vk-cap] pipeline cache control: %s (%s)\n", g_vk.pipe_cache_ctrl ? "on" : "off", pcc_why);
#endif
    bool hdr_meta_enabled = have_hdr_metadata && n_ext < sizeof ext / sizeof ext[0];
    if (hdr_meta_enabled) ext[n_ext++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qfam,
                                  .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f, .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi, .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext};
#ifdef __ANDROID__
    g_vk.is_turnip = driver.driverID == VK_DRIVER_ID_MESA_TURNIP;
    extern void vk_gpu_floor_before(bool turnip), vk_gpu_floor_after(void);  // (gpu_floor.c: Turnip's kernel contexts)
    vk_gpu_floor_before(g_vk.is_turnip);
#endif
#ifdef __ANDROID__
    uint64_t fpcr = vk_fp_host("vkCreateDevice");  // (the driver's threads made here inherit the FPCR)
#endif
    VK_CHECK(vkCreateDevice(g_vk.phys, &di, NULL, &g_vk.dev));
#ifdef __ANDROID__
    vk_fp_put(fpcr);
    vk_gpu_floor_after();
    volkLoadDevice(g_vk.dev);
    compat_aliases();
    fp_wrap_compiles();
    if (g_vk.dyn_vi && !vkCmdSetVertexInputEXT) {
        g_vk.dyn_vi = false;
        LOG("[vk-cap] dynamic vertex input disabled: vkCmdSetVertexInputEXT missing from driver\n");
    }
    LOG("[vk] Vulkan %u.%u device, %u extensions\n", VK_API_VERSION_MAJOR(g_vk.api), VK_API_VERSION_MINOR(g_vk.api), n_ext);
#endif
    pfn_set_hdr_metadata = hdr_meta_enabled
                               ? (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(g_vk.dev, "vkSetHdrMetadataEXT")
                               : NULL;
    g_vk.ext_hdr_metadata = pfn_set_hdr_metadata != NULL;
    vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);

    VmaAllocatorCreateInfo ai = {.physicalDevice = g_vk.phys, .device = g_vk.dev, .instance = g_vk.inst,
                                 .vulkanApiVersion = VK_API_VERSION_1_3};
#ifdef __ANDROID__
    ai.vulkanApiVersion = g_vk.api;
    VmaVulkanFunctions vf = {.vkGetInstanceProcAddr = vkGetInstanceProcAddr, .vkGetDeviceProcAddr = vkGetDeviceProcAddr};
    ai.pVulkanFunctions = &vf;  // (VMA_DYNAMIC_VULKAN_FUNCTIONS: from the driver volk loaded)
    {   // Low RAM (exec.c vk_low_ram): 32 MB blocks, not VMA's 256 MB - a block taken whole for a few textures (the GPU
        // memory went from 96 to 480 MB at once on a 4 GB tablet's title screen)
        extern bool vk_low_ram(void);
        if (vk_low_ram()) ai.preferredLargeHeapBlockSize = 32ull << 20;
    }
#endif
    VK_CHECK(vmaCreateAllocator(&ai, &g_vk.vma));

    VkSemaphoreTypeCreateInfo st = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0};
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &st};
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_vk.timeline));
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_vk.pool));

    // A null cache disables both persistence and in-memory retention by the driver. Merely
    // skipping the file still left an ever-growing cache during long Mali sessions.
    if (getenv("LARECOMP_VK_NO_PIPELINE_CACHE")) {
        g_vk.pcache = VK_NULL_HANDLE;
        LOG("[vk-cache] disabled: no in-memory or disk pipeline cache\n");
        return;
    }
    // pipeline cache: cache/vk_pipelines.bin (written by vk_pipeline_cache_save); Android: one file per driver
    size_t sz = 0;
    void *data = NULL;
    FILE *fp = fopen(PCACHE_FILE, "rb");
    if (fp) {
#ifdef __ANDROID__  // (a size cap and the public header checked: a file from another driver or a cut-off write)
        long length = -1;
        if (!fseek(fp, 0, SEEK_END)) length = ftell(fp);
        if (length >= 32 && (unsigned long)length <= VK_BACKEND_PIPELINE_CACHE_MAX && !fseek(fp, 0, SEEK_SET)) {
            data = malloc((size_t)length);
            if (data && fread(data, 1, (size_t)length, fp) == (size_t)length &&
                vk_backend_cache_compatible(data, (size_t)length, &g_vk.props)) sz = (size_t)length;
        }
        if (!sz) { LOG("[vk-cache] ignoring unreadable, malformed or incompatible pipeline cache; starting empty\n");
            free(data); data = NULL; }
#else
        fseek(fp, 0, SEEK_END);
        sz = (size_t)ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(sz);
        if (fread(data, 1, sz, fp) != sz) sz = 0;
#endif
        fclose(fp);
    }
    VkPipelineCacheCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = sz,
                                    .pInitialData = data};
    if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache) != VK_SUCCESS) {
#ifdef __ANDROID__
        LOG("[vk-cache] driver rejected pipeline cache; retrying empty\n");
        pc.pInitialData = NULL;
#endif
        pc.initialDataSize = 0;
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));
    }
    g_pcache_loaded_bytes = sz;
#ifdef __ANDROID__
    LOG("[vk-cache] %s: %zu KB\n", PCACHE_FILE, sz >> 10);
#endif
    free(data);
}

void vk_pipeline_cache_save(void) {
    if (!g_vk.pcache) return;
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) != VK_SUCCESS || !sz) return;
    // The loader rejects larger files too. Avoid a large temporary allocation under memory pressure.
    if (sz > VK_BACKEND_PIPELINE_CACHE_MAX) {
        static bool told;
        if (!told) { told = true; LOG("[vk-cache] save skipped: %zu bytes exceeds the cache file limit\n", sz); }
        return;
    }
    void *data = malloc(sz);
    if (!data) {
        LOG("[vk-cache] save skipped: cannot allocate %zu bytes\n", sz);
        return;
    }
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data) == VK_SUCCESS) {
        mkdir("cache", 0755);
        char tmp[128];
        snprintf(tmp, sizeof tmp, "%s.tmp", PCACHE_FILE);
        FILE *f = fopen(tmp, "wb");
        if (f) {
            bool ok = fwrite(data, 1, sz, f) == sz;
            fclose(f);
            if (ok) {
                remove(PCACHE_FILE);
                rename(tmp, PCACHE_FILE);
#ifdef __ANDROID__
                remove("cache/vk_pipelines.bin");  // (the old single file: this driver's own is written now)
#endif
            }
        }
    }
    free(data);
}

// ================================================================== swapchain
static bool swapchain_readback = true;  // (Android: false where the surface can't be a transfer source)
#ifdef __ANDROID__
static bool g_sc_fifo120;  // (the swapchain was made FIFO for Frame rate 120: made again when that changes)
static bool want_fifo120(void) { return !getenv("LARECOMP_VK_PRESENT") && g_settings.present_fifo < 0 && fps_mode_now() == 5; }
#endif
static VkPresentModeKHR present_mode(void) {
    // MAILBOX by default: the game paces itself (vi.c's emulated 60 Hz vsync), and with FIFO every submission
    // queued behind the one waiting for a window image, so the game's fence waits followed the presentation engine:
    // a throttled / captured / busy compositor slowed the whole game (4-21 fps with the GPU mostly idle; mailbox:
    // 60). No tearing. LARECOMP_VK_PRESENT=fifo|immediate|mailbox to choose.
    // Android: the start screen's "Wait for the screen (FIFO)" (g_settings.present_fifo); its Automatic is FIFO on
    // Adreno 7xx, where with MAILBOX the picture froze for seconds at a time while the game ran on and its audio
    // played (#367, Adreno 730: FIFO ended it).
    const char *e = getenv("LARECOMP_VK_PRESENT");
    bool fifo = false;
#ifdef __ANDROID__
    if (!e) {
        extern bool vk_adreno_7xx(const char *name);
        fifo = g_settings.present_fifo < 0 ? vk_adreno_7xx(g_vk.props.deviceName) : g_settings.present_fifo != 0;
    }
    // (Frame rate 120, Automatic: FIFO - its queue holds the frame the pacer runs ahead, nvn/objects.c; with MAILBOX a
    // frame queued is replaced by the next and a late one shows late)
    g_sc_fifo120 = !e && g_settings.present_fifo < 0 && fps_mode_now() == 5;
    if (g_sc_fifo120) fifo = true;
#endif
    VkPresentModeKHR want = fifo ? VK_PRESENT_MODE_FIFO_KHR
                          : !e || !strcmp(e, "mailbox") ? VK_PRESENT_MODE_MAILBOX_KHR
                          : !strcmp(e, "immediate") ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, NULL);
    VkPresentModeKHR m[16];
    if (n > 16) n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, m);
    for (uint32_t i = 0; i < n; i++) if (m[i] == want) return want;
    return VK_PRESENT_MODE_FIFO_KHR;
}

#ifdef __ANDROID__
static bool surface_lost;  // (android_surface_ready makes the surface and swapchain again at the next frame)

// The surface went away under a swapchain being made (back from the background with the new window at the old one's
// address, so it looked unchanged: issue #108's FATAL): no swapchain now; the next frame makes the surface again.
// Pre-rotation (default on Mali; LARECOMP_PREROTATE=0 / 1): the surface is the panel's portrait one turned a quarter
// (transform 90 / 270), and an unturned landscape swapchain is turned by the compositor - on some Mali phones as GPU
// (CLIENT) composition every frame. With it the window images are portrait, made with that transform (scanned out as
// they are); everything draws as before into landscape images of their own (g_vk.sc_images / sc_views, sc_extent),
// turned into the window image at the frame's end (exec.c vk_present_rotate).
static bool prerot;
static int prerot_mode;  // (present.vert: 1 / 2)
static VkExtent2D prerot_ext;
static VkImage prerot_img[VK_MAX_SWAP_IMAGES];
static VkImageView prerot_view[VK_MAX_SWAP_IMAGES];
static VmaAllocation prerot_mem[VK_MAX_SWAP_IMAGES];
static uint32_t prerot_n;

static void prerot_release(void) {  // (after g_vk.sc_views are destroyed: the landscape images and the window images' views)
    for (uint32_t i = 0; i < prerot_n; i++) {
        vk_rp_forget_view(prerot_view[i]);
        vkDestroyImageView(g_vk.dev, prerot_view[i], NULL);
        vmaDestroyImage(g_vk.vma, g_vk.sc_images[i], prerot_mem[i]);
    }
    prerot_n = 0;
}

// Settings > Video > Output resolution's "Scaling to the screen: Display" (g_settings.out_display): the window images
// at the final image's lines so the game draws its last pass and menus at that size and the display compositor scales
// them up. LARECOMP_SWAP_H / LARECOMP_SWAP_AB / LARECOMP_SWAP_B_PREROTATE for in-run tests.
static bool swap_ab(void) {
    static int ab = -1;
    if (ab < 0) { const char *e = getenv("LARECOMP_SWAP_AB"); ab = e ? atoi(e) : 0; }
    return ab > 0;
}
static bool swap_b_now(void) {
    static Uint64 t0;
    if (!t0) t0 = SDL_GetTicks() | 1;
    if (!swap_ab()) return true;
    return (SDL_GetTicks() - t0) / 1000 / (Uint64)atoi(getenv("LARECOMP_SWAP_AB")) % 2 == 1;
}
static int swap_lines(int screen_h) {
    static int env = -1;
    if (env < 0) { const char *e = getenv("LARECOMP_SWAP_H"); env = e ? atoi(e) : 0; }
    if (env > 0) return env;
    if (!g_settings.out_display) return 0;
    extern bool vk_low_ram(void);
    int lines = g_settings.out_lines == OUT_AUTO ? (vk_low_ram() ? 720 : 1080) : g_settings.out_lines;
    return lines > 0 && lines < screen_h ? lines : 0;
}
static void swap_size(int *w, int *h) {
    int th = swap_lines(*h);
    if (th <= 0 || th >= *h || !swap_b_now()) return;
    *w = (int)((int64_t)*w * th / *h) & ~1;
    *h = th;
}

static void swapchain_surface_lost(VkSwapchainKHR old) {
    LOG("[vk] window surface lost while making the swapchain: made again at the next frame\n");
    for (uint32_t i = 0; i < g_vk.sc_count; i++) vk_rp_forget_view(g_vk.sc_views[i]), vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
    prerot_release();
    g_vk.sc_count = 0;
    if (old) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    g_vk.swapchain = VK_NULL_HANDLE;
    surface_lost = true;
}
#endif

static int s_sc_built_want_mode = -1;

#ifdef __ANDROID__
static float vk_hdr_desired_headroom(float pw) {
    float want_peak = settings_eff_hdr_peak_nits();
    return pw > 1.0f ? (want_peak / pw) : 1.0f;
}

static int vk_hdr_pw_profile_id(void) {
    static int pw_profile = -1;
    if (pw_profile < 0) {
        const char *env = getenv("LARECOMP_HDR_PW_PROFILE");
        if (env && !strcmp(env, "proxdr")) pw_profile = VK_HDR_PW_PROFILE_PROXDR;
        else if (env && !strcmp(env, "default")) pw_profile = VK_HDR_PW_PROFILE_DEFAULT;
        else {
            char mfg[PROP_VALUE_MAX] = {0};
            __system_property_get("ro.product.manufacturer", mfg);
            if (!strcasecmp(mfg, "OPPO") || !strcasecmp(mfg, "OnePlus") || !strcasecmp(mfg, "realme"))
                pw_profile = VK_HDR_PW_PROFILE_PROXDR;
            else
                pw_profile = VK_HDR_PW_PROFILE_DEFAULT;
        }
        LOG("[hdr] auto paper white profile: %s\n",
            pw_profile == VK_HDR_PW_PROFILE_PROXDR ? "proxdr (203-275 nits)" : "default (140-225 nits)");
    }
    return pw_profile;
}
#endif

static bool vk_hdr_metadata_env_enabled(void) {
    static int md_en = -1;
    if (md_en < 0) {
        const char *e = getenv("LARECOMP_HDR_METADATA");
        md_en = e ? (atoi(e) != 0) : 1;
    }
    return md_en != 0;
}

static float vk_hdr_effective_peak(float pw, int want_mode) {
    float peak = settings_eff_hdr_peak_nits();
#ifdef __ANDROID__
    float ratio = plat_hdr_sdr_ratio();
    float panel_max = plat_hdr_max_nits();
    static int ignore_ratio = -1;
    if (ignore_ratio < 0) {
        const char *ign = getenv("LARECOMP_HDR_IGNORE_RATIO");
        ignore_ratio = (ign && atoi(ign) != 0) ? 1 : 0;
    }
    if (panel_max > 0.0f && peak > panel_max) peak = panel_max;
    float user_peak = peak;
    if (!ignore_ratio && (want_mode == HDR_AUTO || want_mode == HDR_PQ10) && ratio > 1.05f) {
        float ratio_peak = pw * ratio;
        if (ratio_peak < peak) peak = ratio_peak;
        float floor_nits = fmaxf(pw * 3.0f, 600.0f);
        if (floor_nits > user_peak) floor_nits = user_peak;
        if (peak < floor_nits) peak = floor_nits;
    }
    (void)want_mode;
    if (peak < 280.0f) peak = 280.0f;
#else
    (void)pw; (void)want_mode;
    if (peak < 600.0f) peak = 600.0f;
#endif
    if (peak > 1600.0f) peak = 1600.0f;
    return peak;
}

static VkHdrAutoPwState g_hdr_auto_pw;
static float s_hdr_applied_md_peak;

static float vk_hdr_resolve_paper_white(bool force_snap) {
    if (!settings_eff_hdr_paper_white_auto()) {
        g_hdr_auto_pw.initialized = false;
        return settings_eff_hdr_paper_white();
    }
#ifdef __ANDROID__
    float norm = plat_display_brightness_norm();
    if (norm < 0.0f) return settings_eff_hdr_paper_white();
    static uint32_t last_snap_gen;
    uint32_t snap_gen = plat_display_brightness_snap_gen();
    bool snap = force_snap || !g_hdr_auto_pw.initialized || (snap_gen != last_snap_gen);
    last_snap_gen = snap_gen;
    int pw_profile = vk_hdr_pw_profile_id();
    float pw = vk_hdr_auto_pw_update_profile(&g_hdr_auto_pw, norm, plat_now_ns(), snap, pw_profile);
    static float last_logged_pw = -1.0f;
    if (snap || fabsf(pw - last_logged_pw) >= 4.9f) {
        LOG("[hdr] auto paper white -> %.0f nits (brightness=%.0f%%, snap=%d)\n",
            pw, norm * 100.0f, snap ? 1 : 0);
        last_logged_pw = pw;
    }
    return pw;
#else
    (void)force_snap;
    return settings_eff_hdr_paper_white();
#endif
}

static float vk_hdr_resolve_metadata_peak(float pw, float shader_peak) {
#ifdef __ANDROID__
    return vk_hdr_metadata_peak(pw, shader_peak, plat_hdr_sdr_ratio(), plat_display_brightness_norm(), vk_hdr_pw_profile_id());
#else
    (void)pw;
    return shader_peak;
#endif
}

static void vk_apply_hdr_metadata(float pw, float peak) {
    g_vk.hdr_applied_paper_white = pw;
    g_vk.hdr_applied_peak = peak;
    float md_peak = vk_hdr_resolve_metadata_peak(pw, peak);
    s_hdr_applied_md_peak = md_peak;
#ifdef __ANDROID__
    static bool s_win_hdr_on = false;
    if (g_vk.hdr_active || s_win_hdr_on) {
        float headroom = vk_hdr_desired_headroom(pw);
        plat_set_window_hdr(g_vk.hdr_active, g_vk.hdr_active ? headroom : 0.0f);
        s_win_hdr_on = g_vk.hdr_active;
    }
#endif
    if (!g_vk.swapchain || !g_vk.hdr_active || !g_vk.ext_hdr_metadata || !pfn_set_hdr_metadata || !vk_hdr_metadata_env_enabled())
        return;
    VkHdrMetadataEXT md = {
        .sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
        .displayPrimaryRed = {0.708f, 0.292f},
        .displayPrimaryGreen = {0.170f, 0.797f},
        .displayPrimaryBlue = {0.131f, 0.046f},
        .whitePoint = {0.3127f, 0.3290f},
        .maxLuminance = md_peak,
        .minLuminance = 0.0001f,
        .maxContentLightLevel = md_peak,
        .maxFrameAverageLightLevel = pw,
    };
    pfn_set_hdr_metadata(g_vk.dev, 1, &g_vk.swapchain, &md);
}

static void create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
#ifdef __ANDROID__
    VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps);
    if (cr == VK_ERROR_SURFACE_LOST_KHR) { swapchain_surface_lost(g_vk.swapchain); return; }
    VK_CHECK(cr);
#else
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps));
#endif
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
#ifdef __ANDROID__
    swap_size(&w, &h);
    // The surface reports the panel's own (portrait) orientation; the window is landscape: images of the window's
    // size, turned by the compositor (or pre-rotated on Mali below)
    VkExtent2D ext = {(uint32_t)w, (uint32_t)h};
    VkSurfaceTransformFlagBitsKHR transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkExtent2D real_ext = ext;
    const char *pre_e = getenv("LARECOMP_PREROTATE");
    bool pre_want = pre_e ? atoi(pre_e) != 0 : g_vk.props.vendorID == 0x13B5;
    const char *pre_b = getenv("LARECOMP_SWAP_B_PREROTATE");
    if (pre_b && swap_b_now()) pre_want = atoi(pre_b) != 0;
    if (swap_ab()) LOG("[vk] swapchain A/B: %s\n", swap_b_now() ? "B" : "A");
    prerot = pre_want && (caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
                          caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR);
    if (prerot) {
        transform = caps.currentTransform;
        real_ext = (VkExtent2D){ext.height, ext.width};
        prerot_mode = transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? 2 : 1;
        if (env_on("LARECOMP_PREROTATE_FLIP")) prerot_mode ^= 3;
        prerot_ext = real_ext;
    }
    LOG("[vk] swapchain: surface %ux%u transform %#x, window %dx%d, present mode %d, images %u-%u\n", caps.currentExtent.width,
        caps.currentExtent.height, caps.currentTransform, w, h, present_mode(), caps.minImageCount, caps.maxImageCount);
#else
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : (VkExtent2D){(uint32_t)w, (uint32_t)h};
    VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
#endif
    if (!ext.width || !ext.height) return;  // minimised
    uint32_t nf = 0;
#ifdef __ANDROID__
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL));
    if (!nf) FATAL("Vulkan driver reports no display surface formats. Check the selected driver.\n");
    VkSurfaceFormatKHR fmts[128];
    if (nf > 128) nf = 128;
    VkResult format_result = vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
    if ((format_result != VK_SUCCESS && format_result != VK_INCOMPLETE) || !nf)
        FATAL("Vulkan surface format query failed: %d.\n", format_result);
    bool panel_hdr = plat_hdr_supported();
    float sdr_ratio = plat_hdr_sdr_ratio();
#else
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[128];
    if (nf > 128) nf = 128;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
    bool panel_hdr = true;
    float sdr_ratio = 1.0f;
#endif
    int want_hdr_mode = settings_eff_hdr_mode();
    VkSurfaceFormatKHR sf = {0};
    uint8_t hdr_kind = vk_select_hdr_surface_format(fmts, nf, want_hdr_mode, g_vk.ext_swapchain_colorspace, panel_hdr, &sf);
    s_sc_built_want_mode = want_hdr_mode;
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > 8) count = 8;  // (asked for: the driver may make more, up to VK_MAX_SWAP_IMAGES)
    if (count < caps.minImageCount) count = caps.minImageCount;
    const char *sc_env = getenv("LARECOMP_SWAP_IMAGES");  // (a test switch: as many as a driver that makes more)
    if (sc_env && atoi(sc_env) > 0) count = (uint32_t)atoi(sc_env);
#ifdef __ANDROID__  // (only the usages and composition the surface supports: drivers differ)
    if (count > VK_MAX_SWAP_IMAGES)
        FATAL("Surface needs %u swapchain images; renderer supports at most %d.\n", caps.minImageCount, VK_MAX_SWAP_IMAGES);
    VkImageUsageFlags usage = vk_backend_swapchain_usage(caps.supportedUsageFlags);
    VkCompositeAlphaFlagBitsKHR alpha = vk_backend_composite_alpha(caps.supportedCompositeAlpha);
    if (!usage || !alpha) FATAL("Vulkan surface lacks supported color rendering or composition (usage %#x alpha %#x).\n",
                               caps.supportedUsageFlags, caps.supportedCompositeAlpha);
    swapchain_readback = (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (!swapchain_readback) LOG("[vk-cap] window screenshots unavailable: surface has no transfer-source usage\n");
#else
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
#endif
    VkSwapchainKHR old = g_vk.swapchain;
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = g_vk.surface, .minImageCount = count,
#ifdef __ANDROID__
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = real_ext, .imageArrayLayers = 1,
#else
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = ext, .imageArrayLayers = 1,
#endif
        .imageUsage = usage,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = transform,
        .compositeAlpha = alpha, .presentMode = present_mode(), .clipped = VK_TRUE,
        .oldSwapchain = old};
#ifdef __ANDROID__
    VkResult sr = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_vk.swapchain);
    if (sr == VK_ERROR_SURFACE_LOST_KHR || sr == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) { swapchain_surface_lost(old); return; }
    VK_CHECK(sr);
#else
    VK_CHECK(vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_vk.swapchain));
#endif
    for (uint32_t i = 0; i < g_vk.sc_count; i++) vk_rp_forget_view(g_vk.sc_views[i]), vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
#ifdef __ANDROID__
    prerot_release();
#endif
    if (old) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    g_vk.sc_format = sf.format;
    g_vk.sc_colorspace = sf.colorSpace;
    g_vk.hdr_swapchain_kind = hdr_kind;
    g_vk.hdr_active = hdr_kind != VK_HDR_SC_NONE;
    g_vk.sc_extent = ext;
    float pw = vk_hdr_resolve_paper_white(true);
    float peak = vk_hdr_effective_peak(pw, want_hdr_mode);
    vk_apply_hdr_metadata(pw, peak);
    vk_imgui_backend_refresh();
    LOG("[vk-hdr] mode=%d active=%d kind=%u fmt=%d cs=%d paper_white=%.0f peak=%.0f md_peak=%.0f sdr_ratio=%.2f metadata=%d ext_cs=%d fmts=%u\n",
        want_hdr_mode, g_vk.hdr_active ? 1 : 0, (unsigned)hdr_kind, (int)sf.format, (int)sf.colorSpace,
        pw, peak, s_hdr_applied_md_peak, sdr_ratio,
        (g_vk.ext_hdr_metadata && vk_hdr_metadata_env_enabled()) ? 1 : 0, g_vk.ext_swapchain_colorspace ? 1 : 0, nf);
#ifdef __ANDROID__
    VK_CHECK(vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, NULL));
    if (g_vk.sc_count > VK_MAX_SWAP_IMAGES)
        FATAL("Driver created %u swapchain images; renderer supports at most %d.\n", g_vk.sc_count, VK_MAX_SWAP_IMAGES);
    VK_CHECK(vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images));
    if (prerot) {
        for (uint32_t i = 0; i < g_vk.sc_count; i++) {
            prerot_img[i] = g_vk.sc_images[i];
            VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = prerot_img[i],
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &prerot_view[i]));
            VkImageCreateInfo ci2 = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = sf.format,
                                     .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                     .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
            VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
            VK_CHECK(vmaCreateImage(g_vk.vma, &ci2, &ai, &g_vk.sc_images[i], &prerot_mem[i], NULL));
        }
        prerot_n = g_vk.sc_count;
        LOG("[vk] pre-rotation: window images %ux%u (transform %#x, turn %d), drawn at %ux%u\n", real_ext.width,
            real_ext.height, transform, prerot_mode, ext.width, ext.height);
    }
#else
    g_vk.sc_count = VK_MAX_SWAP_IMAGES;
    vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);
#endif
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vk.sc_images[i],
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vk.sc_views[i]));
    }
#ifdef __ANDROID__
    LOG("[vk] swapchain ready: mode %d, asked %u, got %u images\n", ci.presentMode, count, g_vk.sc_count);
#endif
}


static void recreate_swapchain(void) {
#ifdef __ANDROID__
    WdMark wd_mark = vk_wd_enter(WD_R_SWAPCHAIN, 0);  // (freeze watchdog: vkDeviceWaitIdle waits for all the GPU's work)
#endif
    vkDeviceWaitIdle(g_vk.dev);
    create_swapchain();
#ifdef __ANDROID__
    vk_wd_leave(wd_mark);
#endif
}

#ifdef __ANDROID__
// The app in the background loses its window surface (SDL clears the window's ANativeWindow, and gives the new one
// when it comes back): the Vulkan surface and swapchain are made again for the new window. Frames in between are
// skipped. Before this, everything after a trip to the background stayed black (every acquire: SURFACE_LOST).
static struct ANativeWindow *surface_aw;  // the window g_vk.surface was made for

static struct ANativeWindow *android_window(void) {
    return SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
}

static void android_create_surface(struct ANativeWindow *aw) {
    VkAndroidSurfaceCreateInfoKHR si = {.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, .window = aw};
    VK_CHECK(vkCreateAndroidSurfaceKHR(g_vk.inst, &si, NULL, &g_vk.surface));
    surface_aw = aw;
}

// Frame rate 40 / 45 (#207, #216): between 30 and 60, at a rate the screen shows evenly - 40 fps is three vsyncs at
// 120 Hz, 45 two at 90 Hz; at 60 Hz neither is (25 / 16.7 ms frames), so 30 there. The POCO F7 Ultra's system kept
// its 120 Hz when asked for 45 fps content (2026-11-03): the screen's own rate decides, read once a second.
static int between_for(float hz) { return hz > 110 ? 40 : hz > 80 ? 45 : hz > 50 ? 30 : 45; }

int vk_between_fps(void) {
    static int fps = 45;
    static uint64_t next;
    uint64_t now = SDL_GetTicksNS();
    if (now >= next) {
        next = now + 1000000000ull;
        const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
        float hz = m ? m->refresh_rate : 0;
        int f = between_for(hz);
        if (f != fps) LOG("[vk] Frame rate 40 / 45: %d fps on a %.0f Hz screen\n", f, hz);
        fps = f;
    }
    return fps;
}

// ... and the one the window asks for (android_frame_rate): from the fastest rate the screen offers, not the current
// one - HyperOS keeps a game at 60 Hz on a 120 Hz screen until it asks for more, so from the current rate 40 / 45 fell
// to 30 and never asked (POCO F7 Pro, 2026-11-15). The frame rate itself still follows the screen's rate
// (vk_between_fps): 30 until the system switches, and on a system that won't.
static int vk_between_target(void) {
    static int fps;
    if (!fps) {
        extern float plat_max_refresh_hz(void);
        float hz = plat_max_refresh_hz();
        fps = hz > 0 ? between_for(hz) : -1;
        LOG("[vk] Frame rate 40 / 45: the screen offers up to %.0f Hz\n", hz);
    }
    return fps > 0 ? fps : vk_between_fps();
}

// (hle/benchmark.c) the screen's refresh rate now
double vk_display_hz(void) {
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    return m ? m->refresh_rate : 0;
}

// ... and while it's set the window says so (40 or 45 fps content): a system that can switch to a rate where it's even
// may (a 120 Hz screen that offers 90 for 45); otherwise the system's own choice again. Asked again for a new window
// (from the background).
static void android_frame_rate(struct ANativeWindow *aw) {
    static struct ANativeWindow *asked_aw;
    static float asked = -1;
    float want = fps_mode_now() == 4 && vk_between_target() != 30 ? (float)vk_between_target() : 0.0f;
    // (Frame rate 120: the screen's 120 Hz - HyperOS keeps a game at 60 Hz until it asks, and FIFO then held the frames
    // to 60; hle/framepace.c framepace_120_ok offers 120 only where the screen has it)
    if (fps_mode_now() == 5) want = 120.0f;
    bool fg = false;
    {   // Frame generation on: room on the screen for the frames it makes - the chosen frame rate times its multiplier
        // (60 fps x 2: 120 Hz). Android leaves a game at 60 Hz unless asked, and then a 40-50 fps game left no refresh
        // between its frames, nothing was generated (ROG Phone 8, 165 Hz screen; lsfg_present.c's refresh cap). The
        // system picks the nearest mode the screen has.
        extern int vk_framegen_status(const char **why);
        int st = vk_framegen_status(NULL);  // (1 generating, 2 waiting, 3 no room; 0 off, -1 unavailable)
        if (st > 0) {
            int base = fps_mode_fps();  // (120 x 2 fits no phone screen: none generated, the menu says so)
            int mult = vk_nfg_on() ? 2 : g_settings.lsfg_mult < 2 ? 2 : g_settings.lsfg_mult > 4 ? 4 : g_settings.lsfg_mult;
            want = (float)(base * mult), fg = true;
        }
    }
    if (aw == asked_aw && want == asked) return;
    // (libnativewindow's, looked up, not linked. Android 12+: with the change strategy ALWAYS - the plain call changes
    // the refresh only when it's seamless, and 120 -> 90 Hz isn't on the POCO F7 Ultra: it stayed at 120)
    static int (*set_rate)(struct ANativeWindow *, float, int8_t);
    static int (*set_rate2)(struct ANativeWindow *, float, int8_t, int8_t);
    static bool looked;
    if (!looked) {
        looked = true;
        void *lib = dlopen("libnativewindow.so", RTLD_NOW);
        set_rate = lib ? (int (*)(struct ANativeWindow *, float, int8_t))dlsym(lib, "ANativeWindow_setFrameRate") : NULL;
        set_rate2 = lib ? (int (*)(struct ANativeWindow *, float, int8_t, int8_t))dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy") : NULL;
    }
    int8_t compat = want > 0 && !fg ? ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE  // (generated: at least that rate)
                                    : ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT;
    int r = set_rate2 ? set_rate2(aw, want, compat, 1 /* ANATIVEWINDOW_CHANGE_FRAME_RATE_ALWAYS */)
          : set_rate ? set_rate(aw, want, compat) : -1;
    if (want != asked) LOG("[vk] the window asks for %.0f fps content (%d)\n", want, r);
    asked_aw = aw, asked = want;
}

static bool android_surface_ready(void) {  // false: no window to draw into now
    struct ANativeWindow *aw = android_window();
    if (!aw) { surface_lost = true; return false; }
    android_frame_rate(aw);
    if (aw == surface_aw && !surface_lost && g_vk.swapchain && want_fifo120() != g_sc_fifo120) {
        LOG("[vk] Frame rate 120 %s: the swapchain made again (%s)\n", want_fifo120() ? "on" : "off",
            want_fifo120() ? "FIFO" : "the usual present mode");
        recreate_swapchain();
    }
    if (aw == surface_aw && !surface_lost) return true;
    WdMark wd_mark = vk_wd_enter(WD_R_SWAPCHAIN, 1);  // (freeze watchdog)
    vkDeviceWaitIdle(g_vk.dev);
    for (uint32_t i = 0; i < g_vk.sc_count; i++) vk_rp_forget_view(g_vk.sc_views[i]), vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
    prerot_release();
    g_vk.sc_count = 0;
    if (g_vk.swapchain) vkDestroySwapchainKHR(g_vk.dev, g_vk.swapchain, NULL);
    g_vk.swapchain = VK_NULL_HANDLE;
    vkDestroySurfaceKHR(g_vk.inst, g_vk.surface, NULL);
    android_create_surface(aw);
    surface_lost = false;
    LOG("[vk] window surface made again (the app came back from the background)\n");
    create_swapchain();
    vk_wd_leave(wd_mark);
    return g_vk.swapchain != VK_NULL_HANDLE;
}
#endif

// ================================================================== frames (start screen and game)
// Acquire semaphores rotate per frame in flight; a slot is reused once the submission that waited on it is done.
#define FRAMES 3
static VkSemaphore acquire_sem[FRAMES], done_sem[VK_MAX_SWAP_IMAGES];
static uint64_t slot_seq[FRAMES];
static int slot;

static VkSemaphore binary_semaphore(void) {
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

static void image_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = from, .newLayout = to, .image = img,
                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
}

typedef struct {
    uint32_t image;
    VkSemaphore acquired;
    bool ok;
#ifdef __ANDROID__
    BenchPresentStages stages;
#endif
} Frame;
static Frame cur_frame;
void vk_frame_end(const char *shot_path);

#ifdef __ANDROID__
static void late_flush(void);
#endif
// Acquire the next window image and begin rendering into it (cleared to `clear`). Returns false when there is
// nothing to draw into (minimised window).
static bool frame_begin_timed(const float clear[4], uint64_t render_start) {
    cur_frame.ok = false;
#ifdef __ANDROID__
    late_flush();
    BenchPresentStages *s = &cur_frame.stages;
    s->render = render_start;
#else
    (void)render_start;
#endif
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    if (!w || !h) return false;  // minimised
#ifdef __ANDROID__
    if (!android_surface_ready()) return false;
    int sw = w, sh = h;
    swap_size(&sw, &sh);  // (out_display / LARECOMP_SWAP_H: the window images' own size)
    static bool b_was;
    bool b_flip = false;
    if (swap_ab()) { bool b = swap_b_now(); b_flip = b != b_was; b_was = b; }
#else
    int sw = w, sh = h;
    bool b_flip = false;
#endif
    {
        int want_hdr_mode = settings_eff_hdr_mode();
        if (g_vk.swapchain && s_sc_built_want_mode >= 0 && want_hdr_mode != s_sc_built_want_mode) {
            recreate_swapchain();
        } else if (g_vk.swapchain && g_vk.hdr_active) {
            float pw = vk_hdr_resolve_paper_white(false);
            float peak = vk_hdr_effective_peak(pw, want_hdr_mode);
            float md_peak = vk_hdr_resolve_metadata_peak(pw, peak);
            if (fabsf(pw - g_vk.hdr_applied_paper_white) >= 0.5f || fabsf(peak - g_vk.hdr_applied_peak) >= 1.0f ||
                fabsf(md_peak - s_hdr_applied_md_peak) >= 5.0f) {
                float prev_pw = g_vk.hdr_applied_paper_white;
                vk_apply_hdr_metadata(pw, peak);
                if (fabsf(pw - prev_pw) >= 0.5f) vk_imgui_backend_refresh();
#ifdef __ANDROID__
                LOG("[vk-hdr] headroom update: pw=%.0f peak=%.0f md_peak=%.0f sdr_ratio=%.2f\n",
                    pw, peak, md_peak, plat_hdr_sdr_ratio());
#endif
            }
        }
    }
    if (!g_vk.swapchain || b_flip || (uint32_t)sw != g_vk.sc_extent.width || (uint32_t)sh != g_vk.sc_extent.height)
        recreate_swapchain();
    if (!g_vk.swapchain) return false;
    static int trace = -1;
    if (trace < 0) trace = getenv("LARECOMP_VK_TRACE") != NULL;
    if (trace) LOG("[vk] frame begin %dx%d (swapchain %ux%u)\n", w, h, g_vk.sc_extent.width, g_vk.sc_extent.height);
    slot = (slot + 1) % FRAMES;
    if (!acquire_sem[slot]) acquire_sem[slot] = binary_semaphore();
#ifdef __ANDROID__
    bool timing = vk_timing_trace_on();
    uint64_t trace_start = timing ? SDL_GetTicksNS() : 0;
    if (render_start) s->slot = plat_now_ns();
#endif
    vk_wait_seq(slot_seq[slot]);
#ifdef __ANDROID__
    if (render_start) s->slot_ready = plat_now_ns();
    if (timing) vk_timing_trace_wait(VK_TIMING_SLOT, SDL_GetTicksNS() - trace_start);
    trace_start = timing ? SDL_GetTicksNS() : 0;
#endif
    // At most a second for a window image: with no limit a compositor that kept every buffer held the game's frame there
    // until the app went to the background (the surface's loss ends the wait) - TOTK froze until another window came
    // in front and back (2026-10-25). Then the swapchain is made again, as that trip does; still none: no frame now.
    const uint64_t acquire_ns = 1000000000ull;
#ifdef __ANDROID__
    WdMark wd_mark = vk_wd_enter(WD_R_ACQUIRE, 0);  // (freeze watchdog)
    if (render_start) s->acquire = plat_now_ns();
#endif
    VkResult r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, acquire_ns, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image);
#ifdef __ANDROID__
    if (render_start) s->acquired = plat_now_ns();
    vk_wd_leave(wd_mark);
#endif
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
        static int nstuck;
        if (nstuck++ < 20) LOG("[vk] no window image within 1 s (%d): the swapchain made again\n", r);
        r = VK_ERROR_OUT_OF_DATE_KHR;
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate_swapchain();
        if (!g_vk.swapchain) return false;
#ifdef __ANDROID__
        s->render = 0;  // A retry would combine multiple acquires with swapchain reconstruction.
        wd_mark = vk_wd_enter(WD_R_ACQUIRE, 1);
#endif
        r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, acquire_ns, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image);
#ifdef __ANDROID__
        vk_wd_leave(wd_mark);
#endif
        if (r == VK_TIMEOUT || r == VK_NOT_READY) { LOG("[vk] still no window image: frame skipped\n"); return false; }
    }
#ifdef __ANDROID__
    if (timing) vk_timing_trace_wait(VK_TIMING_ACQUIRE, SDL_GetTicksNS() - trace_start);
    if (r == VK_ERROR_SURFACE_LOST_KHR) { surface_lost = true; return false; }  // (made again at the next frame)
#endif
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("[vk] acquire failed: %d\n", r); return false; }
    cur_frame.acquired = acquire_sem[slot];
    slot_seq[slot] = vk_pending_seq();
    VkCommandBuffer cb = vk_cmd();
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                    .clearValue.color.float32 = {clear[0], clear[1], clear[2], clear[3]}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (!vk_begin_rendering(cb, &ri, &g_vk.sc_format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT)) {
#ifdef __ANDROID__
        s->render = 0;
#endif
        cur_frame.ok = true;
        vk_frame_end(NULL);
        return false;
    }
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    cur_frame.ok = true;
    return true;
}

bool vk_frame_begin(const float clear[4]) {
    return frame_begin_timed(clear, 0);
}

// Passes of their own between vk_frame_begin and vk_frame_end (exec.c post passes): end the window image's
// rendering, and begin it again keeping what was drawn.
void vk_frame_suspend(void) {
    if (cur_frame.ok) vk_end_rendering(vk_cmd());
}
void vk_frame_resume(void) {
    if (!cur_frame.ok) return;
    VkCommandBuffer cb = vk_cmd();
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (!vk_begin_rendering(cb, &ri, &g_vk.sc_format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT)) return;
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
}

VkExtent2D vk_frame_extent(void) { return g_vk.sc_extent; }
void *vk_frame_cmd(void) { return (void *)vk_cmd(); }

static float fp16_to_f32(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1Fu;
    uint32_t m = h & 0x3FFu;
    uint32_t out;
    if (e == 0) {
        if (m == 0) out = s;
        else {
            e = 127 - 14;
            while ((m & 0x400u) == 0) { m <<= 1; e--; }
            m &= 0x3FFu;
            out = s | (e << 23) | (m << 13);
        }
    } else if (e == 31) {
        out = s | 0x7F800000u | (m << 13);
    } else {
        out = s | ((e + (127 - 15)) << 23) | (m << 13);
    }
    float f;
    memcpy(&f, &out, sizeof f);
    return f;
}

static void save_window_image(VkCommandBuffer cb, VkSpan *out) {
    uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
    uint64_t bpp = g_vk.sc_format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    *out = vk_readback((uint64_t)w * h * bpp);
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy rg = {.bufferOffset = out->off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->buf, 1, &rg);
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

#ifdef __ANDROID__
// (display_timing) Written by the render thread after each present, read by the game's thread (the pacer): a vsync
// (when the latest timed frame reached the screen), the vsync period, and the time from the game's hand-over of a
// frame to its queueBuffer (the median of the last 9: after a load the render thread's backlog runs to tens of ms,
// and an average of it kept moving for seconds after), ns. vs_fit: the latest frame reached the screen on the grid.
static uint64_t vs_anchor, vs_period, vs_delay;
static bool vs_fit;
static uint32_t present_id;
static uint64_t present_asked;  // when the game's thread handed over the frame being presented (vk_present_now)

static void vsync_update(uint64_t queued) {
    uint64_t asked = present_asked, d = asked && queued > asked ? queued - asked : 0;
    present_asked = 0;
    if (d && d < 100000000) {
        static uint64_t last_d[9];
        static unsigned n_d;
        last_d[n_d++ % 9] = d;
        uint64_t s[9];
        unsigned n = n_d < 9 ? n_d : 9;
        for (unsigned i = 0; i < n; i++) {  // (insertion sort: 9 at most)
            unsigned j = i;
            for (; j && s[j - 1] > last_d[i]; j--) s[j] = s[j - 1];
            s[j] = last_d[i];
        }
        __atomic_store_n(&vs_delay, s[n / 2], __ATOMIC_RELAXED);
    }
    uint64_t p = vs_period;
    if (present_id % 32 == 1 || !p || !vs_fit) {  // (about once a second: the panel's rate may change)
        VkRefreshCycleDurationGOOGLE rc;
        if (vkGetRefreshCycleDurationGOOGLE(g_vk.dev, g_vk.swapchain, &rc) == VK_SUCCESS)
            p = rc.refreshDuration >= 4000000 && rc.refreshDuration <= 50000000 ? rc.refreshDuration : 0;
        uint64_t was = vs_period;  // (the period is measured: it moves by microseconds)
        if (!p != !was || (p > was ? p - was : was - p) > was / 100) LOG("[pace] display vsync %.3f ms\n", p / 1e6);
        __atomic_store_n(&vs_period, p, __ATOMIC_RELAXED);
    }
    VkPastPresentationTimingGOOGLE past[8];
    uint32_t n = 8;
    if (vkGetPastPresentationTimingGOOGLE(g_vk.dev, g_vk.swapchain, &n, past) < 0) n = 0;  // (INCOMPLETE: the newest 8)
    if (g_benchmark) for (uint32_t i = 0; i < n; i++) bench_present_actual(past[i].presentID, past[i].actualPresentTime);
    uint64_t a = 0;
    for (uint32_t i = 0; i < n; i++) if (past[i].actualPresentTime > a) a = past[i].actualPresentTime;
    if (a <= vs_anchor) return;
    if (vs_anchor && p) {
        uint64_t r = (a - vs_anchor) % p;
        __atomic_store_n(&vs_fit, (r < p - r ? r : p - r) < p / 8, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&vs_anchor, a, __ATOMIC_RELAXED);
}

bool backend_vsync_offset(uint64_t t, uint64_t grid, int64_t *off, uint64_t *period) {
    uint64_t a = __atomic_load_n(&vs_anchor, __ATOMIC_RELAXED), p = __atomic_load_n(&vs_period, __ATOMIC_RELAXED);
    uint64_t d = __atomic_load_n(&vs_delay, __ATOMIC_RELAXED);
    // (no timings yet, or none for 2 s: the app in the background, a surface made again)
    if (!a || !p || !d || !__atomic_load_n(&vs_fit, __ATOMIC_RELAXED) || t < a || t - a > 2000000000ull) return false;
    // (60 Hz only, for now: at 120 Hz the half-vsync lead is 4 ms, and on a POCO F7 Ultra the frames shown 25 / 42 ms
    // rose from 2% to 10-12% with it, where at 60 Hz they fell from 6% to 0.2% - SurfaceFlinger's present times, 2026-11-03)
    if (p < 12000000ull) return false;
    uint64_t k = (grid + p / 2) / p, kp = k * p;
    if (!k || (grid > kp ? grid - kp : kp - grid) > p / 16) return false;
    uint64_t q = t + d;                                  // when it would reach queueBuffer
    int64_t lead = (int64_t)((p - (q - a) % p) % p);     // ... that long before the next vsync
    *off = lead - (int64_t)(p / 2);
    *period = p;
    return true;
}
#else
bool backend_vsync_offset(uint64_t t, uint64_t grid, int64_t *off, uint64_t *period) {
    (void)t, (void)grid, (void)off, (void)period;
    return false;
}
#endif

#ifdef __ANDROID__
// When the next present should reach the screen (CLOCK_MONOTONIC ns; 0: as soon as it can): frame generation's frames
// (lsfg/lsfg_present.c) and the game's frame after them, each held for its share of the game's frame. With display
// timing, the present's desired time; without, a wait before it. vk_frame_end takes it and sets it back to 0.
static uint64_t g_present_at;

// S2NFG's frame after the game's (extrapolation) is presented by a thread of its own, once the GPU is done with the
// game's and half the game's interval has passed. A present with a desired time ahead comes back only near that time on
// the POCO (Android 17): 11 ms of the render thread a frame, and a 60 fps scene ran at 48 (2026-12-21). So this thread
// sleeps, without the lock, and presents with no desired time.
// late.m is the queue's lock too (vk_queue_lock); the swapchain is used by one thread at a time, as the render thread
// presents what is still waiting (late_flush) before it touches it again.
static struct {
    pthread_mutex_t m;
    pthread_cond_t cv;
    bool started, on;
    uint32_t img;
    uint64_t hold, seq, n;  // hold: ns after the game's frame is done; seq: the game's frame; n: counts them
    uint64_t given, early;  // when it was handed over; how many the render thread had to present itself, with no gap
    VkResult r;             // the last one's, for the render thread
} late = {.m = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};
static uint64_t g_present_late;  // the next vk_frame_end's frame goes to it, this long after the game's
static uint64_t last_present_seq;

void vk_queue_lock(bool lock) { lock ? pthread_mutex_lock(&late.m) : pthread_mutex_unlock(&late.m); }

static void late_present(void) {  // (with late.m)
    VkPresentTimeGOOGLE when = {.presentID = ++present_id};
    VkPresentTimesInfoGOOGLE times = {.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, .swapchainCount = 1, .pTimes = &when};
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = display_timing ? &times : NULL, .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &done_sem[late.img], .swapchainCount = 1, .pSwapchains = &g_vk.swapchain, .pImageIndices = &late.img};
    late.r = vkQueuePresentKHR(g_vk.queue, &pi);
    late.on = false;
}

static void *late_main(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "s2nfg-present");
    vk_fp_thread("s2nfg-present");
    pthread_mutex_lock(&late.m);
    for (;;) {
        while (!late.on) pthread_cond_wait(&late.cv, &late.m);
        uint64_t n = late.n, seq = late.seq, hold = late.hold, given = late.given;
        bool mine = true, done = false;
        pthread_mutex_unlock(&late.m);
        while (mine && !(done = vk_seq_wait_helper(seq))) {
            plat_sleep_until_ns(plat_now_ns() + 1000000);  // (a lost device answers at once)
            pthread_mutex_lock(&late.m);
            mine = late.on && late.n == n;
            pthread_mutex_unlock(&late.m);
        }
        // No later than 2 ms before the game's next present is expected (hold is half the interval): where the GPU is the
        // slow one, the frame would always still be waiting then, and be shown for no time at all
        if (done) {
            uint64_t due = plat_now_ns() + hold, last = given + 2 * hold - 2000000;
            plat_sleep_until_ns(hold > 1000000 && last < due ? last : due);
        }
        pthread_mutex_lock(&late.m);
        if (late.on && late.n == n) late_present();
    }
    return NULL;
}

// (render thread) the generated frame still waiting, now: before the swapchain or present_asked is used again
static void late_flush(void) {
    if (!late.started) return;
    pthread_mutex_lock(&late.m);
    if (late.on) late.early++, late_present();
    VkResult r = late.r;
    late.r = VK_SUCCESS;
    pthread_mutex_unlock(&late.m);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) recreate_swapchain();
    else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost = true;
}

static bool late_give(uint32_t img, uint64_t hold) {
    if (!late.started) {
        pthread_t th;
        if (pthread_create(&th, NULL, late_main, NULL)) return false;
        pthread_detach(th);
        late.started = true;
    }
    pthread_mutex_lock(&late.m);
    late.img = img, late.hold = hold, late.seq = last_present_seq, late.given = plat_now_ns(), late.n++, late.on = true;
    if (late.n % 1800 == 0) LOG("[s2nfg] of the last 1800 generated frames, %llu had no time left before the game's next\n", (unsigned long long)late.early), late.early = 0;
    pthread_cond_signal(&late.cv);
    pthread_mutex_unlock(&late.m);
    return true;
}
#else
void vk_queue_lock(bool lock) { (void)lock; }
#endif

void vk_device_wait_idle_safe(void) {
    if (!g_vk.dev) return;
#ifdef __ANDROID__
    late_flush();
    WdMark wd_mark = vk_wd_enter(WD_R_SWAPCHAIN, 0);
#endif
    vk_queue_lock(true);
    vkDeviceWaitIdle(g_vk.dev);
    vk_queue_lock(false);
#ifdef __ANDROID__
    vk_wd_leave(wd_mark);
#endif
}

// End rendering into the window image and present it. shot_path: also save the window image as PNG.
void vk_frame_end(const char *shot_path) {
    if (!cur_frame.ok) return;
    if (shot_path && !swapchain_readback) {
        LOG("[vk] window screenshot skipped: unsupported surface readback\n");
        shot_path = NULL;
    }
    VkCommandBuffer cb = vk_cmd();
    vk_end_rendering(cb);
    VkSpan shot = {0};
    uint32_t shot_w = 0, shot_h = 0;
    VkFormat shot_fmt = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR shot_cs = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    uint8_t shot_hdr_kind = VK_HDR_SC_NONE;
    float shot_pw = 140.0f;
    if (shot_path) {
        shot_w = g_vk.sc_extent.width;
        shot_h = g_vk.sc_extent.height;
        shot_fmt = g_vk.sc_format;
        shot_cs = g_vk.sc_colorspace;
        shot_hdr_kind = g_vk.hdr_swapchain_kind;
        shot_pw = g_vk.hdr_applied_paper_white > 1.0f ? g_vk.hdr_applied_paper_white : 140.0f;
        save_window_image(cb, &shot);
    }
    uint32_t img = cur_frame.image;
#ifdef __ANDROID__
    if (prerot && img < prerot_n) {
        image_barrier(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        image_barrier(cb, prerot_img[img], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = prerot_view[img],
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, prerot_ext}, .layerCount = 1,
                              .colorAttachmentCount = 1, .pColorAttachments = &ca};
        vk_begin_rendering(cb, &ri, &g_vk.sc_format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT);
        VkViewport vp = {0, 0, (float)prerot_ext.width, (float)prerot_ext.height, 0, 1};
        VkRect2D sc = {{0, 0}, prerot_ext};
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        extern void vk_present_rotate(VkCommandBuffer cb, VkImageView src, int mode);
        vk_present_rotate(cb, g_vk.sc_views[img], prerot_mode);
        vk_end_rendering(cb);
        image_barrier(cb, prerot_img[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else
#endif
    image_barrier(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (!done_sem[img]) done_sem[img] = binary_semaphore();
    uint64_t seq = vk_pending_seq();
#ifdef __ANDROID__
    BenchPresentStages *s = cur_frame.stages.render ? &cur_frame.stages : NULL;
    if (s) s->submit = plat_now_ns();
#endif
    vk_submit_extra(cur_frame.acquired, done_sem[img], VK_NULL_HANDLE);
#ifdef __ANDROID__
    if (s) s->submitted = plat_now_ns();
    uint64_t hold = g_present_late;
    g_present_late = 0;
    if (hold && late_give(img, hold)) { cur_frame.ok = false; return; }
    last_present_seq = seq;
#endif
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done_sem[img],
                           .swapchainCount = 1, .pSwapchains = &g_vk.swapchain, .pImageIndices = &img};
#ifdef __ANDROID__
    uint64_t trace_start = vk_timing_trace_on() ? SDL_GetTicksNS() : 0;
    // (Android times only the presents that carry an id; desiredPresentTime 0: shown as soon as it can be, as before)
    VkPresentTimeGOOGLE when = {.presentID = ++present_id};
    VkPresentTimesInfoGOOGLE times = {.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, .swapchainCount = 1,
                                      .pTimes = &when};
    if (display_timing) pi.pNext = &times;
    if (g_present_at) {
        if (display_timing) when.desiredPresentTime = g_present_at;
        else if (g_present_at > plat_now_ns()) plat_sleep_until_ns(g_present_at);
        g_present_at = 0;
    }
    uint64_t queued = plat_now_ns();
#endif
#ifdef __ANDROID__
    WdMark wd_mark = vk_wd_enter(WD_R_QUEUE_PRESENT, present_id);  // (freeze watchdog)
#endif
    vk_queue_lock(true);
    VkResult r = vkQueuePresentKHR(g_vk.queue, &pi);
    vk_queue_lock(false);
#ifdef __ANDROID__
    if (s) {
        s->returned = plat_now_ns();
        s->present = queued;
    }
    vk_wd_leave(wd_mark);
    if (g_benchmark && display_timing && r >= 0)
        bench_present_queue_stages(when.presentID, present_asked, s);
    if (display_timing && r >= 0) vsync_update(queued);
    if (trace_start) vk_timing_trace_wait(VK_TIMING_PRESENT, SDL_GetTicksNS() - trace_start);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) recreate_swapchain();  // (SUBOPTIMAL: every frame of an unrotated swapchain)
    else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost = true;
#else
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) recreate_swapchain();
#endif
    cur_frame.ok = false;
    if (shot_path) {
        vk_wait_seq(seq);
        uint32_t w = shot_w, h = shot_h;
        uint64_t npix = (uint64_t)w * h;
        uint64_t bpp = shot_fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
        vk_readback_ready(npix * bpp);
        if (shot_hdr_kind != VK_HDR_SC_NONE) {
            uint8_t *rgba8 = malloc(npix * 4);
            if (rgba8) {
                float pw = shot_pw;
                float peak_nits = 0.0f;
                double sum_nits = 0.0;
                uint64_t gt_pw = 0;
                uint32_t hist[2001] = {0};
                bool bgr10 = shot_fmt == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
                for (uint64_t i = 0; i < npix; i++) {
                    float r709 = 0.0f, g709 = 0.0f, b709 = 0.0f, l_nits = 0.0f;
                    if (shot_fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
                        const uint16_t *p = (const uint16_t *)shot.ptr + i * 4;
#ifdef __ANDROID__
                        float sc_nits = pw;
#else
                        float sc_nits = 80.0f;
#endif
                        float r0 = fp16_to_f32(p[0]), g0 = fp16_to_f32(p[1]), b0 = fp16_to_f32(p[2]);
                        float rr = (!isfinite(r0) ? (isnan(r0) ? 0.0f : 65504.0f) : fmaxf(r0, 0.0f)) * sc_nits;
                        float gg = (!isfinite(g0) ? (isnan(g0) ? 0.0f : 65504.0f) : fmaxf(g0, 0.0f)) * sc_nits;
                        float bb = (!isfinite(b0) ? (isnan(b0) ? 0.0f : 65504.0f) : fmaxf(b0, 0.0f)) * sc_nits;
                        l_nits = 0.2126f * rr + 0.7152f * gg + 0.0722f * bb;
                        float m_nits = fmaxf(rr, fmaxf(gg, bb));
                        if (m_nits > l_nits) l_nits = 0.5f * (l_nits + m_nits);
                        r709 = rr / pw; g709 = gg / pw; b709 = bb / pw;
                    } else {
                        uint32_t v = ((const uint32_t *)shot.ptr)[i];
                        uint32_t c0 = v & 0x3FFu, c1 = (v >> 10) & 0x3FFu, c2 = (v >> 20) & 0x3FFu;
                        float r20 = vk_hdr_pq_eotf((float)(bgr10 ? c2 : c0) / 1023.0f) * 10000.0f;
                        float g20 = vk_hdr_pq_eotf((float)c1 / 1023.0f) * 10000.0f;
                        float b20 = vk_hdr_pq_eotf((float)(bgr10 ? c0 : c2) / 1023.0f) * 10000.0f;
                        l_nits = 0.2627f * r20 + 0.6780f * g20 + 0.0593f * b20;
                        float m_nits = fmaxf(r20, fmaxf(g20, b20));
                        if (m_nits > l_nits) l_nits = 0.5f * (l_nits + m_nits);
                        r709 = (1.6604910f * r20 - 0.5876411f * g20 - 0.0728499f * b20) / pw;
                        g709 = (-0.1245505f * r20 + 1.1328999f * g20 - 0.0083494f * b20) / pw;
                        b709 = (-0.0181508f * r20 - 0.1005789f * g20 + 1.1187297f * b20) / pw;
                    }
                    if (!isfinite(l_nits) || l_nits < 0.0f) l_nits = 0.0f;
                    if (l_nits > peak_nits) peak_nits = l_nits;
                    if (l_nits > pw * 1.05f) gt_pw++;
                    sum_nits += l_nits;
                    int bin = l_nits >= 2000.0f ? 2000 : (int)l_nits;
                    hist[bin]++;
                    float mx = fmaxf(r709, fmaxf(g709, b709));
                    if (mx > 0.8f) {
                        float scale = (0.8f + 0.2f * ((mx - 0.8f) / ((mx - 0.8f) + 1.0f))) / mx;
                        r709 *= scale; g709 *= scale; b709 *= scale;
                    }
                    rgba8[i * 4 + 0] = vk_hdr_linear_to_srgb_u8(r709);
                    rgba8[i * 4 + 1] = vk_hdr_linear_to_srgb_u8(g709);
                    rgba8[i * 4 + 2] = vk_hdr_linear_to_srgb_u8(b709);
                    rgba8[i * 4 + 3] = 255;
                }
                uint64_t target = (npix * 99) / 100, acc = 0;
                int p99_nits = 0;
                for (int b_i = 0; b_i <= 2000; b_i++) {
                    acc += hist[b_i];
                    if (acc >= target) { p99_nits = b_i; break; }
                }
                LOG("[hdr-shot] fmt=%d cs=%d peak_nits=%.1f p99_nits=%d mean_nits=%.1f pct_gt_pw=%.2f%%\n",
                    (int)shot_fmt, (int)shot_cs, peak_nits, p99_nits,
                    npix ? sum_nits / (double)npix : 0.0, npix ? 100.0 * (double)gt_pw / (double)npix : 0.0);
                vk_save_png(shot_path, rgba8, w, h);
                free(rgba8);
            }
        } else {
            uint8_t *px = shot.ptr;
            bool bgr = shot_fmt == VK_FORMAT_B8G8R8A8_UNORM || shot_fmt == VK_FORMAT_B8G8R8A8_SRGB;
            for (uint64_t i = 0; bgr && i < npix; i++) { uint8_t t = px[i * 4]; px[i * 4] = px[i * 4 + 2]; px[i * 4 + 2] = t; }
            for (uint64_t i = 0; i < npix; i++) px[i * 4 + 3] = 255;
            vk_save_png(shot_path, px, w, h);
        }
    }
}

void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
#ifdef __ANDROID__
    char abs[1024], cwd[768];  // (SDL on Android opens a relative path as an APK asset)
    if (path[0] != '/' && getcwd(cwd, sizeof cwd)) { snprintf(abs, sizeof abs, "%s/%s", cwd, path); path = abs; }
#endif
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    if (!s || !SDL_SavePNG(s, path)) LOG("[vk] saving %s failed: %s\n", path, SDL_GetError());
    else LOG("[vk] saved %s (%ux%u)\n", path, w, h);
    SDL_DestroySurface(s);
}

// ================================================================== game presentation (metal.m backend_present)
// Draws the game's image into the window with the widescreen crop, then the overlay menu.
extern void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]);
void renderer_submit(void);
void renderer_set_scale(float sx, float sy);
uint64_t renderer_present_count(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);

static uint64_t frames, total_frames, g_frame_counter;
#ifdef __ANDROID__
// LARECOMP_VK_ASYNC (vulkan/async.c): the game's threads count the presents they queued, the render thread the ones
// it ran - each side's "this frame" stays its own
static uint64_t g_game_frames;
bool vk_async_on(void);
bool vk_async_is_render_thread(void);
void vk_async_present(NvnTexture *t);
void vk_async_drain(void);
// (asked many times a draw, mostly by the render thread: its test first, from async.c's variables - the calls to
// vk_async_on and vk_async_is_render_thread were ~4% of the render thread, simpleperf 2026-10-31; a thread-local
// costs a dynamic TLS resolve per read in this dlopened library)
extern pthread_t g_vk_render_thread;
extern bool g_vk_render_started;
uint64_t renderer_present_count(void) {
    if (g_vk_render_started && pthread_equal(pthread_self(), g_vk_render_thread)) return total_frames;
    return vk_async_on() ? g_game_frames : total_frames;
}
#else
uint64_t renderer_present_count(void) { return total_frames; }
#endif
uint64_t vk_frame_counter(void) { return g_frame_counter; }
#ifdef __ANDROID__
// A generated frame's overlay is being drawn (frame generation, below; the present's thread alone asks): the
// performance overlay's 1% low counts the game's frames alone (ui/perf_overlay.mm)
static bool g_drawing_generated;
bool vk_present_generated(void) { return g_drawing_generated; }
// For the freeze watchdog (watchdog.c): the render thread's and the game's counts of presents, plain reads
uint64_t vk_wd_frames_done(void) { return __atomic_load_n(&total_frames, __ATOMIC_RELAXED); }
uint64_t vk_wd_frames_asked(void) { return __atomic_load_n(&g_game_frames, __ATOMIC_RELAXED); }
#endif
static float g_shot_crop[4] = {0, 0, 1, 1};
static double last_fps_time;
static NvnTexture *g_last_presented;

const float *vk_shot_crop(void) { return g_shot_crop; }

void backend_present(NvnTexture *t);
#ifdef __ANDROID__
// The game's half of a present: pacing, input, tests - on the game's thread (its frame: renderer_present_count)
static void present_game_half(void) {
    extern void vk_pace_frame(void);
    vk_pace_frame();  // (exec.c: the game's 30 fps mode when frames don't fit 60)
    extern void vk_gpu_floor_frame(uint64_t frame);  // (gpu_floor.c: the GPU clock floor's policy)
    vk_gpu_floor_frame(renderer_present_count());
    extern void input_frame(uint64_t frame);
    input_frame(renderer_present_count());
    static long slow_ms = -1;
    if (slow_ms < 0) slow_ms = getenv("LARECOMP_SLOW_FRAME_MS") ? atol(getenv("LARECOMP_SLOW_FRAME_MS")) : 0;
    static long slow_until = -1;  // LARECOMP_SLOW_FRAME_UNTIL=<frame>: the stall ends there (frame pacing recovery tests)
    if (slow_until < 0) slow_until = getenv("LARECOMP_SLOW_FRAME_UNTIL") ? atol(getenv("LARECOMP_SLOW_FRAME_UNTIL")) : 0;
    if (slow_ms > 0 && renderer_present_count() > 2600 && (!slow_until || (long)renderer_present_count() < slow_until)) SDL_Delay((Uint32)slow_ms);
    extern void fnprof_frame(uint64_t frame);
    fnprof_frame(renderer_present_count());
    extern void reboot_test_frame(uint64_t frame);  // runtime/main.c (LARECOMP_REBOOT_AT)
    reboot_test_frame(renderer_present_count());
}

void vk_present_now(NvnTexture *t, uint64_t asked);
void backend_present(NvnTexture *t) {
    if (!vk_async_on()) {
        uint64_t asked = plat_now_ns();
        if (g_benchmark) bench_handoff(asked);
        vk_present_now(t, asked);
        return;
    }
    g_game_frames++;
    vk_async_present(t);  // (the window's half, on the render thread: vk_present_now)
    present_game_half();
}
#endif
void backend_represent(void) {
    if (g_last_presented) backend_present(g_last_presented);
    else SDL_Delay(16);
}

#ifdef __ANDROID__
void vk_present_now(NvnTexture *t, uint64_t asked) {  // (the window's half of backend_present; asked: when the game's
    late_flush();                                       // thread handed it over)
    present_asked = asked;
    // Intermediate generated frames do not have a one-to-one mapping to game handoffs.
    uint64_t render_start = g_benchmark && display_timing && asked && !g_settings.lsfg && bench_present_stages_on()
                            ? plat_now_ns() : 0;
#else
void backend_present(NvnTexture *t) {
#endif
    g_last_presented = t;
    TexBackend *b = vk_tex(t, true);
    b->presented = true;
    vk_end_pass();
#ifdef __ANDROID__
    {
        extern void tex_check_kick(void);
        tex_check_kick();
    }
    vk_bc_shadows_resolve(NULL, NULL, NULL, 0);  // (BC textures drawn into: decoded, as before anything outside a pass)
#endif
    static const float black[4] = {0, 0, 0, 1};
#ifdef __ANDROID__
    // Frame generation (lsfg/lsfg_present.c, Video > Frame generation): the frames between the previous game frame and
    // this one, each presented as a frame of its own through the same upscaler and overlay - placed as the last game
    // frame was - and held for its share of the game's frame; the game's frame last, so the picture is a frame behind
    static struct { bool ok; float vx, vy, vw, vh, pv[8]; } fg_place;
    TexBackend *after = NULL;
    uint64_t after_hold = 0;
    {
        extern int vk_fg_frame(TexBackend *game, TexBackend **gen, uint64_t *hold_ns, uint64_t vsync_ns);
        TexBackend *gen[3];
        uint64_t hold = 0, vsync = __atomic_load_n(&vs_period, __ATOMIC_RELAXED);
        bool nfg = vk_nfg_on();  // (S2NFG, s2nfg.c)
        int ng = fg_place.ok ? vk_fg_frame(b, gen, &hold, vsync) : 0;  // (with S2NFG on: none, and LSFG's memory is freed)
        uint64_t nhold = 0;
        int nng = fg_place.ok ? vk_nfg_frame(b, gen, &nhold, vsync) : 0;  // (called when off too: it frees its images)
        if (nfg) ng = nng, hold = nhold;
        if (nfg && ng && vk_nfg_after()) after = gen[0], after_hold = hold, ng = 0;  // (extrapolated: shown after the game's)
        uint64_t base = plat_now_ns();
        for (int g = 0; g < ng; g++) {
            if (!vk_frame_begin(black)) { ng = g; break; }
            VkCommandBuffer cb = vk_cmd();
            vk_present_draw(cb, gen[g], fg_place.vx, fg_place.vy, fg_place.vw, fg_place.vh, fg_place.pv);
            g_drawing_generated = true;
            menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
            g_drawing_generated = false;
            g_present_at = g ? base + (uint64_t)g * hold : 0;
            vk_frame_end(NULL);
        }
        if (ng) g_present_at = base + (uint64_t)ng * hold;
    }
#endif
    uint64_t t0 = SDL_GetTicksNS();
#ifdef __ANDROID__
    bool have = frame_begin_timed(black, render_start);
#else
    bool have = vk_frame_begin(black);
#endif
    uint64_t nd = SDL_GetTicksNS() - t0;
    if (nd > 30000000) {
        static int warned;
        if (warned++ < 20) LOG("[vk] acquire blocked %llums\n", (unsigned long long)(nd / 1000000));
    }
    if (have) {
        double dw = g_vk.sc_extent.width, dh = g_vk.sc_extent.height;
        extern void widescreen_frame_end(uint64_t frame);
        widescreen_frame_end(total_frames);
        extern void widescreen_set_factor(float f);
        extern bool widescreen_allowed(void);
        // render scale + placement in the window: runtime/nvn/output_scale.c (Video tab "Internal resolution");
        // Dynamic goes by the frame time and, on Android, the GPU's busy time per frame (exec.c; elsewhere -1)
        OutScale os;
        extern double vk_frame_gpu_ms(void);
        extern void widescreen_set_shape(float f);  // (the window's: the game's cameras reshape from the start)
        static bool wt_init;
        static double wide_test;
        if (!wt_init) {
            wt_init = true;
            wide_test = getenv("LARECOMP_WIDE_TEST") ? atof(getenv("LARECOMP_WIDE_TEST")) : 0;
            if (!isfinite(wide_test) || wide_test <= 0 || wide_test > 16.0) wide_test = 0;
        }
        double eff_shape = wide_test > 0 ? wide_test : (dw > 0 && dh > 0 ? (dw / dh) / (16.0 / 9.0) : 1.0);
        bool reshape_shape = isfinite(eff_shape) &&
                             (eff_shape > 1.005 || (eff_shape < 0.995 && (wide_test > 0 ? eff_shape >= 9.0 / 16.0 : dw >= dh)));
        if (!reshape_shape) eff_shape = 1.0;
        widescreen_set_shape((float)eff_shape);
        {
            static double last_dw, last_dh;
            if (dw != last_dw || dh != last_dh)
                LOG("[widescreen] frame %llu: window %.0f x %.0f\n", (unsigned long long)total_frames, dw, dh);
            last_dw = dw, last_dh = dh;
        }
#ifdef __ANDROID__
        // (out_display / LARECOMP_SWAP_H: the game's sizes from the window's own, as without it - only where the image
        // goes is scaled into the smaller window images)
        int win_w = 0, win_h = 0;
        SDL_GetWindowSizeInPixels(window, &win_w, &win_h);
        double swap_k = win_h > 0 && dh < win_h ? dh / win_h : 1;
        output_scale(swap_k < 1 ? win_w : dw, swap_k < 1 ? win_h : dh, widescreen_allowed(), SDL_GetTicksNS() / 1e9,
                     vk_frame_gpu_ms(), &os);
        if (swap_k < 1) os.vx *= swap_k, os.vy *= swap_k, os.vw *= swap_k, os.vh *= swap_k;
#else
        output_scale(dw, dh, widescreen_allowed(), SDL_GetTicksNS() / 1e9, vk_frame_gpu_ms(), &os);
#endif
#ifdef __ANDROID__
        static int matrix_trace = -1;
        static uint64_t matrix_last;
        if (matrix_trace < 0) matrix_trace = getenv("LARECOMP_BENCHMARK_CONFIG") != NULL;
        if (matrix_trace) {
            uint64_t now = plat_now_ns();
            if (now - matrix_last >= 2000000000ull) {
                matrix_last = now;
                LOG("[matrix-scale] monotonic-ns %llu frame %llu res %d upscale %d aa %d aspect %d render %.0fx%.0f dynamic %.2f "
                    "scene %.0fx%.0f shadows %d framegen %d\n",
                    (unsigned long long)now, (unsigned long long)total_frames, g_settings.res_mode,
                    g_settings.upscaler, g_settings.antialias, g_settings.aspect,
                    os.sx * 1920.0, os.sy * 1080.0, output_scale_dynamic_factor(),
                    os.scene_sx * 1600.0, os.scene_sy * 900.0, g_settings.shadows, g_settings.lsfg);
            }
        }
#endif
        double sx = os.sx, sy = os.sy, vx = os.vx, vy = os.vy, vw = os.vw, vh = os.vh, shape = os.shape;
        // interiors / dungeons: their 16:9 centre, or the part inside a room wider than one screen
        extern void widescreen_present_crop(uint64_t, double, float *, double *, double *, double *, double *);
        float crop[4];  // uv origin and size
        widescreen_present_crop(total_frames, shape, crop, &vx, &vy, &vw, &vh);
        widescreen_set_factor((float)shape);
        renderer_set_scale((float)sx, (float)sy);
        renderer_set_scene_scale((float)os.scene_sx, (float)os.scene_sy);
        renderer_set_shadow_scale((float)settings_eff_shadow_scale());
        {
            float ssao_s = settings_eff_ssao_scale();
            if (ssao_s > 1.01f) {
                float max_hsx = (float)os.sx * 1920.0f / 800.0f;
                float max_hsy = (float)os.sy * 1080.0f / 450.0f;
                float hsx = fminf((float)os.scene_sx * ssao_s, max_hsx);
                float hsy = fminf((float)os.scene_sy * ssao_s, max_hsy);
                if (hsx > 16384.0f / 800.0f) hsx = 16384.0f / 800.0f;
                if (hsy > 16384.0f / 450.0f) hsy = 16384.0f / 450.0f;
                renderer_set_ssao_scale(hsx, hsy, hsx * 2.0f, hsy * 2.0f);
            } else {
                renderer_set_ssao_scale((float)os.scene_sx, (float)os.scene_sy, 1.0f, 1.0f);
            }
        }
        VkCommandBuffer cb = vk_cmd();
        float pv[8] = {renderer_origin_lower_left() ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
        memcpy(g_shot_crop, crop, sizeof crop);
#ifdef __ANDROID__
        fg_place.ok = true, fg_place.vx = (float)vx, fg_place.vy = (float)vy, fg_place.vw = (float)vw, fg_place.vh = (float)vh;
        memcpy(fg_place.pv, pv, sizeof pv);
#endif
        extern void vk_gp_note(VkCommandBuffer cb, const char *what);  // (LARECOMP_GPUPROF_AT: the present's own rows)
        vk_gp_note(cb, "present: the image into the window");
        vk_present_draw(cb, b, (float)vx, (float)vy, (float)vw, (float)vh, pv);
        vk_gp_note(cb, "present: menus and overlay");
        static long menu_at = -1;
        if (menu_at < 0) menu_at = getenv("LARECOMP_MENU_AT") ? atol(getenv("LARECOMP_MENU_AT")) : 0;
        if (menu_at && (long)total_frames + 1 == menu_at) { extern void menu_test_open(void); menu_test_open(); }
        menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
        static long win_shot = -1;
        if (win_shot < 0) win_shot = getenv("LARECOMP_WINDOW_SHOT") ? atol(getenv("LARECOMP_WINDOW_SHOT")) : 0;
        bool shot = win_shot && (long)total_frames + 1 == win_shot;
        vk_frame_end(shot ? "build/window.png" : NULL);
        if (shot && getenv("LARECOMP_EXIT_AFTER_SHOT")) { fflush(stderr); _exit(0); }
#ifdef __ANDROID__
        if (after) vk_nfg_record();  // (its GPU work, behind the game's frame)
        if (after && vk_frame_begin(black)) {  // S2NFG's frame, half the game's interval after the game's own
            cb = vk_cmd();
            vk_present_draw(cb, after, fg_place.vx, fg_place.vy, fg_place.vw, fg_place.vh, fg_place.pv);
            g_drawing_generated = true;
            menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
            g_drawing_generated = false;
            g_present_late = after_hold ? after_hold : 1;
            vk_frame_end(NULL);
        }
#endif
    } else {
        renderer_submit();
    }
    extern void vk_prof_frame(uint64_t frame, uint64_t present_ns);
    vk_prof_frame(total_frames, SDL_GetTicksNS() - t0);
    frames++;
    total_frames++;
    g_frame_counter++;
#ifdef __ANDROID__
    vk_timing_trace_frame(total_frames);
    if (!vk_async_on()) present_game_half();  // (same place as before; LARECOMP_VK_ASYNC: on the game's thread)
#else
    extern void vk_pace_frame(void);
    vk_pace_frame();  // (exec.c: the game's 30 fps mode when frames don't fit 60)
    extern void input_frame(uint64_t frame);
    input_frame(total_frames);
    static long slow_ms = -1;
    if (slow_ms < 0) slow_ms = getenv("LARECOMP_SLOW_FRAME_MS") ? atol(getenv("LARECOMP_SLOW_FRAME_MS")) : 0;
    static long slow_until = -1;  // LARECOMP_SLOW_FRAME_UNTIL=<frame>: the stall ends there (frame pacing recovery tests)
    if (slow_until < 0) slow_until = getenv("LARECOMP_SLOW_FRAME_UNTIL") ? atol(getenv("LARECOMP_SLOW_FRAME_UNTIL")) : 0;
    if (slow_ms > 0 && total_frames > 2600 && (!slow_until || (long)total_frames < slow_until)) SDL_Delay((Uint32)slow_ms);
    extern void fnprof_frame(uint64_t frame);
    fnprof_frame(total_frames);
    extern void reboot_test_frame(uint64_t frame);  // runtime/main.c (LARECOMP_REBOOT_AT)
    reboot_test_frame(total_frames);
#endif
    extern void vk_level_change_check(void);
    vk_level_change_check();
    extern void vk_dump_watch_frame(void);  // (exec.c: LARECOMP_WATCH_TEXADDR's texture on request)
    vk_dump_watch_frame();
    static long shot_every = -1;
    if (shot_every < 0) { const char *e = getenv("LARECOMP_SCREENSHOT_EVERY"); shot_every = e ? atol(e) : 0; }
    extern bool g_debug_frame;
    static long debug_at = -1;
    if (debug_at < 0) { const char *e = getenv("LARECOMP_DEBUG_FRAME"); debug_at = e ? atol(e) : 0; }
    extern volatile int g_debug_frame_request;
    if (g_debug_frame_request) { g_debug_frame_request = 0; debug_at = (long)total_frames + 1; }
    // LARECOMP_DEBUG_FRAMES=<n> (with LARECOMP_DEBUG_FRAME / F9): dump n consecutive frames (build/pass_<frame>_NNN.png)
    static long debug_n = -1;
    if (debug_n < 0) { const char *e = getenv("LARECOMP_DEBUG_FRAMES"); debug_n = e && atol(e) > 1 ? atol(e) : 1; }
    {   // (the debug frame that just ended: its LARECOMP_DEBUG_PICK points, exec.c)
        extern void vk_pick_report(void);
        if (g_debug_frame) vk_pick_report();
    }
    g_debug_frame = debug_at && total_frames >= (uint64_t)debug_at && total_frames < (uint64_t)debug_at + (uint64_t)debug_n;
    {   // LARECOMP_GPUPROF_AT=<frame>[,<frame>...]: GPU time per pass of those frames ("[gpuprof]" in the log)
        extern bool g_gpuprof_frame;
        extern void vk_gpuprof_report(void);
        if (g_gpuprof_frame) { g_gpuprof_frame = false; vk_gpuprof_report(); }
        const char *e = getenv("LARECOMP_GPUPROF_AT");
        for (const char *p = e; p && *p;) {
            long at = strtol(p, (char **)&p, 10);
            if (at == (long)total_frames) { g_gpuprof_frame = true; break; }
            if (*p == ',') p++; else break;
        }
    }
    if (g_debug_frame) LOG("===== debug frame %llu =====\n", (unsigned long long)total_frames);
    {   // LARECOMP_CAM_PROJ=<hex address> (a widescreen test): a sead::PerspectiveProjection there (1.8.2's main camera
        // was at 3df0c4598 on the Great Plateau save) gets the output's aspect and its matrices marked dirty, each frame
        static uint64_t cp = ~0ull;
        if (cp == ~0ull) cp = getenv("LARECOMP_CAM_PROJ") ? strtoull(getenv("LARECOMP_CAM_PROJ"), NULL, 16) : 0;
        extern bool widescreen_allowed(void);
        extern float widescreen_factor(void);
        if (cp >= HEAP_BASE && cp + 0xC0 <= HEAP_BASE + HEAP_MAX) {
            float *aspect = (float *)(uintptr_t)(cp + 0xB0), want = 16.0f / 9.0f * (widescreen_allowed() ? widescreen_factor() : 1.0f);
            if (*aspect > 1.0f && *aspect < 4.0f && *aspect != want) {
                *aspect = want;
                *(uint8_t *)(uintptr_t)(cp + 8) = 1, *(uint8_t *)(uintptr_t)(cp + 9) = 1;  // (mDirty, mDeviceDirty)
                static int n;
                if (n++ < 5) LOG("[widescreen] camera projection %llx: aspect %.4f\n", (unsigned long long)cp, want);
            }
        }
    }
    {   // LARECOMP_PEEK=<hex address>:<hex length>, LARECOMP_PEEK_EVERY=<frames>: guest memory in the log (diagnosis)
        static uint64_t pa = ~0ull, pl;
        static long pe;
        if (pa == ~0ull) {
            pa = 0;
            const char *e = getenv("LARECOMP_PEEK");
            if (e && sscanf(e, "%llx:%llx", (unsigned long long *)&pa, (unsigned long long *)&pl) != 2) pa = 0;
            pe = getenv("LARECOMP_PEEK_EVERY") ? atol(getenv("LARECOMP_PEEK_EVERY")) : 300;
            if (pe <= 0) pe = 300;
        }
        if (pa && total_frames % (unsigned long long)pe == 0 && pa >= GUEST_LO && pa + pl <= GUEST_HI)
            for (uint64_t k = 0; k < pl; k += 8)
                LOG("[peek] frame %llu %llx: %016llx\n", (unsigned long long)total_frames, (unsigned long long)(pa + k),
                    (unsigned long long)*(const uint64_t *)(uintptr_t)(pa + k));
    }
    {   // LARECOMP_FIND=<hex bytes>[:<frame>]: every address in the guest heap holding those bytes (once, default frame 1500)
        static uint8_t pat[64];
        static int plen = -1;
        static long at;
        if (plen < 0) {
            plen = 0;
            const char *e = getenv("LARECOMP_FIND");
            for (; e && e[0] && e[1] && e[0] != ':' && plen < 64; e += 2) { unsigned v; sscanf(e, "%2x", &v); pat[plen++] = (uint8_t)v; }
            at = e && *e == ':' ? atol(e + 1) : 1500;
        }
        if (plen && (long)total_frames == at) {
            // LARECOMP_FIND_WATCH=<back>[:<below hex>]: also a read / write watch (rt_range_watch, +-16 bytes) on each hit
            // that is 4-aligned once <back> bytes are taken off, below that address (the GPU's copies are higher up)
            extern void rt_range_watch(uint64_t lo, uint64_t hi);
            const char *fw = getenv("LARECOMP_FIND_WATCH");
            long back = fw ? atol(fw) : getenv("LARECOMP_FIND_BACK") ? atol(getenv("LARECOMP_FIND_BACK")) : -1;
            uint64_t below = fw && strchr(fw, ':') ? strtoull(strchr(fw, ':') + 1, NULL, 16) : ~0ull;
            int n = 0;
            const char *ff = getenv("LARECOMP_FIND_FROM");  // (=<hex address>: where to start, past earlier hits)
            const uint8_t *from = ff ? (const uint8_t *)(uintptr_t)strtoull(ff, NULL, 16) : (const uint8_t *)(uintptr_t)HEAP_BASE;
            for (const uint8_t *p = from, *end = (const uint8_t *)(uintptr_t)HEAP_BASE + HEAP_MAX - plen; p < end && n < 64;) {
                const uint8_t *q = (const uint8_t *)rt_memmem(p, (size_t)(end - p), pat, (size_t)plen);
                if (!q) break;
                uint64_t a = (uint64_t)(uintptr_t)q - (uint64_t)(back > 0 ? back : 0);
                if (getenv("LARECOMP_FIND_PEEK")) {  // =<hex back>: 8 qwords from the hit minus that (an object's header)
                    const uint64_t *w = (const uint64_t *)(uintptr_t)((uint64_t)(uintptr_t)q - strtoull(getenv("LARECOMP_FIND_PEEK"), NULL, 16));
                    LOG("[find] frame %llu: %llx  %llx %llx %llx %llx %llx %llx %llx %llx\n", (unsigned long long)total_frames,
                        (unsigned long long)(uintptr_t)q, (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2],
                        (unsigned long long)w[3], (unsigned long long)w[4], (unsigned long long)w[5], (unsigned long long)w[6],
                        (unsigned long long)w[7]);
                } else if (!(a & 3)) {  // (and the floats around it: a vector's other components)
                    const float *f = (const float *)(uintptr_t)a;
                    LOG("[find] frame %llu: %llx  %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
                        (unsigned long long)total_frames, (unsigned long long)(uintptr_t)q, f[-8], f[-7], f[-6], f[-5], f[-4], f[-3],
                        f[-2], f[-1], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8]);
                } else
                    LOG("[find] frame %llu: %llx\n", (unsigned long long)total_frames, (unsigned long long)(uintptr_t)q);
                // (16 bytes either side: vectors and matrix rows are loaded 16 bytes at a time, and a fault reports
                // where the access starts)
                if (fw && back >= 0 && !(a & 3) && a < below) rt_range_watch(a - 16, a + 16);
                n++;
                p = q + 1;
            }
            LOG("[find] %d hits\n", n);
        }
    }
    {   // LARECOMP_FIND_MTX=<x>,<y>,<z>,<tolerance>[,<frame>]: the row-major 3x4 matrices in the guest heap whose
        // translation (floats 3, 7, 11) is within that of the point, with a rotation part of unit-ish rows
        static int on = -1;
        static float mx, my, mz, tol;
        static long at;
        if (on < 0) {
            const char *e = getenv("LARECOMP_FIND_MTX");
            at = 1500;
            on = e && sscanf(e, "%f,%f,%f,%f,%ld", &mx, &my, &mz, &tol, &at) >= 4;
        }
        if (on && (long)total_frames == at) {
            int n = 0;
            const float *f = (const float *)(uintptr_t)HEAP_BASE, *end = f + HEAP_MAX / 4 - 12;
            for (; f < end && n < 200; f++) {
                if (!(fabsf(f[3] - mx) < tol) || !(fabsf(f[11] - mz) < tol) || !(fabsf(f[7] - my) < tol)) continue;
                float r0 = f[0] * f[0] + f[1] * f[1] + f[2] * f[2], r1 = f[4] * f[4] + f[5] * f[5] + f[6] * f[6];
                if (!(r0 > 0.25f && r0 < 4.0f && r1 > 0.25f && r1 < 4.0f)) continue;
                n++;
                LOG("[findmtx] %llx  %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f\n", (unsigned long long)(uintptr_t)f,
                    f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
            }
            LOG("[findmtx] %d hits\n", n);
        }
    }
    {   // LARECOMP_DUMP=<hex address>:<bytes>[:<frame>]: those guest bytes as floats and words, 16 bytes a line
        static uint64_t da = ~0ull, dn;
        static long at;
        if (da == ~0ull) {
            da = 0;
            const char *e = getenv("LARECOMP_DUMP");
            if (e) {
                char *q;
                da = strtoull(e, &q, 16);
                dn = *q == ':' ? strtoull(q + 1, &q, 0) : 256;
                at = *q == ':' ? atol(q + 1) : 1500;
            }
        }
        if (da && (long)total_frames == at && dn > 4096) {  // (large: raw, into build/dump.bin)
            FILE *df = fopen("build/dump.bin", "wb");
            if (df) { fwrite((const void *)(uintptr_t)da, 1, dn, df); fclose(df); }
            LOG("[dump] %llu bytes at %llx -> build/dump.bin (%s)\n", (unsigned long long)dn, (unsigned long long)da, df ? "ok" : "failed");
        } else if (da && (long)total_frames == at)
            for (uint64_t o = 0; o < dn; o += 16) {
                const float *f = (const float *)(uintptr_t)(da + o);
                const uint32_t *w = (const uint32_t *)f;
                LOG("[dump] %llx  %08x %08x %08x %08x  %.4f %.4f %.4f %.4f\n", (unsigned long long)(da + o), w[0], w[1], w[2], w[3],
                    f[0], f[1], f[2], f[3]);
            }
    }
    {   // LARECOMP_FIND_VEC=<x>,<y>,<z>,<tolerance>[,<frame>]: 3 consecutive floats in the guest heap near that vector
        // (the floats around each, up to 200)
        static int on = -1;
        static float vx, vy, vz, tol;
        static long at;
        if (on < 0) {
            const char *e = getenv("LARECOMP_FIND_VEC");
            at = 1500;
            on = e && sscanf(e, "%f,%f,%f,%f,%ld", &vx, &vy, &vz, &tol, &at) >= 4;
        }
        if (on && (long)total_frames == at) {
            int n = 0;
            const float *f = (const float *)(uintptr_t)HEAP_BASE + 8, *end = f + HEAP_MAX / 4 - 24;
            if (getenv("LARECOMP_FIND_FROM")) f = (const float *)(uintptr_t)(strtoull(getenv("LARECOMP_FIND_FROM"), NULL, 16) & ~3ull);
            for (; f < end && n < 200; f++) {
                if (!(fabsf(f[1] - vy) < tol) || !(fabsf(f[0] - vx) < tol) || !(fabsf(f[2] - vz) < tol)) continue;
                if (f[0] == 0 && f[2] == 0 && vx == 0 && vz == 0 && f[1] == 0) continue;
                if (getenv("LARECOMP_FIND_VEC_QS")) {  // (=1: only a pose transform: then a unit quaternion and scale 1)
                    if ((uintptr_t)f & 15) continue;
                    float q = f[4] * f[4] + f[5] * f[5] + f[6] * f[6] + f[7] * f[7];
                    if (!(fabsf(q - 1) < 0.01f && fabsf(f[8] - 1) < 0.01f && fabsf(f[9] - 1) < 0.01f && fabsf(f[10] - 1) < 0.01f)) continue;
                }
                // (=1: exactly (0, y, 0, 0), a vertical offset alone)
                if (getenv("LARECOMP_FIND_VEC_Y") && !(f[0] == 0 && f[2] == 0 && f[3] == 0 && f[-1] == 0)) continue;
                if (n < 8 && getenv("LARECOMP_FIND_VEC_WATCH")) {  // (=1: and a read / write watch on the first 8)
                    extern void rt_range_watch(uint64_t lo, uint64_t hi);
                    rt_range_watch((uint64_t)(uintptr_t)f, (uint64_t)(uintptr_t)f + 12);
                }
                n++;
                LOG("[findvec] %llx  %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
                    (unsigned long long)(uintptr_t)f, f[-8], f[-7], f[-6], f[-5], f[-4], f[-3], f[-2], f[-1], f[0], f[1], f[2], f[3], f[4],
                    f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
            }
            LOG("[findvec] %d hits\n", n);
        }
    }
    {   // LARECOMP_HEAPTREE=<hex sead::Heap address>[:<frame>]: that heap and its children (name, size), recursively
        // (BOTW's layout: name +0x28, size +0x40, children list head +0x50 (count +0x60), a child's node at +0x68)
        static uint64_t root = ~0ull;
        static long at;
        if (root == ~0ull) {
            root = 0;
            const char *e = getenv("LARECOMP_HEAPTREE");
            if (e) { root = strtoull(e, (char **)&e, 16); at = *e == ':' ? atol(e + 1) : 1500; }
        }
        if (root && (long)total_frames == at) {
            for (int up = 0; up < 16; up++) {  // (from the topmost parent: +0x48)
                uint64_t p = *(const uint64_t *)(uintptr_t)(root + 0x48);
                if (p < GUEST_LO || p + 0x80 > GUEST_HI) break;
                root = p;
            }
            struct { uint64_t h; int d; } stack[256];
            int sp = 0;
            stack[sp++].h = root, stack[0].d = 0;
            #define GOK(a) ((a) >= GUEST_LO && (a) + 0x80 <= GUEST_HI)
            while (sp > 0) {
                uint64_t h = stack[--sp].h;
                int d = stack[sp].d;
                if (!GOK(h)) continue;
                uint64_t name = *(const uint64_t *)(uintptr_t)(h + 0x28), size = *(const uint64_t *)(uintptr_t)(h + 0x40);
                uint32_t nch = *(const uint32_t *)(uintptr_t)(h + 0x60);
                char nm[64] = "?";
                if (GOK(name) || (name >= 0x100000000ull && name < 0x110000000ull)) snprintf(nm, sizeof nm, "%s", (const char *)(uintptr_t)name);
                if (size < 0x100000 && d > 2) continue;  // (small ones below the top levels: not listed, nor their children)
                LOG("[heap] %*s%s @%llx size %#llx (%.1f MB) children %u\n", d * 2, "", nm, (unsigned long long)h,
                    (unsigned long long)size, size / 1048576.0, nch);
                uint64_t head = h + 0x50, node = *(const uint64_t *)(uintptr_t)(head + 8);
                for (uint32_t k = 0; k < nch && k < 64 && node != head && GOK(node) && sp < 255 && d < 6; k++) {
                    stack[sp].h = node - 0x68, stack[sp].d = d + 1, sp++;
                    node = *(const uint64_t *)(uintptr_t)(node + 8);
                }
            }
            #undef GOK
        }
    }
    {   // LARECOMP_SHOT_AT=<frame>,<frame>,... (or +; ascending): the game image at those frames -> build/frames/frame_N.png
        static const char *next;
        static int init;
        if (!init) { init = 1; next = getenv("LARECOMP_SHOT_AT"); if (next) mkdir("build/frames", 0755); }
        while (next && *next) {
            long at = strtol(next, (char **)&next, 10);
            if ((long)total_frames < at) { while (next > getenv("LARECOMP_SHOT_AT") && next[-1] != ',' && next[-1] != '+') next--; break; }
            if ((long)total_frames == at) {
                char path[256];
                snprintf(path, sizeof path, "build/frames/frame_%05llu.png", (unsigned long long)total_frames);
                renderer_save_texture_tex(b, path);
            }
            if (*next == ',' || *next == '+') next++;  // ('+' too: the Android launcher splits its variables at ',')
        }
    }
    static long shot_from = -1;
    if (shot_from < 0) { const char *e = getenv("LARECOMP_SCREENSHOT_FROM"); shot_from = e ? atol(e) : 0; }
    if (shot_every && total_frames % shot_every == 0 && (long)total_frames >= shot_from) {
        char path[256];
        if (shot_from) mkdir("build/frames", 0755);
        snprintf(path, sizeof path, shot_from ? "build/frames/frame_%05llu.png" : "build/frame_%05llu.png",
                 (unsigned long long)total_frames);
        renderer_save_texture_tex(b, path);
        // a series (SCREENSHOT_FROM) runs on until LARECOMP_WINDOW_SHOT exits
        if (getenv("LARECOMP_EXIT_AFTER_SHOT") && !shot_from) { fflush(stderr); _exit(0); }
    }
    double now = SDL_GetTicks() / 1000.0;
    static double fps_iv = -1, prev_present, max_gap;
    if (fps_iv < 0) fps_iv = getenv("LARECOMP_FPS_INTERVAL") ? atof(getenv("LARECOMP_FPS_INTERVAL")) : 2.0;
    if (prev_present > 0 && now - prev_present > max_gap) max_gap = now - prev_present;
    prev_present = now;
    if (now - last_fps_time >= fps_iv) {
        extern const char *game_level_name(void);
        if (last_fps_time > 0)
            LOG("[vk] t=%.1f frame %llu %.1f fps max %.0fms level %s (%s)\n", now, (unsigned long long)total_frames,
                frames / (now - last_fps_time), max_gap * 1000.0, game_level_name(), renderer_stats());
        max_gap = 0;
        frames = 0;
        last_fps_time = now;
    }
}

// ================================================================== UI thread
void vk_exec_init(void);
void vk_shaders_init(void);

// exit() from any thread: let the GPU finish, keep the pipeline cache, then end the process without the DLL
// teardown (driver / validation-layer threads can stall it for minutes while the game's threads still run).
static void quick_exit_handler(void) {
    static int trace = -1;
    if (trace < 0) trace = getenv("LARECOMP_VK_TRACE") != NULL;
    if (g_vk.dev) {
        vk_shader_build_report("exit");
#ifndef __ANDROID__
        if (trace) LOG("[vk] exit: waiting for the GPU\n");
        vkDeviceWaitIdle(g_vk.dev);
#endif
        if (trace) LOG("[vk] exit: saving the pipeline cache\n");
        vk_pipeline_cache_save();
    }
    if (trace) LOG("[vk] exit: terminating\n");
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32) || defined(__linux__)
    plat_terminate();
#endif
}

#ifdef __ANDROID__
// Driver compatibility's Automatic (settings.h gpu_heap / inplace_reads / turnip_lrz, from LASRecompAndroid): the
// fastest paths on the Adreno 8xx GPUs they were made on, the compatible ones elsewhere (an Adreno 750 drew LAS's text
// and colors wrong with them). name: Vulkan's "Adreno (TM) 830v1" or the kernel's "Adreno830v2".
bool vk_adreno_8xx(const char *name) {
    const char *a = name ? strstr(name, "Adreno") : NULL;
    if (!a) return false;
    while (*a && (*a < '0' || *a > '9')) a++;
    int n = atoi(a);
    return n >= 800 && n < 900;
}
// An Adreno 7xx (the present mode's Automatic: present_mode, #367)
bool vk_adreno_7xx(const char *name) {
    const char *a = name ? strstr(name, "Adreno") : NULL;
    if (!a) return false;
    while (*a && (*a < '0' || *a > '9')) a++;
    int n = atoi(a);
    return n >= 700 && n < 800;
}
// A Turnip path's setting (-1 Automatic, 1 on, 0 off) for this GPU
bool vk_turnip_path_on(int setting) { return setting < 0 ? vk_adreno_8xx(g_vk.props.deviceName) : setting != 0; }
// gpu_heap's: Automatic is on wherever Turnip can place the heap. Off on a Turnip Adreno 7xx (an Adreno 732, which
// Turnip names "Adreno (TM) 735": PR #103), the game's text glyphs (a buffer ~2.7 GB into the 3 GB heap, past Turnip's
// 128 MB storage range) read as zeros - every menu, dialogue and item name blank. Only the heap: 0.2.5 widened
// vk_turnip_path_on itself, and with it the in-place target reads it also gates, checked on the Adreno 830 only - the
// likely cause of the terrain striped on an Adreno 750 (issue #129: BOTW's terrain decals read the targets they write).
// Automatic on an Adreno 6xx: only with more than 8 GB of RAM. The placed heap (~3.1 GB for BOTW, committed at once)
// left an 8 GB OnePlus 7 Pro (Adreno 640, 7.3 GB visible, RAM saving on) without device memory for the driver: after
// 8-28 minutes vkCreateGraphicsPipelines failed with VK_ERROR_OUT_OF_DEVICE_MEMORY and the game crashed soon after;
// with CPU copies, 2 hours without a crash, text and all, and 13-16 fps instead of 10-14 (#520). Not the 7xx (their
// text, above, untried with copies since). On stays on by hand.
static int adreno_number(const char *name) {
    const char *a = name ? strstr(name, "Adreno") : NULL;
    if (!a) return 0;
    while (*a && (*a < '0' || *a > '9')) a++;
    return atoi(a);
}
bool vk_turnip_heap_ram_off(void) {  // (also the start screen's note under the setting)
    int n = adreno_number(g_vk.props.deviceName);
    if (n < 600 || n >= 700) return false;
    extern bool vk_low_ram_auto(long *total_mb);
    long total_mb = 0;
    vk_low_ram_auto(&total_mb);
    return total_mb && total_mb < 9 * 1024;  // (8 GB phones report ~7.3-7.7 GB, 12 GB ones ~11)
}
bool vk_turnip_heap_on(int setting) {
    if (setting >= 0 || vk_adreno_8xx(g_vk.props.deviceName)) return vk_turnip_path_on(setting);
    if (vk_turnip_heap_ram_off()) return false;
    return g_vk.map_placed && vk_driver_is_turnip();
}
static bool g_lrz_at_start = true;
bool vk_lrz_at_start(void) { return g_lrz_at_start; }  // (the start screen: a change needs a restart)
static bool g_dyn_render_supported, g_dyn_render_auto = true, g_dyn_render_at_start;
static void vk_dyn_render_note_start(bool supported, bool auto_on, bool active) {
    g_dyn_render_supported = supported;
    g_dyn_render_auto = auto_on;
    g_dyn_render_at_start = active;
}
bool vk_dyn_render_supported(void) { return g_dyn_render_supported; }
bool vk_dyn_render_auto(void) { return g_dyn_render_auto; }
bool vk_dyn_render_at_start(void) { return g_dyn_render_at_start; }
static char g_driver_env_at_start[256];  // (the same for the driver's switches, g_settings.driver_env)
const char *vk_driver_env_at_start(void) { return g_driver_env_at_start; }
const char *vk_gpu_name(void) { return g_vk.props.deviceName; }
#endif

#ifdef __ANDROID__
// The app to the background and back (SDL sends these from its event pump on this thread, as the activity pauses and
// resumes, before it blocks: a watch sees them even then): the game stops at its next present meanwhile
// (nvn/objects.c nvn_background)
void nvn_background(bool on);
// (the times the app went to the background and came back: ui/perf_overlay.mm starts its 1% low over after each -
// even with LARECOMP_BG_PAUSE=0, which keeps nvn_background from stopping the game. Counted on the way back too,
// before the game goes on, so the time away is never one of its frames)
static _Atomic unsigned g_background_count;
unsigned vk_background_count(void) { return g_background_count; }
static bool SDLCALL background_watch(void *user, SDL_Event *e) {
    (void)user;
    if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) { g_background_count++; nvn_background(true); audio_on_background(true); }
    else if (e->type == SDL_EVENT_WILL_ENTER_FOREGROUND) { g_background_count++; nvn_background(false); audio_on_background(false); }
    else if (e->type == SDL_EVENT_AUDIO_DEVICE_REMOVED) audio_on_device_removed();
    return true;
}
#endif

void ui_window_init(void) {
    if (window) return;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");  // (the back button opens the menu: ui/touch_controls.mm)
    SDL_AddEventWatch(background_watch, NULL);
#endif
    settings_load();
#ifdef __ANDROID__
    {   // Driver compatibility (the start screen's Settings > Prelaunch): applied before the driver loads
        extern void android_log_file(bool on);
        android_log_file(g_settings.log_file);
        {   // The driver's own switches from the settings (#227: Samsung phones under Turnip want
            // FD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1): NAME=value pairs separated by spaces, each up to the next space;
            // a TU_DEBUG given there wins over LRZ's below
            char buf[sizeof g_settings.driver_env], *save = NULL;
            snprintf(buf, sizeof buf, "%s", g_settings.driver_env);
            snprintf(g_driver_env_at_start, sizeof g_driver_env_at_start, "%s", g_settings.driver_env);
            for (char *p = strtok_r(buf, " \t;", &save); p; p = strtok_r(NULL, " \t;", &save)) {
                char *eq = strchr(p, '=');
                if (!eq || eq == p) continue;
                *eq = 0;
                setenv(p, eq + 1, 1);
                LOG("[vk] driver setting from the settings: %s=%s\n", p, eq + 1);
            }
        }
        // Turnip reads TU_DEBUG once, when it starts: low-resolution Z off (it can drop draws on some Adreno GPUs).
        // Automatic needs the GPU before Vulkan names it: the kernel's (the GPU driver reads it from the app too), else
        // the last start's; unknown: on.
        int lrz = g_settings.turnip_lrz;
        char model[64] = "";
        {
            FILE *f = fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
            if (f) {
                if (!fgets(model, sizeof model, f)) model[0] = 0;
                fclose(f);
                model[strcspn(model, "\r\n")] = 0;
            }
            if (!model[0]) snprintf(model, sizeof model, "%s", g_settings.gpu_model);
        }
        // The Adreno 740 on One UI 9 uses the newer Qualcomm UBWC flag layout when Android composites
        // the game with another layer. Match that layout in Turnip before creating the Vulkan device.
        const char *custom_driver = getenv("LARECOMP_VK_DRIVER");
        char one_ui[PROP_VALUE_MAX];
        if (custom_driver && *custom_driver && !getenv("FD_DEV_FEATURES") && adreno_number(model) == 740 &&
            __system_property_get("ro.build.version.oneui", one_ui) > 0 && atoi(one_ui) >= 90000) {
            if (!setenv("FD_DEV_FEATURES", "enable_tp_ubwc_flag_hint=1", 0))
                LOG("[vk] Adreno 740 on One UI %s: enabling the Turnip UBWC flag hint for Android overlays\n", one_ui);
        }
        if (lrz < 0) lrz = !model[0] || vk_adreno_8xx(model);
        {   // #32: on the Adreno 840 and up (Mesa's a8xx, the Turnip Gen8 drivers from V30), shadowed ground turns red -
            // ir3 moving a shader's uniform buffer into its constants reads a draw's constants stale. With that off: no
            // tint and the same ~40 fps (a Z Fold 8). An IR3_SHADER_DEBUG from the driver variables wins.
            const char *a = strstr(model, "Adreno");
            int n = 0;
            if (a) {
                while (*a && (*a < '0' || *a > '9')) a++;
                n = atoi(a);
            }
            if (n >= 840 && n < 900 && !getenv("IR3_SHADER_DEBUG")) {
                setenv("IR3_SHADER_DEBUG", "nouboopt", 1);
                LOG("[vk] %s: IR3_SHADER_DEBUG=nouboopt (shadows drawn red, #32)\n", model);
            }
        }
        g_lrz_at_start = lrz != 0;
        if (!lrz && !getenv("TU_DEBUG")) setenv("TU_DEBUG", "nolrz", 1);
        LOG("[vk] Turnip LRZ %s (%s%s)%s%s\n", lrz ? "on" : "off", g_settings.turnip_lrz < 0 ? "automatic: " : "settings",
            g_settings.turnip_lrz < 0 ? (model[0] ? model : "GPU unknown") : "", getenv("TU_DEBUG") ? ", TU_DEBUG=" : "",
            getenv("TU_DEBUG") ? getenv("TU_DEBUG") : "");
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) FATAL("SDL_Init: %s\n", SDL_GetError());
    int win_w = 1280, win_h = 720;
    if (getenv("LARECOMP_WINDOW")) sscanf(getenv("LARECOMP_WINDOW"), "%dx%d", &win_w, &win_h);
    SDL_WindowFlags wflags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __ANDROID__
    wflags |= SDL_WINDOW_FULLSCREEN;  // (immersive: no system bars)
#endif
    if (getenv("LARECOMP_HIDDEN")) wflags |= SDL_WINDOW_HIDDEN;
    {   // scripted test runs (user input ignored: runtime/hle/input.c input_user_blocked) open without taking the
        // keyboard focus from whatever the player is doing
        const char *v = getenv("LARECOMP_NO_USER_INPUT");
        bool scripted = v ? atoi(v) != 0 : (getenv("LARECOMP_INPUT") || getenv("LARECOMP_DOORJUMP_TEST") || getenv("LARECOMP_PLACE") ||
                                            getenv("LARECOMP_HOST_INPUT") || getenv("LARECOMP_BIND_TEST"));
        if (scripted) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    }
    window = SDL_CreateWindow("BOTWRecompAndroid", win_w, win_h, wflags);
#ifdef __ANDROID__
    // opened with the screen locked / off: no surface to make the window on yet - it comes once the activity shows.
    // SDL_PumpEvents sleeps while the app is paused, so the 5 s count only time in the foreground: a window that fails
    // for another reason still shows the error below (LAS Recomp for Android 83d1679, d751651)
    for (int tries = 0; !window && tries < 20 * 5; tries++) {
        if (tries == 0) LOG("[vk] waiting for the Android window (%s)\n", SDL_GetError());
        SDL_PumpEvents();
        SDL_Delay(50);
        window = SDL_CreateWindow("BOTWRecompAndroid", win_w, win_h, wflags);
    }
#endif
    if (!window) FATAL("SDL_CreateWindow: %s\n", SDL_GetError());
    rt_window_icon(window);
    // the Fullscreen setting applies from the start screen on (not only once the game runs); test windows stay windows
#ifdef __ANDROID__
    SDL_SetWindowFullscreen(window, true);  // (always: the whole screen, system bars hidden)
#else
    if (g_settings.fullscreen && !getenv("LARECOMP_WINDOW") && !getenv("LARECOMP_HIDDEN")) SDL_SetWindowFullscreen(window, true);
#endif
    create_instance();
#ifdef __ANDROID__
    {   // (through the driver volk loaded: SDL would use the system loader's)
        struct ANativeWindow *aw = android_window();
        // (opened with the screen locked: the surface went away after the window was made - it comes back once the
        // activity shows)
        for (int tries = 0; !aw && tries < 20 * 5; tries++) {  // (5 s in the foreground, as above)
            if (tries == 0) LOG("[vk] waiting for the Android window (the screen is locked or off)\n");
            SDL_PumpEvents();
            SDL_Delay(50);
            aw = android_window();
        }
        if (!aw) FATAL("no Android window\n");
        android_create_surface(aw);
    }
#else
    if (!SDL_Vulkan_CreateSurface(window, g_vk.inst, NULL, &g_vk.surface)) FATAL("SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
#endif
    pick_device();
    create_device();
#ifdef __ANDROID__
    if (strcmp(g_settings.gpu_model, g_vk.props.deviceName)) {  // (for turnip_lrz's Automatic at the next start)
        snprintf(g_settings.gpu_model, sizeof g_settings.gpu_model, "%s", g_vk.props.deviceName);
        settings_save();
    }
#endif
    create_swapchain();
    vk_exec_init();
    vk_shaders_init();
#ifdef __ANDROID__
    vk_watchdog_start();  // (watchdog.c: says where the game stops, if it does - issue #401)
#endif
    atexit(quick_exit_handler);
}

SDL_Window *ui_window(void) { return window; }

#ifdef __ANDROID__
// For the performance overlay (ui/perf_overlay.mm): the GPU and its driver, short ("Adreno (TM) 830 - Turnip").
const char *vk_gpu_desc(void) {
    static char s[160];
    if (s[0] || !g_vk.phys) return s;
    VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
    const char *drv = strstr(d.driverName, "turnip") ? "Turnip" : strstr(d.driverName, "Qualcomm") ? "Qualcomm" : d.driverName;
    snprintf(s, sizeof s, "%s - %s", p.properties.deviceName, drv);
    return s;
}

// For the performance overlay: a driver the user chose (files/drivers), not the system's, as its badge says it
// ("TURNIP", "PANVK", "RADV"...; "" with the system driver), and *full as the detailed view's line says it ("Turnip
// (Mesa)"). A Qualcomm or Arm build loaded the same way reads ADRENO / MALI; another, its driverName's first word.
const char *vk_driver_badge(const char **full) {
    static char b[16], f[48];
    static bool done;
    if (!done && g_vk.phys) {
        done = true;
        if (vk_driver_custom()) {
            VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
            VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
            static const struct { VkDriverId id; const char *badge, *full; } known[] = {
                {VK_DRIVER_ID_MESA_TURNIP, "TURNIP", "Turnip (Mesa)"},
                {VK_DRIVER_ID_MESA_PANVK, "PANVK", "PanVK (Mesa)"},
                {VK_DRIVER_ID_MESA_RADV, "RADV", "RADV (Mesa)"},
                {VK_DRIVER_ID_MESA_NVK, "NVK", "NVK (Mesa)"},
                {VK_DRIVER_ID_MESA_V3DV, "V3DV", "V3DV (Mesa)"},
                {VK_DRIVER_ID_MESA_VENUS, "VENUS", "Venus (Mesa)"},
                {VK_DRIVER_ID_MESA_LLVMPIPE, "LAVAPIPE", "Lavapipe (Mesa)"},
                {VK_DRIVER_ID_QUALCOMM_PROPRIETARY, "ADRENO", "Qualcomm (custom)"},
                {VK_DRIVER_ID_ARM_PROPRIETARY, "MALI", "Arm (custom)"},
            };
            for (size_t i = 0; i < sizeof known / sizeof *known && !b[0]; i++)
                if (d.driverID == known[i].id) {
                    snprintf(b, sizeof b, "%s", known[i].badge);
                    snprintf(f, sizeof f, "%s", known[i].full);
                }
            if (!b[0]) {  // (another: its name's first word, "panfrost..." -> PANFROST)
                int n = 0;
                for (const char *c = d.driverName; *c && *c != ' ' && n < 10; c++)
                    if (isalnum((unsigned char)*c)) b[n++] = (char)toupper((unsigned char)*c);
                b[n] = 0;
                if (!n) strcpy(b, "CUSTOM");
                snprintf(f, sizeof f, "%.40s (custom)", d.driverName[0] ? d.driverName : "driver");
            }
        }
    }
    if (full) *full = f;
    return b;
}

// The driver as it names itself, for the start screen's Vulkan driver section ("turnip Mesa driver - Mesa 26.3.0-devel
// (git-a995eaeda4)"; Qualcomm's: its build and date): which build runs, whatever its package was called
const char *vk_driver_desc(void) {
    static char s[240];
    if (s[0] || !g_vk.phys) return s;
    VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
    snprintf(s, sizeof s, "%s%s%s", d.driverName, d.driverName[0] && d.driverInfo[0] ? " - " : "", d.driverInfo);
    for (char *c = s; *c; c++)
        if (*c == '\n' || *c == '\r') *c = ' ';  // (Qualcomm's info: build, date, compiler, a line each)
    return s;
}

// Qualcomm's own driver (not Turnip): its shader compiler crashed on the structured control flow (vulkan/exec.c)
bool vk_driver_is_qualcomm(void) {
    static int q = -1;
    if (q < 0 && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        q = d.driverID == VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    }
    return q > 0;
}

// Mesa's Turnip (Adreno): where reads of a target a pass also writes were tested (exec.c resolve_feedback)
bool vk_driver_is_turnip(void) {
    static int t = -1;
    if (t < 0 && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        t = d.driverID == VK_DRIVER_ID_MESA_TURNIP;
    }
    return t > 0;
}

// Arm's proprietary driver (Mali): its major revision (44 of "v1.r44p1-..."), -1 on others (exec.c cb1_opaque)
int vk_driver_arm_major(void) {
    static int r = -2;
    if (r == -2) {
        if (!g_vk.phys) return -1;
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        r = d.driverID == VK_DRIVER_ID_ARM_PROPRIETARY ? vk_arm_driver_major(d.driverInfo) : -1;
    }
    return r;
}

// Mesa's PanVK (a user's driver on a Mali): textures.c decodes BC on the CPU under it
bool vk_driver_is_panvk(void) {
    static int t = -1;
    if (t < 0 && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        t = d.driverID == VK_DRIVER_ID_MESA_PANVK;
    }
    return t > 0;
}

// Cached single-line driver version string (driverInfo, falling back to driverName) for keying driver-specific workarounds
const char *vk_driver_info(void) {
    static char info[256];
    if (!info[0] && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        if (g_driver_props) {
            VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        }
        const char *src = d.driverInfo[0] ? d.driverInfo : d.driverName[0] ? d.driverName : g_vk.props.deviceName;
        snprintf(info, sizeof info, "%s", src && *src ? src : "unknown");
    }
    return info[0] ? info : "unknown";
}

// Mesa's RADV (the Xclipse builds players load: radv-xclipse): the game's memory through its exported file broke the
// game's first access to it (exec.c vk_heap_file_asked)
bool vk_driver_is_radv(void) {
    static int r = -1;
    if (r < 0 && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        r = d.driverID == VK_DRIVER_ID_MESA_RADV;
    }
    return r > 0;
}

// ARM Mali proprietary driver (or vendor 0x13B5 when driverID is unset, e.g. Vulkan 1.1). ARM's vendor id too: Huawei's
// Maleoon driver (vendor 0x19e5) reports VK_DRIVER_ID_ARM_PROPRIETARY (driver-id 9) on a GPU of its own, and took
// Mali's paths - in-place target reads on Automatic among them, after which the 920C crashed in the driver at the next
// vkCmdBeginRendering whatever the depth format (#240, its four 0.5.3 logs; #301 likely the same).
bool vk_driver_is_mali(void) {
    static _Atomic int m = -1;
    int cur = atomic_load_explicit(&m, memory_order_relaxed);
    if (cur < 0 && g_vk.phys) {
        VkPhysicalDeviceDriverProperties d = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        if (g_driver_props) {
            VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &d};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &p);
        }
        cur = g_vk.props.vendorID == 0x13B5 && (d.driverID == VK_DRIVER_ID_ARM_PROPRIETARY || !d.driverID) ? 1 : 0;
        atomic_store_explicit(&m, cur, memory_order_relaxed);
    }
    return cur >= 0 ? cur > 0 : g_vk.props.vendorID == 0x13B5;
}

// Texture slots queued for the render thread (objects.c SlotReg): every device, low-RAM and Mali first, then the rest.
bool vk_slot_async_default(void) { return true; }
#endif

void backend_init(void) {
    while (!atomic_load(&ui_ready)) SDL_Delay(1);
    LOG("[vk] %s, swapchain %ux%u, %u images\n", g_vk.props.deviceName, g_vk.sc_extent.width, g_vk.sc_extent.height,
        g_vk.sc_count);
}

// ---- in-place reboot (runtime/main.c teardown; main thread, guest threads stopped)
void backend_reset(void) {
    if (!g_vk.dev) return;
#ifdef __ANDROID__
    vk_async_drain();
    late_flush();  // (the wait below is a use of the queue too)
#endif
    vkDeviceWaitIdle(g_vk.dev);
    extern void vk_textures_reset(void);
    extern void vk_exec_reset(void);
    vk_textures_reset();
    vk_exec_reset();
    g_last_presented = NULL;
}
void backend_guest_memory_reset(void) {}  // (exec.c re-imports the heap on first use)
void backend_clear_window(void) {
    static const float black[4] = {0, 0, 0, 1};
#ifdef __ANDROID__
    vk_async_drain();
#endif
    if (g_vk.dev && vk_frame_begin(black)) vk_frame_end(NULL);
}

#ifdef __ANDROID__
void vk_wait_ready(void) {
    while (!atomic_load(&ui_ready)) SDL_Delay(1);
}
#endif

#ifdef __ANDROID__
// The pipeline cache to disk now and then while it grows. An app is killed rather than exited, so quick_exit_handler never
// saves it (every start compiled every shader again: missing objects at first). The size query and the save (the driver
// serializes the whole cache each time, 2-5 s for a cache of tens of MB) ran on this UI thread: the touch controls and the
// window events stood still for that long, and the driver held its cache lock against the pipelines being made. They run on a
// thread of their own at nice 10 now. A large cache (over LARECOMP_PCACHE_BIG_MB, 32) with only a little new in it waits
// LARECOMP_PCACHE_SAVE_BIG_S (150 s, 0: no wait) between saves instead of rewriting all of it every 30 s for a few pipelines.
// LARECOMP_PCACHE_SAVE_THREAD=0: on this thread as before. The line "[vk-cache] saved" gives the size and the ms it took.
static pthread_mutex_t pcs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pcs_cond = PTHREAD_COND_INITIALIZER;
static bool pcs_req, pcs_up;
static size_t pcs_saved;      // (the cache's size at the last read or save)
static uint64_t pcs_saved_ms;
static unsigned pcs_big_mb(void) {
    const char *e = getenv("LARECOMP_PCACHE_BIG_MB");
    return e && *e ? (unsigned)strtoul(e, NULL, 10) : 32u;
}
static uint64_t pcs_big_wait_ms(void) {
    const char *e = getenv("LARECOMP_PCACHE_SAVE_BIG_S");
    return (e && *e ? (uint64_t)strtoull(e, NULL, 10) : 150ull) * 1000ull;
}
static void pcs_save_if_grown(void) {
    if (!g_vk.dev || !g_vk.pcache) return;
    uint64_t t0 = SDL_GetTicks();
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) != VK_SUCCESS) return;
    if (!pcs_saved) pcs_saved = g_pcache_loaded_bytes;
    size_t grown = sz > pcs_saved ? sz - pcs_saved : 0;
    if (grown <= 65536) return;
    // (a large cache with little new in it: later, a rewrite is all of it)
    if (pcs_saved_ms && sz >> 20 >= pcs_big_mb() && grown < (1u << 20) && t0 - pcs_saved_ms < pcs_big_wait_ms()) return;
    vk_pipeline_cache_save();
    pcs_saved = sz;
    pcs_saved_ms = SDL_GetTicks();
    LOG("[vk-cache] saved %zu KB (+%zu KB) in %llu ms (thread %d)\n", sz >> 10, grown >> 10,
        (unsigned long long)(pcs_saved_ms - t0), (int)pcs_up);
}
static void *pcache_saver(void *a) {
    (void)a;
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
    for (;;) {
        pthread_mutex_lock(&pcs_lock);
        while (!pcs_req) pthread_cond_wait(&pcs_cond, &pcs_lock);
        pcs_req = false;
        pthread_mutex_unlock(&pcs_lock);
        pcs_save_if_grown();
    }
    return NULL;
}
static void pcache_autosave_poll(void) {
    static uint64_t last;
    uint64_t now = SDL_GetTicks();
    if (!g_vk.dev || !g_vk.pcache || now - last <= 30000) return;
    last = now;
    static int thread_ok = -1;
    if (thread_ok < 0) {
        const char *e = getenv("LARECOMP_PCACHE_SAVE_THREAD");
        thread_ok = !(e && *e && atoi(e) == 0);
        pthread_t t;
        if (thread_ok && pthread_create(&t, NULL, pcache_saver, NULL) == 0) {
            pthread_detach(t);
            pcs_up = true;
        }
    }
    if (pcs_up) {
        pthread_mutex_lock(&pcs_lock);
        pcs_req = true;
        pthread_cond_signal(&pcs_cond);
        pthread_mutex_unlock(&pcs_lock);
    } else {
        pcs_save_if_grown();
    }
}
#endif

int ui_run(void) {
    ui_window_init();
    atomic_store(&ui_ready, true);
    for (;;) {
        if (rt_reboot_requested()) return rt_reboot_requested();  // (runtime/main.c tears the game down)
        SDL_Event e;
#ifdef __ANDROID__
        // (SDL's wait doesn't sleep on Android: it kept a core busy updating joysticks and reading the clock - 40% of
        // the app's CPU in a profile. Poll what's there, then sleep: input at most 4 ms later.)
        static bool polled;
        if (polled) SDL_Delay(4);
        polled = true;
        while (SDL_PollEvent(&e)) {
#else
        while (SDL_WaitEventTimeout(&e, 16)) {
#endif
#ifdef __ANDROID__
            if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND && g_vk.dev) {
                extern void vk_prewarm_flush_now(void);  // (exec.c, pipeline_prewarm.inc: the learned pipeline list, if it grew)
                vk_prewarm_flush_now();
                vk_pipeline_cache_save();  // (may not come back)
            }
#endif
            if (e.type == SDL_EVENT_QUIT) {
                LOG("window closed\n");
                quick_exit_handler();
                exit(0);
            }
            extern bool input_user_blocked(const SDL_Event *e);
            if (input_user_blocked(&e)) continue;  // scripted test runs: the real keyboard / mouse / pads do nothing (as metal.m)
#ifdef __ANDROID__
            extern bool touch_controls_event(const SDL_Event *e);  // (ui/touch_controls.mm: fingers, the back button)
            if (touch_controls_event(&e)) continue;
#endif
            if (menu_handle_event(&e)) continue;
            input_handle_event(&e);
        }
        extern void motion_open(void);  // (runtime/hle/motion.c: the phone's sensors, once the setting is on)
        motion_open();
        extern void input_rumble_apply(void);  // (runtime/hle/input.c: the game's vibration to the controllers)
        input_rumble_apply();
        menu_apply_window_requests(window);
#ifdef __ANDROID__
        pcache_autosave_poll();  // (the pipeline cache to disk now and then while it grows: pcache_saver below)
#endif
    }
}
