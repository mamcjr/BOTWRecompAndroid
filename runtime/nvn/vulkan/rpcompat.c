// Rendering without VK_KHR_dynamic_rendering (older Vulkan 1.1/1.2 drivers, and ARM Mali r49+ where
// vkCmdBeginRendering triggers Scudo mmap/munmap churn in the driver): the renderer begins every pass
// with a VkRenderingInfo, which becomes a classic render pass here - a VkRenderPass made from the
// attachments' formats, samples, load / store operations and layouts, and a VkFramebuffer from their views,
// both kept for reuse (what yuzu, Citra and Ryujinx do throughout).
// Pipelines are made against a render pass compatible with their attachments' formats (vk_rp_compat). Every render
// pass has the same self-dependency, so any two with the same formats and samples stay compatible.
// Default on Mali r49+ (device.c); LARECOMP_NO_DYNAMIC_RENDERING=1/0 overrides.
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "local_read.h"

#define RP_INIT_CAP 1024       // (power of two; grows on > 50% load)
#define FB_MAX 8192            // (a power of two: open addressing)
#define FB_VIEWS 9             // 8 colors and a depth / stencil
#define VSET_MAX 8192          // (a power of two) views some framebuffer holds, and how many

typedef struct {
    uint32_t ncolor;
    VkFormat color[8], ds;
    VkSampleCountFlagBits samples;
    uint32_t load[FB_VIEWS], store[FB_VIEWS], sload, sstore;  // (index 8: depth; VkAttachmentLoadOp / StoreOp)
    VkImageLayout layout[FB_VIEWS];
    uint8_t depth, stencil;  // the depth / stencil attachment's aspects in use
    uint8_t inputs;          // (LARECOMP_FEEDBACK_INPUT_ATT) the game's passes: colour attachments declared as input attachments too
    uint8_t roaa_mode;       // VK_RP_ROAA_*: 0 standard 1-subpass, 1 single ROAA subpass, 2 opaque subpass0 -> ROAA subpass1
} RpKey;

typedef struct { RpKey k; VkRenderPass rp; uint8_t used; } RpEnt;

static pthread_mutex_t rp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t fb_lock = PTHREAD_MUTEX_INITIALIZER;
static RpEnt *rps;
static uint32_t rp_cap;
static int nrps;

typedef struct {
    VkRenderPass rp;
    VkImageView v[FB_VIEWS];
    uint16_t vprev[FB_VIEWS], vnext[FB_VIEWS], vs_slot[FB_VIEWS];
    uint8_t vdup[FB_VIEWS];
    uint32_t w, h;
    VkFramebuffer fb;
    uint8_t state, nv;
} FbEnt;  // state 1 live, 2 gone
static FbEnt fbs[FB_MAX];
static int fb_live, fb_used;  // (used: live and gone - the probes' length)
static struct { VkImageView v; uint32_t n; uint16_t head; uint8_t state; } vset[VSET_MAX];  // state 0 empty, 1 live, 2 tombstone
static uint32_t vset_live, vset_used;
static struct { VkFramebuffer fb; uint64_t seq; } *late;  // framebuffers to destroy once the GPU is past them
static _Atomic int nlate;
static int cap_late;
static bool vset_full;  // (a view didn't fit: a gone view's framebuffers are looked for in the whole table)
static __thread bool begun;  // (this thread's vk_begin_rendering began a render pass)
static __thread uint8_t cur_roaa_mode;
static __thread uint8_t cur_subpass;
static _Atomic uint64_t rp_roaa_mode1_count, rp_roaa_mode2_merged, rp_roaa_mode2_unmerged;

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

// LARECOMP_FEEDBACK_INPUT_ATT=1 (experimental, off by default): fragment shaders that read a colour target their own
// render pass writes read it as an input attachment (subpassLoad) in the same subpass after a BY_REGION barrier.
// Classic render passes only (no dynamic rendering).
bool vk_feedback_input_att(void) {
    static int env = -1;
    if (env < 0) env = getenv("LARECOMP_FEEDBACK_INPUT_ATT") && atoi(getenv("LARECOMP_FEEDBACK_INPUT_ATT"));
    if (!env || g_vk.dyn_render) return false;
    static _Atomic bool logged;
    if (!atomic_exchange_explicit(&logged, true, memory_order_relaxed))
        LOG("[vk] colour targets a pass writes are read as input attachments where a draw would end the pass (LARECOMP_FEEDBACK_INPUT_ATT)\n");
    return true;
}

