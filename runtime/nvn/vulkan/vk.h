// Vulkan backend for the NVN layer (Windows; macOS uses runtime/nvn/metal.m + renderer.m).
// Files: device.c (instance, window, swapchain, present, screenshots, ImGui hooks), textures.c (images, uploads,
// views), exec.c (command execution: passes, draws, clears, copies, compute), shaders.c (GLSL -> SPIR-V, programs,
// pipelines). Mirrors the Metal backend's behaviour; differences are noted where they happen.
//
// Synchronisation model: every image lives in VK_IMAGE_LAYOUT_GENERAL, and a full memory barrier separates
// render passes, copies and dispatches (Metal tracks these hazards itself). Submissions are numbered; a timeline
// semaphore signals each number, which is what NVN fences (renderer_fence_seq / renderer_wait_seq) wait for.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __ANDROID__
#include <volk.h>  // (the Vulkan functions come from the driver android_driver.c loads)
#else
#include <vulkan/vulkan.h>
#endif
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>  // (Debian / Ubuntu libvulkan-memory-allocator-dev)
#endif

#include "../nvn.h"
#include "../maxwell/shader.h"
#include "vk_divisor.h"

void vk_device_fault_report(void);
#include "watchdog.h"
#ifdef __ANDROID__
void vk_android_load(void);  // android_driver.c: the Vulkan driver (adrenotools / system) into volk
const char *vk_driver_rejected(void);  // (the chosen driver package the system's stood in for; "" none)
bool vk_driver_custom(void);           // (a driver the user chose runs, not the system's)
void vk_wait_ready(void);    // device.c: until the device exists (the window's thread makes it)
#endif
#define VK_CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { if (r_ == VK_ERROR_DEVICE_LOST) vk_device_fault_report(); \
    FATAL("%s failed: %d (%s:%d)\n", #x, r_, __FILE__, __LINE__); } } while (0)
// The most swapchain images the renderer keeps (one view and one present semaphore each): it asks for few, but drivers
// may make more - a Mali-G57's made 12 (issue #1)
#define VK_MAX_SWAP_IMAGES 16

typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    VmaAllocator vma;
    VkPhysicalDeviceProperties props;
    VkPipelineCache pcache;
    VkSemaphore timeline;      // value = last completed submission number
    VkCommandPool pool;        // render thread only
    bool custom_border, divisor, host_import, shader_int64;
    VkDivisorCaps divisor_caps;  // (vk_divisor.h: KHR / EXT / none, max divisor, non-zero firstInstance)
    bool lsfg_features, null_descriptors;  // (frame generation, lsfg/: what its shaders need, device.c)
    bool dyn_render;              // VK_KHR_dynamic_rendering in use; without it, classic render passes (rpcompat.c)
    bool sync2;                   // synchronization2 in use; without it, Vulkan 1.0 barriers (device.c sync1_*)
    bool eds;                     // extended dynamic state in use; without it, those states (and extended dynamic state
                                  // 2's) baked into pipelines (exec.c PipeKey.fx)
    bool eds2;                    // extended dynamic state 2 in use; without it, depth bias and primitive restart are
                                  // pipeline state (exec.c PipeKey.prim_restart)
    bool dyn_vi;                  // VK_EXT_vertex_input_dynamic_state in use: vertex attributes/bindings set dynamically
    bool vb_compact;              // (not dyn_vi) vertex bindings numbered without gaps (exec.c vb_slot): Huawei Maleoon, and drivers with 16 bindings (no ZERO_BINDING)
    bool classic_roaa;            // classic VkRenderPass multi-subpass + EXT_rasterization_order_attachment_access
    bool roaa_color;              // VK_EXT_rasterization_order_attachment_access color feature enabled
    bool subpass_merge_fb;        // VK_EXT_subpass_merge_feedback enabled
    bool mali_narrow_barriers;    // ARM Mali CSF: narrow pass-entry barriers and coalesce write-back barriers
#ifdef __ANDROID__
    bool mali_rp_merge_opt;       // !BC && ASTC: defer clears + suppress 3ms mid-pass split (LARECOMP_MALI_RP_MERGE_OPT)
    bool mali_rp_store_opt;       // !BC && ASTC && VK 1.3+: lookahead STORE_OP_NONE / DONT_CARE (LARECOMP_MALI_RP_STORE_OPT)
#endif
#ifdef __ANDROID__
    bool pipe_cache_ctrl;         // Vulkan 1.3 pipelineCreationCacheControl enabled for inline warm pipeline hits
    bool map_placed;              // VK_EXT_map_memory_placed: the guest heap mapped as GPU memory (exec.c vk_heap_place)
    bool mem_fd;                  // VK_KHR_external_memory_fd: the same through an exported file mapped there (vk_heap_place)
    bool mem_dmabuf;              // VK_EXT_external_memory_dma_buf: that file as a dma-buf, when the opaque one won't do
    uint64_t placed_align;
    bool exec_stats;              // (Android, LARECOMP_SHADER_STATS=1) the compiler's statistics of each pipeline, logged
    bool is_turnip;               // Mesa Turnip driver (VK_DRIVER_ID_MESA_TURNIP, device.c)
    uint32_t api;                 // the device's Vulkan version as used: 1.3, or 1.1 / 1.2 with extensions (device.c)
#endif
    // window
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkExtent2D sc_extent;
    uint32_t sc_count;
    VkImage sc_images[VK_MAX_SWAP_IMAGES];
    VkImageView sc_views[VK_MAX_SWAP_IMAGES];
} VkG;
extern VkG g_vk;
void vk_shader_build_report(const char *where);

