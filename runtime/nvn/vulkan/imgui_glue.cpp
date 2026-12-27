// Dear ImGui's Vulkan backend on our device (start screen and in-game menu; both draw inside the window image's
// dynamic rendering begun by vk_frame_begin).
#include <math.h>
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include <vector>

extern "C" {
#include "vk.h"
#include "shaders.h"
#include "hdr_tonemap.h"
#include "../../settings.h"
}

static uint64_t g_imgui_vk_gen;
static struct { ImGuiContext *ctx; uint64_t gen; VkFormat fmt; uint8_t hdr_kind; float paper_white; } g_ctx_state[4];

static int find_ctx_slot(ImGuiContext *ctx) {
    int empty = -1;
    for (int i = 0; i < 4; i++) {
        if (g_ctx_state[i].ctx == ctx) return i;
        if (!g_ctx_state[i].ctx && empty < 0) empty = i;
    }
    return empty;
}

extern "C" void vk_imgui_backend_refresh(void) {
    g_imgui_vk_gen++;
}

static VkShaderModule select_imgui_frag_shader(void) {
    if (g_vk.hdr_swapchain_kind == VK_HDR_SC_HDR10_PQ)
        return vk_builtin_shader("imgui_hdr10.frag");
    if (g_vk.hdr_swapchain_kind == VK_HDR_SC_SCRGB)
        return vk_builtin_shader("imgui_scrgb.frag");
    return VK_NULL_HANDLE;
}

// Per ImGui context (the start screen and the in-game menu each have one, and the start screen comes back after an
// in-place reboot while the menu's context lives on): the backend keeps its data in the current context.
extern "C" bool vk_imgui_backend_init(void) {
    ImGuiContext *ctx = ImGui::GetCurrentContext();
    float pw = g_vk.hdr_applied_paper_white > 0.0f ? g_vk.hdr_applied_paper_white : settings_eff_hdr_paper_white();
#ifdef __ANDROID__
    if (g_vk.hdr_swapchain_kind == VK_HDR_SC_SCRGB) pw = 80.0f;  // Android scRGB uses 1.0 = SDR white (80 / 80)
#endif
    VkRenderPass rp = VK_NULL_HANDLE;
    if (!g_vk.dyn_render) {  // (no dynamic rendering: the window image's render pass, rpcompat.c)
        rp = vk_rp_compat(1, &g_vk.sc_format, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT);
        if (!rp) {
            LOG("[vk] ImGui Vulkan backend init failed: no compatible render pass\n");
            return false;
        }
    }
    VkShaderModule frag_mod = select_imgui_frag_shader();
    if (ImGui::GetIO().BackendRendererUserData) {
        int slot = find_ctx_slot(ctx);
        if (slot >= 0 && g_ctx_state[slot].fmt == g_vk.sc_format &&
            g_ctx_state[slot].hdr_kind == g_vk.hdr_swapchain_kind &&
            (g_vk.hdr_swapchain_kind == VK_HDR_SC_NONE || fabsf(g_ctx_state[slot].paper_white - pw) < 0.5f)) {
            return true;
        }
        extern void vk_frame_suspend(void);
        extern void vk_frame_resume(void);
        bool was_rendering = vk_rendering_active();
        if (was_rendering) vk_frame_suspend();
        vk_device_wait_idle_safe();
        ImGui_ImplVulkan_RebuildPipeline(rp, g_vk.sc_format, frag_mod, pw);
        if (was_rendering) vk_frame_resume();
        if (slot >= 0) {
            g_ctx_state[slot].ctx = ctx;
            g_ctx_state[slot].gen = g_imgui_vk_gen;
            g_ctx_state[slot].fmt = g_vk.sc_format;
            g_ctx_state[slot].hdr_kind = g_vk.hdr_swapchain_kind;
            g_ctx_state[slot].paper_white = pw;
        }
        return true;
    }
    ImGui_ImplVulkan_InitInfo ii = {};
#ifdef __ANDROID__
    ii.ApiVersion = g_vk.api;  // (below 1.3 it loads vkCmdBeginRenderingKHR: device.c COMPAT_EXT)
#else
    ii.ApiVersion = VK_API_VERSION_1_3;
#endif
    ii.Instance = g_vk.inst;
    ii.PhysicalDevice = g_vk.phys;
    ii.Device = g_vk.dev;
    ii.QueueFamily = g_vk.qfam;
    ii.Queue = g_vk.queue;
    // (a set per texture: font, start screen & menu pictures, touch controls art and up to ICON_CACHE_MAX item icons)
    ii.DescriptorPoolSize = 128;
    ii.MinImageCount = 2;
    ii.ImageCount = (g_vk.sc_count > 3 ? g_vk.sc_count : 3) + 1;  // vertex buffers rotate per image: cover frames in flight
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.PipelineCache = g_vk.pcache;
    ii.UseDynamicRendering = g_vk.dyn_render;
    ii.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_vk.sc_format;
    if (!g_vk.dyn_render)
        ii.RenderPass = rp;
    if (frag_mod != VK_NULL_HANDLE) {
        ii.CustomShaderModuleFrag = frag_mod;
        ii.HdrPaperWhiteNits = pw;
    }
    bool ok = ImGui_ImplVulkan_Init(&ii);
    if (!ok) LOG("[vk] ImGui Vulkan backend init failed\n");
    else {
        int slot = find_ctx_slot(ctx);
        if (slot >= 0) {
            g_ctx_state[slot].ctx = ctx;
            g_ctx_state[slot].gen = g_imgui_vk_gen;
            g_ctx_state[slot].fmt = g_vk.sc_format;
            g_ctx_state[slot].hdr_kind = g_vk.hdr_swapchain_kind;
            g_ctx_state[slot].paper_white = pw;
        }
    }
    return ok;
}