static VkRenderPass make_rp_roaa(const RpKey *k) {
    VkAttachmentDescription2 a[FB_VIEWS] = {0};
    VkAttachmentReference2 cr[8], ir[8];
    VkAttachmentReference2 dr = {.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = VK_ATTACHMENT_UNUSED,
                                 .layout = VK_IMAGE_LAYOUT_GENERAL};
    uint32_t n = 0;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cr[i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = VK_ATTACHMENT_UNUSED,
                                         .layout = VK_IMAGE_LAYOUT_GENERAL};
        ir[i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = VK_ATTACHMENT_UNUSED,
                                         .layout = VK_IMAGE_LAYOUT_GENERAL};
        if (k->color[i] == VK_FORMAT_UNDEFINED) continue;
        uint32_t idx = n++;
        a[idx] = (VkAttachmentDescription2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, .format = k->color[i],
                                            .samples = k->samples, .loadOp = k->load[i], .storeOp = k->store[i],
                                            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                            .initialLayout = k->layout[i], .finalLayout = k->layout[i]};
        cr[i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = idx,
                                         .layout = k->layout[i]};
        ir[i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = idx,
                                         .layout = k->layout[i], .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
    }
    bool has_ds = k->ds != VK_FORMAT_UNDEFINED;
    if (has_ds) {
        uint32_t idx = n++;
        a[idx] = (VkAttachmentDescription2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, .format = k->ds,
                                            .samples = k->samples,
                                            .loadOp = k->depth ? k->load[8] : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                            .storeOp = k->depth ? k->store[8] : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                            .stencilLoadOp = k->stencil ? k->sload : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                            .stencilStoreOp = k->stencil ? k->sstore : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                            .initialLayout = k->layout[8], .finalLayout = k->layout[8]};
        dr = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, .attachment = idx,
                                      .layout = k->layout[8]};
    }
    const VkAttachmentReference2 *p_dr = has_ds ? &dr : NULL;
    VkRenderPass rp = VK_NULL_HANDLE;
    if (k->roaa_mode == VK_RP_ROAA_SINGLE) {
        VkSubpassDescription2 sp = {.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2,
                                    .flags = VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT,
                                    .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    .inputAttachmentCount = k->ncolor, .pInputAttachments = ir,
                                    .colorAttachmentCount = k->ncolor, .pColorAttachments = cr,
                                    .pDepthStencilAttachment = p_dr};
        VkRenderPassCreateInfo2 ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, .attachmentCount = n,
                                      .pAttachments = a, .subpassCount = 1, .pSubpasses = &sp};
        VkResult r = vkCreateRenderPass2(g_vk.dev, &ci, NULL, &rp);
        if (r != VK_SUCCESS) {
            LOG("[vk-roaa] mode1 render pass (%u colors, ds %d) failed: %d\n", k->ncolor, k->ds, r);
            return VK_NULL_HANDLE;
        }
        atomic_fetch_add_explicit(&rp_roaa_mode1_count, 1, memory_order_relaxed);
        return rp;
    }

    VkRenderPassSubpassFeedbackInfoEXT fb_info[2] = {0};
    VkRenderPassSubpassFeedbackCreateInfoEXT fb_ci[2] = {
        {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_SUBPASS_FEEDBACK_CREATE_INFO_EXT, .pSubpassFeedback = &fb_info[0]},
        {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_SUBPASS_FEEDBACK_CREATE_INFO_EXT, .pSubpassFeedback = &fb_info[1]},
    };
    VkSubpassDescription2 sp[2] = {
        {.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, .pNext = g_vk.subpass_merge_fb ? &fb_ci[0] : NULL,
         .flags = 0, .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
         .colorAttachmentCount = k->ncolor, .pColorAttachments = cr, .pDepthStencilAttachment = p_dr},
        {.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, .pNext = g_vk.subpass_merge_fb ? &fb_ci[1] : NULL,
         .flags = VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT,
         .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
         .inputAttachmentCount = k->ncolor, .pInputAttachments = ir,
         .colorAttachmentCount = k->ncolor, .pColorAttachments = cr, .pDepthStencilAttachment = p_dr},
    };
    VkPipelineStageFlags ds_stages = has_ds ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT) : 0;
    VkAccessFlags ds_read = has_ds ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) : 0;
    VkSubpassDependency2 dep = {
        .sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2,
        .srcSubpass = 0, .dstSubpass = 1,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | ds_stages,
        .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | ds_stages,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | (has_ds ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0),
        .dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | ds_read,
        .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
    };
    VkRenderPassCreateInfo2 ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, .attachmentCount = n,
                                  .pAttachments = a, .subpassCount = 2, .pSubpasses = sp,
                                  .dependencyCount = 1, .pDependencies = &dep};
    VkResult r = vkCreateRenderPass2(g_vk.dev, &ci, NULL, &rp);
    if (r != VK_SUCCESS) {
        LOG("[vk-roaa] mode2 render pass (%u colors, ds %d) failed: %d\n", k->ncolor, k->ds, r);
        return VK_NULL_HANDLE;
    }
    if (g_vk.subpass_merge_fb) {
        bool merged = fb_info[1].subpassMergeStatus == VK_SUBPASS_MERGE_STATUS_MERGED_EXT;
        if (merged) atomic_fetch_add_explicit(&rp_roaa_mode2_merged, 1, memory_order_relaxed);
        else atomic_fetch_add_explicit(&rp_roaa_mode2_unmerged, 1, memory_order_relaxed);
        static int m2_logs;
        if (!merged || m2_logs < 16) {
            m2_logs++;
            LOG("[vk-roaa] mode2 rp ncolor=%u ds=%d status0=%d(post=%u '%s') status1=%d(post=%u '%s') -> %s\n",
                k->ncolor, k->ds, (int)fb_info[0].subpassMergeStatus, fb_info[0].postMergeIndex, fb_info[0].description,
                (int)fb_info[1].subpassMergeStatus, fb_info[1].postMergeIndex, fb_info[1].description,
                merged ? "MERGED" : "NOT_MERGED");
        }
    }
    return rp;
}