// ---- rendering: dynamic rendering, or classic render passes without it (rpcompat.c)
// colors / ds_format: the attachments' view formats (VK_FORMAT_UNDEFINED: an unused slot), as the pipelines get them
bool vk_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                        VkSampleCountFlagBits samples);
bool vk_begin_rendering_ex(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                           VkSampleCountFlagBits samples, uint8_t roaa_mode);
bool vk_begin_rendering_ex2(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                            VkSampleCountFlagBits samples, uint8_t roaa_mode, bool inputs);
void vk_next_subpass(VkCommandBuffer cb);
void vk_end_rendering(VkCommandBuffer cb);
bool vk_rendering_active(void);
// The last passes this thread began, printed in a crash report (a crash in the driver's begin: #240, #301): on by
// default on Huawei Maleoon, LARECOMP_PASS_RING=1 / 0 anywhere. The note: what exec.c's next pass follows.
void vk_pass_ring_note(uint32_t dup_null, int nfeedback, int ninplace);
void vk_pass_ring_dump(void);
// A render pass a pipeline is made against (VK_NULL_HANDLE with dynamic rendering: VkPipelineRenderingCreateInfo then)
VkRenderPass vk_rp_compat(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples);
VkRenderPass vk_rp_compat_ex(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples,
                             uint8_t roaa_mode);
VkRenderPass vk_rp_compat_ex2(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples,
                              uint8_t roaa_mode, bool inputs);
void vk_rp_roaa_merge_stats(uint64_t *mode1_rps, uint64_t *mode2_merged, uint64_t *mode2_unmerged);
bool vk_feedback_input_att(void);  // (LARECOMP_FEEDBACK_INPUT_ATT=1, classic render passes only: rpcompat.c)
void vk_rp_forget_view(VkImageView v);  // (a view destroyed: the framebuffers holding it go)
void vk_rp_collect(uint64_t done_seq);
bool vk_pipeline_cache_save_checked(size_t *out_written);
void vk_pcache_flush_if_grown(void);
size_t vk_pipeline_cache_loaded_bytes(void);

// ---- submissions (exec.c)
// Work is recorded into the current command buffer; uploads go into a separate one that runs first.
VkCommandBuffer vk_cmd(void);         // current command buffer (outside any rendering unless exec.c began one)
VkCommandBuffer vk_upload_cmd(void);  // upload command buffer of the pending submission
uint64_t vk_pending_seq(void);        // number the pending submission will get
bool vk_seq_wait_helper(uint64_t seq); // from any thread, 0.2 s at most: whether the GPU has finished that submission
void vk_queue_lock(bool lock);        // around each use of g_vk.queue: S2NFG's present thread uses it too (device.c)
uint64_t vk_completed_seq(void);
void vk_wait_seq(uint64_t seq);
void vk_full_barrier(VkCommandBuffer cb);
void vk_end_pass(void);
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra);  // submit + one more cb (present)
#ifdef __ANDROID__
void vk_mali_rp_forget_image(VkImage img);
void vk_mali_rp_flush_clears_for(VkImage img);
bool vk_mali_rp_pop_color_clear_sub(VkImage img, uint32_t mip, uint32_t layer, VkClearColorValue *out_color);
#else
static inline void vk_mali_rp_forget_image(VkImage img) { (void)img; }
static inline void vk_mali_rp_flush_clears_for(VkImage img) { (void)img; }
static inline bool vk_mali_rp_pop_color_clear_sub(VkImage img, uint32_t mip, uint32_t layer, VkClearColorValue *out_color) {
    (void)img; (void)mip; (void)layer; (void)out_color; return false;
}
#endif