extern "C" void vk_imgui_backend_shutdown(void) {
    if (!ImGui::GetIO().BackendRendererUserData) return;
    ImGuiContext *ctx = ImGui::GetCurrentContext();
    for (int i = 0; i < 4; i++) {
        if (g_ctx_state[i].ctx == ctx) g_ctx_state[i] = {};
    }
    vk_device_wait_idle_safe();
    ImGui_ImplVulkan_Shutdown();
}

// An RGBA8 image for ImGui: its image, memory and view (NULL: failed, nothing left behind)
static VkDescriptorSet texture_rgba(const void *rgba, int w, int h, VkImage *img_out, VmaAllocation *mem_out, VkImageView *view_out) {
    if (!ImGui::GetIO().BackendRendererUserData) return VK_NULL_HANDLE;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {(uint32_t)w, (uint32_t)h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai = {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkImage img;
    VmaAllocation mem;
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, img, VK_IMAGE_ASPECT_COLOR_BIT);
    VkSpan s = vk_transient_copy(rgba, (uint64_t)w * h * 4, 16);
    VkBufferImageCopy rg = {};
    rg.bufferOffset = s.off;
    rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
    vkCmdCopyBufferToImage(cb, s.buf, img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &view) != VK_SUCCESS) {
        vk_defer_image(img, mem);
        return VK_NULL_HANDLE;
    }
    VkDescriptorSet ds = ImGui_ImplVulkan_AddTexture(vk_default_sampler(true), view, VK_IMAGE_LAYOUT_GENERAL);
    if (!ds) {
        vk_defer_view(view);
        vk_defer_image(img, mem);
        return VK_NULL_HANDLE;
    }
    if (img_out) *img_out = img, *mem_out = mem, *view_out = view;
    return ds;
}

// A static RGBA8 image for ImGui (start screen background). Returns the ImTextureID.
extern "C" uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h) {
    return (uint64_t)texture_rgba(rgba, w, h, NULL, NULL, NULL);
}

// Dynamic ImGui textures (touch controls' item icons): deferred destruction after in-flight frames complete.
namespace {
struct DynTex {
    VkDescriptorSet ds;
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    ImGuiContext *ctx;
    VkDevice dev;
    uint64_t bytes, seq;
};
std::vector<DynTex> dyn_live, dyn_dying;
uint64_t dyn_live_bytes, dyn_dying_bytes;
}  // namespace

extern "C" uint64_t vk_imgui_texture_rgba_dyn(const void *rgba, int w, int h) {
    if (dyn_live.size() + dyn_dying.size() >= 96) return 0;
    DynTex d = {};
    d.ds = texture_rgba(rgba, w, h, &d.img, &d.mem, &d.view);
    if (!d.ds) return 0;
    d.ctx = ImGui::GetCurrentContext();
    d.dev = g_vk.dev;
    d.bytes = (uint64_t)w * h * 4;
    dyn_live.push_back(d);
    dyn_live_bytes += d.bytes;
    return (uint64_t)d.ds;
}

extern "C" void vk_imgui_texture_drop(uint64_t id) {
    for (size_t i = 0; i < dyn_live.size(); i++) {
        if ((uint64_t)dyn_live[i].ds != id) continue;
        DynTex d = dyn_live[i];
        dyn_live[i] = dyn_live.back();
        dyn_live.pop_back();
        dyn_live_bytes -= d.bytes;
        d.seq = vk_pending_seq();
        dyn_dying.push_back(d);
        dyn_dying_bytes += d.bytes;
        return;
    }
}

extern "C" void vk_imgui_textures_collect(void) {
    if (dyn_dying.empty()) return;
    uint64_t done = vk_completed_seq();
    ImGuiContext *was = ImGui::GetCurrentContext();
    for (size_t i = 0; i < dyn_dying.size();) {
        DynTex &d = dyn_dying[i];
        if (d.seq > done) { i++; continue; }
        if (d.dev == g_vk.dev) {
            ImGui::SetCurrentContext(d.ctx);
            if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplVulkan_RemoveTexture(d.ds);
            vkDestroyImageView(g_vk.dev, d.view, NULL);
            vmaDestroyImage(g_vk.vma, d.img, d.mem);
        }
        dyn_dying_bytes -= d.bytes;
        dyn_dying[i] = dyn_dying.back();
        dyn_dying.pop_back();
    }
    ImGui::SetCurrentContext(was);
}

extern "C" void vk_imgui_textures_stats(uint32_t *live, uint64_t *live_bytes, uint32_t *dying, uint64_t *dying_bytes) {
    *live = (uint32_t)dyn_live.size(), *live_bytes = dyn_live_bytes;
    *dying = (uint32_t)dyn_dying.size(), *dying_bytes = dyn_dying_bytes;
}