static VkRenderPass make_rp(const RpKey *k) {
    if (k->roaa_mode != VK_RP_ROAA_NONE && vkCreateRenderPass2) return make_rp_roaa(k);
    VkAttachmentDescription a[FB_VIEWS];
    VkAttachmentReference cr[8], ir[8], dr = {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
    const bool input_att = k->inputs && vk_feedback_input_att();
    uint32_t n = 0;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (k->color[i] == VK_FORMAT_UNDEFINED) continue;
        a[n] = (VkAttachmentDescription){.format = k->color[i], .samples = k->samples, .loadOp = k->load[i],
                                         .storeOp = k->store[i], .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .initialLayout = k->layout[i], .finalLayout = k->layout[i]};
        cr[i] = (VkAttachmentReference){n++, k->layout[i]};
    }
    for (uint32_t i = 0; i < k->ncolor; i++) {
        ir[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (input_att && cr[i].attachment != VK_ATTACHMENT_UNUSED) {
            if (k->layout[i] == VK_IMAGE_LAYOUT_GENERAL) ir[i] = cr[i];
            else {
                static int logged;
                if (logged++ < 4) LOG("[vk] input attachments: colour %u is in layout %d, not GENERAL: not an input attachment\n", i, (int)k->layout[i]);
            }
        }
    }
    if (k->ds != VK_FORMAT_UNDEFINED) {
        a[n] = (VkAttachmentDescription){.format = k->ds, .samples = k->samples,
                                         .loadOp = k->depth ? k->load[8] : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .storeOp = k->depth ? k->store[8] : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .stencilLoadOp = k->stencil ? k->sload : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .stencilStoreOp = k->stencil ? k->sstore : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .initialLayout = k->layout[8], .finalLayout = k->layout[8]};
        dr = (VkAttachmentReference){n++, k->layout[8]};
    }
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = k->ncolor,
                               .pColorAttachments = cr, .pDepthStencilAttachment = &dr};
    if (input_att) sp.inputAttachmentCount = k->ncolor, sp.pInputAttachments = ir;
    // (a barrier inside the pass needs one: the attachments' writes to the fragment work after them, per region)
    const VkPipelineStageFlags fb_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkSubpassDependency dep = {.srcSubpass = 0, .dstSubpass = 0, .srcStageMask = fb_stages, .dstStageMask = fb_stages,
                               .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT};
    if (input_att) dep.dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = n, .pAttachments = a,
                                 .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 1, .pDependencies = &dep};
    VkRenderPass rp = VK_NULL_HANDLE;
    VkResult r = vkCreateRenderPass(g_vk.dev, &ci, NULL, &rp);
    if (r != VK_SUCCESS) LOG("[vk] render pass (%u colors, depth/stencil %d) failed: %d\n", k->ncolor, k->ds, r);
    return rp;
}

static uint32_t rp_hash(const RpKey *k) {
    _Static_assert(sizeof(RpKey) % 4 == 0, "RpKey must be a multiple of 4 bytes");
    _Static_assert(offsetof(RpKey, roaa_mode) + sizeof(((RpKey *)0)->roaa_mode) == sizeof(RpKey),
                   "RpKey must have no implicit tail padding");
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *p = (const uint8_t *)k;
    size_t i = 0;
    for (; i + 8 <= sizeof *k; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = mix(h, w);
    }
    if (i + 4 <= sizeof *k) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        h = mix(h, w);
    }
    return (uint32_t)(h ^ (h >> 32));
}

static bool rp_grow(void) {  // (lock held)
    uint32_t old_cap = rp_cap;
    uint32_t ncap = old_cap ? old_cap * 2u : RP_INIT_CAP;
    if (ncap < old_cap) return false;
    RpEnt *ntab = calloc(ncap, sizeof *ntab);
    if (!ntab) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < old_cap; i++) {
        if (!rps[i].used) continue;
        uint32_t s = rp_hash(&rps[i].k) & mask;
        while (ntab[s].used) s = (s + 1u) & mask;
        memcpy(&ntab[s].k, &rps[i].k, sizeof ntab[s].k);
        ntab[s].rp = rps[i].rp;
        ntab[s].used = 1;
    }
    free(rps);
    rps = ntab;
    rp_cap = ncap;
    if (old_cap > 0)
        LOG("[vk] render passes (no dynamic rendering): grew table %u -> %u (%d entries)\n", old_cap, ncap, nrps);
    return true;
}