// Transient GPU-visible memory that lives until the submission it was allocated for completes.
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
VkSpan vk_transient(uint64_t size, uint64_t align);
VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align);
VkSpan vk_readback(uint64_t size);  // host-cached GPU -> CPU staging (read right after the copy completes)
void vk_readback_ready(uint64_t size);  // after the copy's submission is done, before the CPU reads it
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout);

// ---- textures (textures.c)
enum { RS_NONE = 0, RS_SCENE = 1, RS_OUT = 2 };  // render-target scale groups (textures.c)
typedef struct TexBackend {
    VkImage image;
    VmaAllocation mem;
    VkFormat format;
    VkImageViewType base_type;
    uint32_t width, height, depth, layers, levels, samples;
    VkImageAspectFlags aspect;
    bool can_input_att; // created with VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT (valid for subpassInput reads)
    bool gpu_owned, uploaded, dynamic;
    uint64_t data_hash, sample_hash, checked_frame, full_frame;
    uint32_t wgen, full_wgen;  // page write tracking generations (sampled/periodic and last full-hash check)
    uint8_t skip;   // guest levels left out at the top (half-size textures on low RAM: textures.c create_image)
    uint64_t discarded;  // (low RAM) guest bytes currently discarded via MADV_DONTNEED (0 if none; textures.c)
    uint64_t disc_hash;  // (discarded) the full hash of its memory right after: still that one = unchanged
    bool scalable, presented;
    uint8_t rs_group;  // RS_*: which output scale its allocation follows (textures.c)
    uint64_t touched_frame, frame_cleared;
    uint64_t rt_frame;  // the last frame a draw rendered into it, + 1 (0: never) - exec.c rt_one_off
    bool rt_oneoff;     // (that frame's draws into it: not drawn into the frame before)
    bool rt_often;      // (a depth map without colour: drawn into two frames in a row at some point - rt_depth_once)
    uint32_t level_gen;
    float sx, sy;
    void *pending_rgba;  // host-produced pixels (video) waiting to be uploaded on the render thread
    uint32_t pending_w, pending_h, pending_stride;
    uint8_t astc_bw, astc_bh;  // ASTC without GPU support: decoded to RGBA8 on upload (runtime/nvn/astc.c)
    bool astc_srgb;
    VkFormat bc_vf;  // (Android) a BC format the GPU lacks (Mali): decoded on upload into b->format (textures.c)
    uint8_t bc_astc_mode;  // (Android) VK_BC_ASTC_*: 0 decoded/native, 1 RGBA ASTC 4x4, 2 LA ASTC 4x4 (BC5_UNORM)
    struct BcShadow *bc_shadow;  // (bc_vf) drawn into through a view of the block's size: the blocks (textures.c)
    VkFormat view_alt;  // (a render target made without MUTABLE_FORMAT: textures.c rt_formats) the one other format its
    bool fixed_fmt;     // views may have - its sRGB / UNORM twin, or none
    int tp;              // runtime/nvn/texpatch.c: 0 not checked yet, -1 none, else known UI texture + 1
    uint32_t tp_gen;     // texpatch_generation() it was last uploaded with
    int reg;  // slot in textures.c's live list + 1 (a reboot destroys them all)
    uint16_t view_slots[4];  // the view_tab slots this texture's views went into (textures.c views_forget)
    uint8_t view_count;      // 0..4 of them; 5: more than that - views_forget scans the table
    uint8_t check_suspect;  // (textures.c tcheck_main) helper thread found sample differing (__atomic builtins)
} TexBackend;