static VkRenderPass get_rp(const RpKey *k) {  // (lock held)
    if (!rps && !rp_grow()) return VK_NULL_HANDLE;
    uint32_t s0 = rp_hash(k);
    uint32_t mask = rp_cap - 1u;
    uint32_t free_slot = ~0u;
    for (uint32_t i = 0; i < rp_cap; i++) {
        uint32_t s = (s0 + i) & mask;
        if (!rps[s].used) { free_slot = s; break; }
        if (!memcmp(&rps[s].k, k, sizeof *k)) return rps[s].rp;
    }
    if (((uint64_t)(uint32_t)nrps + 1ull) * 2ull > rp_cap) {
        if (rp_grow()) {
            mask = rp_cap - 1u;
            free_slot = s0 & mask;
            while (rps[free_slot].used) free_slot = (free_slot + 1u) & mask;
        }
    }
    if (free_slot == ~0u || (uint32_t)nrps + 1u >= rp_cap) {
        static _Atomic bool full_logged;
        if (!atomic_exchange_explicit(&full_logged, true, memory_order_relaxed))
            LOG("[vk] render passes (no dynamic rendering): table full at %d entries, dropping pass\n", nrps);
        return VK_NULL_HANDLE;
    }
    VkRenderPass rp = make_rp(k);
    if (!rp) return VK_NULL_HANDLE;
    memcpy(&rps[free_slot].k, k, sizeof *k);
    rps[free_slot].rp = rp;
    rps[free_slot].used = 1;
    nrps++;
    static int logged;
    if (logged < 8) {
        logged++;
        LOG("[vk] render passes (no dynamic rendering): %d\n", nrps);
    }
    return rp;
}

VkRenderPass vk_rp_compat_ex2(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples,
                              uint8_t roaa_mode, bool inputs) {
    if (g_vk.dyn_render) return VK_NULL_HANDLE;
    if (roaa_mode && !g_vk.classic_roaa) roaa_mode = VK_RP_ROAA_NONE;
    RpKey k;
    memset(&k, 0, sizeof k);  // (padding too: keys compare as bytes)
    k.roaa_mode = roaa_mode;
    k.inputs = roaa_mode == VK_RP_ROAA_NONE && inputs && vk_feedback_input_att();
    k.ncolor = ncolor > 8 ? 8 : ncolor;
    for (uint32_t i = 0; i < k.ncolor; i++) k.color[i] = colors ? colors[i] : VK_FORMAT_UNDEFINED;
    k.ds = depth != VK_FORMAT_UNDEFINED ? depth : stencil;
    k.depth = depth != VK_FORMAT_UNDEFINED, k.stencil = stencil != VK_FORMAT_UNDEFINED;
    k.samples = samples ? samples : VK_SAMPLE_COUNT_1_BIT;
    for (int i = 0; i < FB_VIEWS; i++) k.load[i] = VK_ATTACHMENT_LOAD_OP_LOAD, k.store[i] = VK_ATTACHMENT_STORE_OP_STORE, k.layout[i] = VK_IMAGE_LAYOUT_GENERAL;
    k.sload = VK_ATTACHMENT_LOAD_OP_LOAD, k.sstore = VK_ATTACHMENT_STORE_OP_STORE;
    pthread_mutex_lock(&rp_lock);
    VkRenderPass rp = get_rp(&k);
    pthread_mutex_unlock(&rp_lock);
    return rp;
}

VkRenderPass vk_rp_compat_ex(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples,
                             uint8_t roaa_mode) {
    return vk_rp_compat_ex2(ncolor, colors, depth, stencil, samples, roaa_mode, false);
}

VkRenderPass vk_rp_compat(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples) {
    return vk_rp_compat_ex2(ncolor, colors, depth, stencil, samples, VK_RP_ROAA_NONE, false);
}

void vk_rp_roaa_merge_stats(uint64_t *mode1_rps, uint64_t *mode2_merged, uint64_t *mode2_unmerged) {
    if (mode1_rps) *mode1_rps = atomic_load_explicit(&rp_roaa_mode1_count, memory_order_relaxed);
    if (mode2_merged) *mode2_merged = atomic_load_explicit(&rp_roaa_mode2_merged, memory_order_relaxed);
    if (mode2_unmerged) *mode2_unmerged = atomic_load_explicit(&rp_roaa_mode2_unmerged, memory_order_relaxed);
}

// ---- framebuffers
static uint32_t vset_lookup(VkImageView v) {
    uint32_t h = (uint32_t)(mix(0xcbf29ce484222325ull, (uint64_t)(uintptr_t)v) >> 17);
    for (uint32_t i = 0; i < VSET_MAX; i++) {
        uint32_t s = (h + i) & (VSET_MAX - 1);
        if (!vset[s].state) return ~0u;
        if (vset[s].state == 1 && vset[s].v == v) return s;
    }
    return ~0u;
}

static uint32_t vset_probe_insert(VkImageView v) {
    uint32_t h = (uint32_t)(mix(0xcbf29ce484222325ull, (uint64_t)(uintptr_t)v) >> 17);
    uint32_t tomb = ~0u;
    for (uint32_t i = 0; i < VSET_MAX; i++) {
        uint32_t s = (h + i) & (VSET_MAX - 1);
        uint8_t st = vset[s].state;
        if (!st) return tomb != ~0u ? tomb : s;
        if (st == 1 && vset[s].v == v) return s;
        if (st == 2 && tomb == ~0u) tomb = s;
    }
    return tomb;
}

static int fb_find_view_slot(const FbEnt *e, VkImageView v) {
    for (uint32_t j = 0; j < e->nv; j++) {
        if (!e->vdup[j] && e->v[j] == v) return (int)j;
    }
    return -1;
}

static void fb_link_views(uint16_t fb_idx) {
    FbEnt *e = &fbs[fb_idx];
    for (uint32_t i = 0; i < e->nv; i++) {
        VkImageView vi = e->v[i];
        bool dup = false;
        for (uint32_t k = 0; k < i; k++) {
            if (e->v[k] == vi) { dup = true; break; }
        }
        e->vdup[i] = dup ? 1 : 0;
        e->vs_slot[i] = 0xFFFFu;
        e->vprev[i] = 0;
        e->vnext[i] = 0;
        if (dup) continue;
        uint32_t s = vset_probe_insert(vi);
        if (s == ~0u) { vset_full = true; continue; }
        if (vset[s].state != 1) {
            if (vset[s].state == 0) vset_used++;
            vset[s].v = vi;
            vset[s].n = 0;
            vset[s].head = 0;
            vset[s].state = 1;
            vset_live++;
        }
        uint16_t old_head = vset[s].head;
        e->vs_slot[i] = (uint16_t)s;
        e->vprev[i] = 0;
        e->vnext[i] = old_head;
        if (old_head) {
            FbEnt *hfb = &fbs[old_head - 1u];
            int hj = fb_find_view_slot(hfb, vi);
            if (hj >= 0) hfb->vprev[hj] = (uint16_t)(fb_idx + 1u);
        }
        vset[s].head = (uint16_t)(fb_idx + 1u);
        vset[s].n++;
    }
}

static void fb_unlink_views(uint16_t fb_idx) {
    FbEnt *e = &fbs[fb_idx];
    for (uint32_t i = 0; i < e->nv; i++) {
        if (e->vdup[i]) continue;
        uint16_t s = e->vs_slot[i];
        if (s >= VSET_MAX || vset[s].state != 1 || vset[s].v != e->v[i]) continue;
        VkImageView vi = e->v[i];
        uint16_t prev = e->vprev[i], next = e->vnext[i];
        if (prev) {
            FbEnt *pfb = &fbs[prev - 1u];
            int pj = fb_find_view_slot(pfb, vi);
            if (pj >= 0) pfb->vnext[pj] = next;
        } else {
            vset[s].head = next;
        }
        if (next) {
            FbEnt *nfb = &fbs[next - 1u];
            int nj = fb_find_view_slot(nfb, vi);
            if (nj >= 0) nfb->vprev[nj] = prev;
        }
        e->vprev[i] = e->vnext[i] = 0;
        e->vs_slot[i] = 0xFFFFu;
        if (vset[s].n > 0) vset[s].n--;
        if (vset[s].n == 0) {
            vset[s].v = VK_NULL_HANDLE;
            vset[s].head = 0;
            vset[s].state = 2;
            if (vset_live > 0) vset_live--;
        }
    }
}

static void vset_rehash(void) {
    memset(vset, 0, sizeof vset);
    vset_live = vset_used = 0;
    vset_full = false;
    for (uint16_t i = 0; i < FB_MAX; i++) {
        if (fbs[i].state == 1) fb_link_views(i);
    }
}

static void destroy_late(VkFramebuffer fb) {  // (fb_lock held) once the work submitted so far is done
    int n = atomic_load_explicit(&nlate, memory_order_relaxed);
    if (n == cap_late) {
        if (cap_late > INT_MAX / 2) return;
        int ncap = cap_late ? cap_late * 2 : 256;
        void *nl = realloc(late, (size_t)ncap * sizeof *late);
        if (!nl) {
            static _Atomic bool oom_log;
            if (!atomic_exchange_explicit(&oom_log, true, memory_order_relaxed))
                LOG("[vk] framebuffers (no dynamic rendering): deferred destroy queue OOM\n");
            return;
        }
        late = nl;
        cap_late = ncap;
    }
    late[n].fb = fb;
    late[n].seq = vk_pending_seq();
    atomic_store_explicit(&nlate, n + 1, memory_order_release);
}

static void drop_all(void) {  // (fb_lock held) the table full: every framebuffer goes, once the GPU is past it
    for (int i = 0; i < FB_MAX; i++)
        if (fbs[i].state == 1) destroy_late(fbs[i].fb);
    memset(fbs, 0, sizeof fbs);
    memset(vset, 0, sizeof vset);
    vset_full = false;
    fb_live = fb_used = 0;
    vset_live = vset_used = 0;
    LOG("[vk] framebuffers (no dynamic rendering): table full, made again\n");
}