TexBackend *vk_tex(NvnTexture *t, bool for_render);  // backend image (uploads CPU contents unless for_render)
void vk_tex_upload_for_mips(NvnTexture *t);  // (drawn into at a level past 0: the CPU's contents first, if never uploaded)
bool vk_tex_upload_for_load(NvnTexture *t);  // (write-back target before gpu_owned LOAD_OP_LOAD: CPU contents synced)
VkFormat vk_format(uint32_t nvn_format);
bool vk_format_alpha_one(uint32_t nvn_format);
bool renderer_texture_scalable(NvnTexture *t);
uint8_t vk_texture_scale_group(NvnTexture *t);
void vk_make_scalable_like(NvnTexture *t, NvnTexture *like);  // (a pass's attachment the size of a scaled one)
void renderer_get_scene_scale(float *sx, float *sy);
void renderer_set_scene_scale(float sx, float sy);
// View of t (optionally through an NVN texture view) for rendering or sampling.
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype);
VkFormat vk_view_format(const NvnTexture *t, const TexBackend *b, const NvnTextureView *v);
VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect);
VkImageView vk_dummy_view(int textype);
#ifdef __ANDROID__
// A render target view of a CPU-decoded BC texture in a format of the block's size (GPU compression): a view of its
// shadow image (*fmt, *w x *h: that format and level extent), else VK_NULL_HANDLE. vk_bc_shadows_resolve: the blocks
// drawn decoded into the textures, but those the next pass draws into in their shadow's format (targets through
// views[i] when has_view[i]; outside any pass, before anything reads them; waits for the GPU).
VkImageView vk_bc_shadow_view(NvnTexture *t, const NvnTextureView *v, VkFormat *fmt, uint32_t *w, uint32_t *h);
void vk_bc_shadows_resolve(NvnTexture *const *targets, const NvnTextureView *views, const uint8_t *has_view, int ntargets);
// Buffer -> texture copy into a CPU-emulated BC texture: decodes/transcodes guest BC blocks into b->format.
VkSpan vk_bc_decode_copy(const TexBackend *b, const uint8_t *src, uint64_t row, uint64_t img, uint32_t wb, uint32_t hb, uint32_t nz,
                         uint32_t bsize);
#endif
VkFormat vk_sampled_format(NvnTexture *t, const NvnTextureView *v, bool has_view);
bool vk_view_is_identity_swizzle(const NvnTexture *t, const NvnTextureView *v, bool has_view);
bool vk_tex_can_input_att(const NvnTexture *t);
bool vk_format_filters_linear(VkFormat f);
bool vk_format_is_int(VkFormat f);
bool vk_any_format_no_linear(void);
VkSampler vk_sampler(NvnSamplerDesc *d);
VkSampler vk_sampler_plain(NvnSamplerDesc *d);  // (the same without depth comparison: for non-shadow lookups)
VkSampler vk_sampler_nearest(NvnSamplerDesc *d, bool compare);
VkSampler vk_default_sampler(bool linear);
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect);
// Destruction once every submission that may use the object has completed.
void vk_defer_image(VkImage img, VmaAllocation mem);
VkImageView vk_create_temp_view(VkImage img, VkFormat fmt, uint32_t lv, uint32_t ly, VkImageAspectFlags aspect);
void vk_defer_view(VkImageView v);
void vk_views_forget(TexBackend *b);  // drop (deferred) the cached views of an image being replaced
uint64_t vk_frame_counter(void);

// ---- shaders / pipelines (shaders.c)
VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);  // NULL on failure (logged)
VkShaderModule vk_builtin_shader(const char *name);  // internal shaders (clear, copy, present)

// ---- device / window (device.c)
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);
#ifdef __ANDROID__
bool vk_driver_is_mali(void);

// The game's 16-bit depth (NVN D16, format 0x32) kept as D32 or X8_D24 (textures.c depth16): 4 bytes a texel here, 2 in
// the game's memory - converted on the way in and out (uploads, copies to and from buffers)
static inline bool vk_depth16_wide(uint32_t nvn_format, VkFormat f) {
    return nvn_format == 0x32 && (f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32);
}
static inline uint32_t vk_depth16_out(uint16_t v, VkFormat f) {  // the game's value -> the wide texel
    if (f == VK_FORMAT_X8_D24_UNORM_PACK32) return (uint32_t)(((uint64_t)v * 0xFFFFFFu + 0x7FFFu) / 0xFFFFu);
    float d = (float)v / 65535.0f;
    uint32_t u;
    __builtin_memcpy(&u, &d, 4);
    return u;
}
static inline uint16_t vk_depth16_in(uint32_t u, VkFormat f) {  // the wide texel -> the game's value
    if (f == VK_FORMAT_X8_D24_UNORM_PACK32) return (uint16_t)(((uint64_t)(u & 0xFFFFFFu) * 0xFFFFu + 0x7FFFFFu) / 0xFFFFFFu);
    float d;
    __builtin_memcpy(&d, &u, 4);
    if (!(d >= 0.0f)) d = 0.0f;
    if (d > 1.0f) d = 1.0f;
    return (uint16_t)(d * 65535.0f + 0.5f);
}
bool vk_slot_async_default(void);
#endif

#ifdef __ANDROID__
// (device.c) FPCR 0 for the driver's compiler: vk_fp_host returns the caller's (0: nothing to put back), vk_fp_put puts
// it back; vk_fp_thread at the start of a host thread made from a game thread (it inherited the game's flush-to-zero)
uint64_t vk_fp_host(const char *where);
void vk_fp_put(uint64_t v);
void vk_fp_thread(const char *name);
#endif