static VkFramebuffer get_fb(VkRenderPass rp, const VkImageView *v, uint32_t nv, uint32_t w, uint32_t h, bool *made) {  // (fb_lock held)
    if (made) *made = false;
    if (nv > FB_VIEWS) return VK_NULL_HANDLE;
    uint64_t hh = mix(mix(mix(0xcbf29ce484222325ull, (uint64_t)(uintptr_t)rp), ((uint64_t)w << 32) | h), nv);
    for (uint32_t i = 0; i < nv; i++) hh = mix(hh, (uint64_t)(uintptr_t)v[i]);
    uint32_t s0 = (uint32_t)(hh >> 20), free_slot = ~0u;
    for (uint32_t i = 0; i < FB_MAX; i++) {
        FbEnt *e = &fbs[(s0 + i) & (FB_MAX - 1)];
        if (!e->state) { if (free_slot == ~0u) free_slot = (s0 + i) & (FB_MAX - 1); break; }
        if (e->state == 2) { if (free_slot == ~0u) free_slot = (s0 + i) & (FB_MAX - 1); continue; }
        if (e->rp == rp && e->w == w && e->h == h && e->nv == nv && (!nv || !memcmp(e->v, v, nv * sizeof *v)))
            return e->fb;
    }
    if (fb_used >= FB_MAX * 3 / 4) { drop_all(); free_slot = s0 & (FB_MAX - 1); }
    VkFramebufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = nv,
                                  .pAttachments = v, .width = w, .height = h, .layers = 1};
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkResult r = vkCreateFramebuffer(g_vk.dev, &ci, NULL, &fb);
    if (r != VK_SUCCESS) {
        LOG("[vk] framebuffer %ux%u (%u views) failed: %d\n", w, h, nv, r);
        return VK_NULL_HANDLE;
    }
    if (made) *made = true;
    FbEnt *e = &fbs[free_slot];
    if (!e->state) fb_used++;
    memset(e, 0, sizeof *e);
    e->rp = rp;
    e->w = w;
    e->h = h;
    e->nv = (uint8_t)nv;
    if (nv) memcpy(e->v, v, nv * sizeof *v);
    e->fb = fb;
    e->state = 1;
    fb_live++;
    if ((vset_full || vset_used + nv >= VSET_MAX * 3 / 4) && vset_used > vset_live) vset_rehash();
    else fb_link_views((uint16_t)free_slot);
    return fb;
}

// A view is gone (textures.c vk_collect_dead: the GPU is past its last use, and so past every framebuffer holding it)
void vk_rp_forget_view(VkImageView v) {
    if (g_vk.dyn_render || !v) return;
    pthread_mutex_lock(&fb_lock);
    uint32_t s = vset_lookup(v);
    if (s != ~0u && vset[s].head) {
        uint16_t cur = vset[s].head;
        while (cur) {
            uint16_t fb_idx = (uint16_t)(cur - 1u);
            FbEnt *e = &fbs[fb_idx];
            int j = fb_find_view_slot(e, v);
            cur = (j >= 0) ? e->vnext[j] : 0;
            fb_unlink_views(fb_idx);
            vkDestroyFramebuffer(g_vk.dev, e->fb, NULL);
            e->fb = VK_NULL_HANDLE;
            e->state = 2;
            fb_live--;
        }
    }
    if (vset_full) {
        for (int i = 0; i < FB_MAX; i++) {
            FbEnt *e = &fbs[i];
            if (e->state != 1) continue;
            bool has = false;
            for (int j = 0; j < e->nv && !has; j++) has = e->v[j] == v;
            if (!has) continue;
            fb_unlink_views((uint16_t)i);
            vkDestroyFramebuffer(g_vk.dev, e->fb, NULL);
            e->fb = VK_NULL_HANDLE;
            e->state = 2;
            fb_live--;
        }
    }
    pthread_mutex_unlock(&fb_lock);
}

// The framebuffers dropped with a full table, destroyed once the GPU is past them (textures.c vk_collect_dead)
void vk_rp_collect(uint64_t done) {
    if (g_vk.dyn_render || !atomic_load_explicit(&nlate, memory_order_acquire)) return;
    pthread_mutex_lock(&fb_lock);
    int n = atomic_load_explicit(&nlate, memory_order_relaxed);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (late[i].seq > done) { late[k++] = late[i]; continue; }
        vkDestroyFramebuffer(g_vk.dev, late[i].fb, NULL);
    }
    atomic_store_explicit(&nlate, k, memory_order_release);
    pthread_mutex_unlock(&fb_lock);
}

// ---- the last passes begun (vk.h vk_pass_ring_dump): a crash inside the driver's begin names only the driver's own
// frames. Maleoon's 920C crashed there on entering the world whatever the depth format (#240), the 920 after its
// driver said "info.imageViews[0] = null" (#301): which attachments, which slots without a view, after which feedback.
typedef struct {
    uint64_t no;  // (this thread's pass count)
    VkFormat color[8], ds;
    uint32_t w, h, x, y, layers, samples, dup_null;
    uint32_t store[8], sstore, dstore;
    uint8_t ncolor, view[8], load[8], dview, sview, dload, sload, dyn, state;  // state 1: in the begin
    uint8_t fbnew;      // (render passes: its framebuffer made for it, not found made)
    uint64_t fb, rp;    // (render passes: the handles)
    int8_t nfb, ninpl;
} PassRec;
static __thread PassRec ring[8];
static __thread uint64_t ring_no;
static __thread struct { uint32_t dup_null; int8_t nfb, ninpl; bool set; } ring_next;
static int ring_on = -1;

static bool pass_ring_on(void) {
    if (ring_on < 0) {
        const char *bm = getenv("LARECOMP_BENCHMARK");
        bool bench = bm && *bm;
        const char *e = getenv("LARECOMP_PASS_RING");
        // (on by default for Maleoon, and for Mali on render passes: the G52 crashed in vkCmdBeginRenderPass after the map,
        // "accessing 0x28" like the Maleoon's, #707; suppressed in benchmark mode unless explicitly requested)
        ring_on = e && *e ? atoi(e) != 0 : (!bench && (g_vk.props.vendorID == 0x19e5 || (g_vk.props.vendorID == 0x13b5 && !g_vk.dyn_render)));
        if (ring_on) LOG("[vk] pass ring on: a crash report names the last 8 passes each thread began\n");
    }
    return ring_on > 0;
}

void vk_pass_ring_note(uint32_t dup_null, int nfeedback, int ninplace) {
    if (!pass_ring_on()) return;
    ring_next.dup_null = dup_null, ring_next.nfb = (int8_t)nfeedback, ring_next.ninpl = (int8_t)ninplace, ring_next.set = true;
}

static void ring_describe(const PassRec *r, char *s, size_t n) {
    static const char lo[] = "LCD";  // (VkAttachmentLoadOp 0-2: load, clear, don't care)
#define OPC(t, v) ((v) < sizeof t - 1 ? t[v] : '?')
#define SOPC(v) ((v) == 0 ? 'S' : (v) == 1 ? 'D' : (v) == VK_ATTACHMENT_STORE_OP_NONE ? 'N' : '?')
    size_t k = (size_t)snprintf(s, n, "#%llu %s %ux%u at %u,%u layers %u samples %u, %u colors:", (unsigned long long)r->no,
                                r->dyn ? "dynamic" : "render pass", r->w, r->h, r->x, r->y, r->layers, r->samples, r->ncolor);
    for (uint32_t i = 0; i < r->ncolor && i < 8 && k < n; i++)
        k += (size_t)(r->view[i] ? snprintf(s + k, n - k, " %u:fmt %d %c%c", i, (int)r->color[i], OPC(lo, r->load[i]), SOPC(r->store[i]))
                                 : snprintf(s + k, n - k, " %u:NO VIEW (fmt %d)", i, (int)r->color[i]));
    if (k < n) k += (size_t)snprintf(s + k, n - k, "; depth %s fmt %d %c%c, stencil %s %c%c", r->dview ? "view" : "-", (int)r->ds,
                                     OPC(lo, r->dload), SOPC(r->dstore), r->sview ? "view" : "-", OPC(lo, r->sload), SOPC(r->sstore));
    if (k < n && !r->dyn && r->fb)
        k += (size_t)snprintf(s + k, n - k, "; framebuffer %#llx (%s) render pass %#llx", (unsigned long long)r->fb,
                              r->fbnew ? "new" : "kept", (unsigned long long)r->rp);
    if (k < n && r->nfb >= 0)
        snprintf(s + k, n - k, "; same image twice, unbound %#x; feedback copies %d, in place %d", r->dup_null, r->nfb, r->ninpl);
#undef SOPC
#undef OPC
}

static PassRec *ring_record(const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format, VkSampleCountFlagBits samples) {
    PassRec *r = &ring[ring_no & 7];
    memset(r, 0, sizeof *r);
    r->no = ++ring_no;
    r->dyn = g_vk.dyn_render;
    r->w = ri->renderArea.extent.width, r->h = ri->renderArea.extent.height;
    r->x = (uint32_t)ri->renderArea.offset.x, r->y = (uint32_t)ri->renderArea.offset.y;
    r->layers = ri->layerCount, r->samples = samples;
    r->ncolor = (uint8_t)(ri->colorAttachmentCount > 8 ? 8 : ri->colorAttachmentCount);
    uint32_t noview = 0;
    for (uint32_t i = 0; i < r->ncolor; i++) {
        const VkRenderingAttachmentInfo *a = &ri->pColorAttachments[i];
        r->color[i] = colors ? colors[i] : VK_FORMAT_UNDEFINED;
        r->view[i] = a->imageView != VK_NULL_HANDLE;
        r->load[i] = (uint8_t)a->loadOp, r->store[i] = (uint32_t)a->storeOp;
        if (!r->view[i]) noview |= 1u << i;
    }
    r->ds = ds_format;
    if (ri->pDepthAttachment) r->dview = ri->pDepthAttachment->imageView != VK_NULL_HANDLE, r->dload = (uint8_t)ri->pDepthAttachment->loadOp,
                              r->dstore = (uint32_t)ri->pDepthAttachment->storeOp;
    if (ri->pStencilAttachment) r->sview = ri->pStencilAttachment->imageView != VK_NULL_HANDLE,
                                r->sload = (uint8_t)ri->pStencilAttachment->loadOp, r->sstore = (uint32_t)ri->pStencilAttachment->storeOp;
    r->nfb = ring_next.set ? ring_next.nfb : -1;
    r->ninpl = ring_next.ninpl, r->dup_null = ring_next.dup_null;
    ring_next.set = false;
    r->state = 1;
    // (a color slot without a view - Vulkan allows it - logged: the first passes with slot 0 so, and a few others)
    static int nlog0, nlog;
    if (noview && ((noview & 1) ? nlog0++ < 8 : nlog++ < 8)) {
        char d[512];
        ring_describe(r, d, sizeof d);
        LOG("[vk] pass ring: color slots %#x without a view: %s\n", noview, d);
    }
    return r;
}

void vk_pass_ring_dump(void) {
    if (ring_on <= 0 || !ring_no) return;
    LOG("[vk] the last passes this thread began (%s), the oldest first:\n", g_vk.dyn_render ? "dynamic rendering" : "render passes");
    for (uint64_t i = ring_no > 8 ? ring_no - 8 : 0; i < ring_no; i++) {
        char d[512];
        const PassRec *r = &ring[i & 7];
        ring_describe(r, d, sizeof d);
        LOG("  %s%s\n", d, r->state == 1 ? " <- BEING BEGUN (in the driver)" : r->state == 3 ? " (not begun)" : "");
    }
}

// ---- begin / end
bool vk_begin_rendering_ex2(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                            VkSampleCountFlagBits samples, uint8_t roaa_mode, bool inputs) {
    PassRec *rec = pass_ring_on() ? ring_record(ri, colors, ds_format, samples) : NULL;
    if (g_vk.dyn_render) {
        vkCmdBeginRendering(cb, ri);
        if (rec) rec->state = 2;
        return true;
    }
    if (roaa_mode && !g_vk.classic_roaa) roaa_mode = VK_RP_ROAA_NONE;
    RpKey k;
    memset(&k, 0, sizeof k);
    k.roaa_mode = roaa_mode;
    k.inputs = roaa_mode == VK_RP_ROAA_NONE && inputs && vk_feedback_input_att();
    k.ncolor = ri->colorAttachmentCount > 8 ? 8 : ri->colorAttachmentCount;
    k.samples = samples ? samples : VK_SAMPLE_COUNT_1_BIT;
    VkImageView views[FB_VIEWS];
    VkClearValue clears[FB_VIEWS];
    uint32_t nv = 0;
    for (uint32_t i = 0; i < k.ncolor; i++) {
        const VkRenderingAttachmentInfo *a = &ri->pColorAttachments[i];
        if (!a->imageView || !colors || colors[i] == VK_FORMAT_UNDEFINED) continue;  // (unused slot)
        k.color[i] = colors[i];
        k.load[i] = a->loadOp, k.store[i] = a->storeOp, k.layout[i] = a->imageLayout;
        clears[nv] = a->clearValue;
        views[nv++] = a->imageView;
    }
    const VkRenderingAttachmentInfo *d = ri->pDepthAttachment && ri->pDepthAttachment->imageView ? ri->pDepthAttachment : NULL;
    const VkRenderingAttachmentInfo *s = ri->pStencilAttachment && ri->pStencilAttachment->imageView ? ri->pStencilAttachment : NULL;
    if ((d || s) && ds_format != VK_FORMAT_UNDEFINED) {
        const VkRenderingAttachmentInfo *a = d ? d : s;
        k.ds = ds_format, k.depth = d != NULL, k.stencil = s != NULL;
        if (d) k.load[8] = d->loadOp, k.store[8] = d->storeOp;
        if (s) k.sload = s->loadOp, k.sstore = s->storeOp;
        k.layout[8] = a->imageLayout;
        clears[nv] = a->clearValue;
        if (s) clears[nv].depthStencil.stencil = s->clearValue.depthStencil.stencil;
        views[nv++] = a->imageView;
    }
    uint32_t w = ri->renderArea.offset.x + ri->renderArea.extent.width, h = ri->renderArea.offset.y + ri->renderArea.extent.height;
    pthread_mutex_lock(&rp_lock);
    VkRenderPass rp = get_rp(&k);
    pthread_mutex_unlock(&rp_lock);
    bool made = false;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (rp) {
        pthread_mutex_lock(&fb_lock);
        fb = get_fb(rp, views, nv, w, h, &made);
        pthread_mutex_unlock(&fb_lock);
    }
    begun = fb != VK_NULL_HANDLE;
    if (!fb) {
        if (rec) rec->state = 3;
        cur_roaa_mode = 0;
        cur_subpass = 0;
        return false;
    }
    if (rec) rec->fb = (uint64_t)(uintptr_t)fb, rec->rp = (uint64_t)(uintptr_t)rp, rec->fbnew = made;
    cur_roaa_mode = roaa_mode;
    cur_subpass = 0;
    VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
                                .renderArea = ri->renderArea, .clearValueCount = nv, .pClearValues = clears};
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    if (rec) rec->state = 2;
    return true;
}

bool vk_begin_rendering_ex(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                           VkSampleCountFlagBits samples, uint8_t roaa_mode) {
    return vk_begin_rendering_ex2(cb, ri, colors, ds_format, samples, roaa_mode, false);
}

bool vk_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                        VkSampleCountFlagBits samples) {
    return vk_begin_rendering_ex2(cb, ri, colors, ds_format, samples, VK_RP_ROAA_NONE, false);
}

void vk_next_subpass(VkCommandBuffer cb) {
    if (!g_vk.dyn_render && begun && cur_roaa_mode == VK_RP_ROAA_SPLIT2 && cur_subpass == 0) {
        vkCmdNextSubpass(cb, VK_SUBPASS_CONTENTS_INLINE);
        cur_subpass = 1;
    }
}

bool vk_rendering_active(void) { return g_vk.dyn_render || begun; }

void vk_end_rendering(VkCommandBuffer cb) {
    if (g_vk.dyn_render) vkCmdEndRendering(cb);
    else if (begun) {
        if (cur_roaa_mode == VK_RP_ROAA_SPLIT2 && cur_subpass == 0)
            vkCmdNextSubpass(cb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cb);
    }
    begun = false;
    cur_roaa_mode = 0;
    cur_subpass = 0;
}
