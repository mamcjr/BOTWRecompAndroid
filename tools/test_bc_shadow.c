// BC textures drawn into as blocks without BC on the GPU (runtime/nvn/vulkan/textures.c: shadow images, decoded after
// the draws): what was drawn into a shadow is decoded before the shadow goes, and a new shadow holds the texture's
// blocks before the first draw. Includes the implementation, the Vulkan work stubbed and counted. TEXTURES_C: another
// textures.c to test (the same checks on an older version).
#include <stdio.h>
#ifndef TEXTURES_C
#define TEXTURES_C "../runtime/nvn/vulkan/textures.c"
#endif
#include TEXTURES_C
#include "../runtime/nvn/tegra.c"
#include "../runtime/settings.h"

// ---- the rest of the runtime, as far as the shadows reach it
VkG g_vk;
Settings g_settings;  // (depth16: the 16-bit depth setting)
float settings_eff_ssao_scale(void) { return 1.0f; }
int settings_eff_aniso_override(void) { return 0; }
bool settings_eff_lod_bias_ultra(void) { return false; }
#ifdef __ANDROID__
bool g_benchmark;
_Atomic uint64_t g_bench_perf[BP_COUNT];
uint64_t plat_now_ns(void) { return 1; }
WdMark vk_wd_enter(uint32_t stage, uint64_t arg) { (void)stage, (void)arg; return (WdMark){0}; }
void vk_wd_leave(WdMark m) { (void)m; }
#ifndef LARECOMP_LINK_ASTC_PACK
AstcPack *vk_astc_pack_global(void) { return NULL; }
bool vk_astc_pack_bc1_large_enabled(void) { return false; }
bool astc_pack_format_eligible(uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool e, bool *f) { (void)a;(void)b;(void)c;(void)d;(void)e; if (f) *f = false; return false; }
void astc_pack_make_key(uint32_t a, uint32_t b, uint8_t c, uint32_t d, uint32_t e, const uint8_t *f, size_t g, uint64_t *h, uint64_t *i) { (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g; if (h) *h = 0; if (i) *i = 0; }
bool astc_pack_lookup(AstcPack *p, uint64_t a, uint64_t b, void *c, size_t d) { (void)p;(void)a;(void)b;(void)c;(void)d; return false; }
bool astc_pack_can_enqueue(AstcPack *p, size_t n) { (void)p;(void)n; return false; }
bool astc_pack_enqueue_owned(AstcPack *p, uint64_t a, uint64_t b, uint8_t *c, size_t d, bool e) { (void)p;(void)a;(void)b;(void)d;(void)e; free(c); return false; }
bool astc_pack_enqueue(AstcPack *p, uint64_t a, uint64_t b, const void *c, size_t d, bool e) { (void)p;(void)a;(void)b;(void)c;(void)d;(void)e; return false; }
#endif
#endif
void rt_fatal_trace(void) { abort(); }
static uint8_t staging[1 << 20];
static uint8_t readback_buf[1 << 20];
static int readback_allocs, flushes, dispatches, dispatch_gx[32], dispatch_gy[32], dispatch_gz[32];
static uint32_t last_push_u32[32][4], last_b2i_rowlen, last_b2i_imgh, last_b2i_w, last_b2i_h, last_b2i_n, all_cmds_barriers, barrier_count;
static VkImageUsageFlags last_shadow_usage;
static VkImage watch_dst2;
VkSpan vk_transient(uint64_t size, uint64_t align) { (void)size, (void)align; return (VkSpan){VK_NULL_HANDLE, 0, staging}; }
VkSpan vk_readback(uint64_t size) { (void)size; readback_allocs++; return (VkSpan){VK_NULL_HANDLE, 0, readback_buf}; }
void vk_readback_ready(uint64_t size) { (void)size; }
VkCommandBuffer vk_cmd(void) { return VK_NULL_HANDLE; }
VkCommandBuffer vk_upload_cmd(void) { return VK_NULL_HANDLE; }
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) { (void)l; static uintptr_t s; return (VkDescriptorSet)(0x80000u + ++s); }
void vk_full_barrier(VkCommandBuffer cb) { (void)cb; }
void vk_end_pass(void) {}
void renderer_flush(void) { flushes++; }
uint64_t vk_pending_seq(void) { return 1; }
uint64_t vk_frame_counter(void) { return 1; }
void vk_rp_forget_view(VkImageView v) { (void)v; }
static int bc3_transcodes, bc5_transcodes;
static VkComponentMapping last_view_swizzle;
static VkFormat last_view_fmt;
#ifdef __ANDROID__
void vk_mali_rp_forget_image(VkImage img) { (void)img; }
void vk_mali_rp_flush_clears_for(VkImage img) { (void)img; }
#endif
void bc1_to_astc(const uint8_t *bc1, uint8_t *astc, uint64_t n) { (void)bc1, (void)astc, (void)n; }
void bc3_to_astc(const uint8_t *bc3, uint8_t *astc, uint64_t n) { (void)bc3, (void)astc, (void)n; bc3_transcodes++; }
void bc5_unorm_to_astc_la(const uint8_t *bc5, uint8_t *astc, uint64_t n) { (void)bc5, (void)astc, (void)n; bc5_transcodes++; }
static const FormatInfo bc4 = {.bw = 4, .bh = 4, .bpb = 8}, texel8 = {.bw = 1, .bh = 1, .bpb = 8}, texel16 = {.bw = 1, .bh = 1, .bpb = 16};
void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv) { (void)img, (void)w, (void)h, (void)lv; }
bool vk_driver_is_qualcomm(void) { return false; }
bool vk_driver_is_panvk(void) { return false; }
uint64_t SDL_GetTicksNS(void) { return 0; }
uint64_t prof_views_created;
const FormatInfo *nvn_format_info(uint32_t f) { return f == 0x49 ? &bc4 : f == 0x2F ? &texel16 : &texel8; }

static NvnTexture tex;
static TexBackend be;
static int images, readbacks, readback_regions, uploads, fills, image_copies, image_copy_regions;
static uint64_t filled_blocks, image_extent[3];
VkResult vmaCreateImage(VmaAllocator a, const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, VkImage *img,
                        VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)a, (void)ai, (void)info;
    images++;
    last_shadow_usage = ci->usage;
    image_extent[0] = ci->extent.width, image_extent[1] = ci->extent.height, image_extent[2] = ci->extent.depth;
    *img = (VkImage)(uintptr_t)(0x100 + images);
    *mem = (VmaAllocation)(uintptr_t)(0x100 + images);
    return VK_SUCCESS;
}
void vmaDestroyImage(VmaAllocator a, VkImage img, VmaAllocation mem) { (void)a, (void)img, (void)mem; }
static VKAPI_ATTR void VKAPI_CALL copy_i2b(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) {
    (void)cb, (void)i, (void)l, (void)b, (void)r;
    readbacks++, readback_regions += (int)n;
}
static VKAPI_ATTR void VKAPI_CALL copy_b2i(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    (void)cb, (void)l, (void)b;
    if (i == be.image || (watch_dst2 && i == watch_dst2)) {
        uploads += (int)n;
        last_b2i_n = n;
        if (n) {
            last_b2i_rowlen = r[0].bufferRowLength;
            last_b2i_imgh = r[0].bufferImageHeight;
            last_b2i_w = r[0].imageExtent.width;
            last_b2i_h = r[0].imageExtent.height;
        }
        return;
    }  // (decoded blocks into the texture's own image)
    fills += (int)n;  // (blocks into a shadow)
    for (uint32_t k = 0; k < n; k++) filled_blocks += (uint64_t)r[k].imageExtent.width * r[k].imageExtent.height * r[k].imageExtent.depth;
}
static VKAPI_ATTR void VKAPI_CALL copy_i2i(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n,
                                           const VkImageCopy *r) {
    (void)cb, (void)s, (void)sl, (void)d, (void)dl, (void)r;
    image_copies++, image_copy_regions += (int)n;
}
static VKAPI_ATTR void VKAPI_CALL barrier2(VkCommandBuffer cb, const VkDependencyInfo *d) {
    (void)cb;
    barrier_count++;
    for (uint32_t i = 0; d && i < d->memoryBarrierCount; i++) {
        const VkMemoryBarrier2 *mb = &d->pMemoryBarriers[i];
        if ((mb->srcStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ||
            (mb->dstStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ||
            (mb->srcAccessMask & (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)) ||
            (mb->dstAccessMask & (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)))
            all_cmds_barriers++;
    }
}
static VkResult mock_create_buf(VmaAllocator a, const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai,
                                VkBuffer *b, VmaAllocation *m, VmaAllocationInfo *in) {
    (void)a, (void)bi, (void)ai, (void)in;
    static uintptr_t n;
    *b = (VkBuffer)(0x20000 + ++n);
    *m = (VmaAllocation)(0x20000 + n);
    return VK_SUCCESS;
}
VkResult vmaCreateBuffer(VmaAllocator a, const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, VkBuffer *b,
                         VmaAllocation *m, VmaAllocationInfo *in) {
    return mock_create_buf(a, bi, ai, b, m, in);
}
void vmaDestroyBuffer(VmaAllocator a, VkBuffer b, VmaAllocation m) { (void)a, (void)b, (void)m; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_dsl(VkDevice d, const VkDescriptorSetLayoutCreateInfo *c, const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) {
    (void)d, (void)c, (void)a; *l = (VkDescriptorSetLayout)(uintptr_t)0x30001; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mock_ddsl(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)d, (void)l, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_pl(VkDevice d, const VkPipelineLayoutCreateInfo *c, const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)d, (void)c, (void)a; *l = (VkPipelineLayout)(uintptr_t)0x30002; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mock_dpl(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)d, (void)l, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_smp(VkDevice d, const VkSamplerCreateInfo *c, const VkAllocationCallbacks *a, VkSampler *s) {
    (void)d, (void)c, (void)a; *s = (VkSampler)(uintptr_t)0x30003; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mock_dsmp(VkDevice d, VkSampler s, const VkAllocationCallbacks *a) { (void)d, (void)s, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_sm(VkDevice d, const VkShaderModuleCreateInfo *c, const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d, (void)c, (void)a; *m = (VkShaderModule)(uintptr_t)0x30004; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mock_dsm(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)d, (void)m, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_cp(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *c, const VkAllocationCallbacks *a, VkPipeline *p) {
    (void)d, (void)pc, (void)c, (void)a; for (uint32_t i = 0; i < n; i++) p[i] = (VkPipeline)(uintptr_t)0x30005; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mock_dp(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)d, (void)p, (void)a; }
static VKAPI_ATTR void VKAPI_CALL mock_uds(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    (void)d, (void)nw, (void)w, (void)nc, (void)c;
}
static VKAPI_ATTR void VKAPI_CALL mock_bp(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) { (void)cb, (void)bp, (void)p; }
static VKAPI_ATTR void VKAPI_CALL mock_bds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t f, uint32_t n, const VkDescriptorSet *s, uint32_t nd, const uint32_t *doff) {
    (void)cb, (void)bp, (void)l, (void)f, (void)n, (void)s, (void)nd, (void)doff;
}
static VKAPI_ATTR void VKAPI_CALL mock_pc(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t off, uint32_t sz, const void *v) {
    (void)cb, (void)l, (void)st, (void)off;
    if (dispatches < 32 && v && sz >= 16) memcpy(last_push_u32[dispatches], v, 16);
}
static VKAPI_ATTR void VKAPI_CALL mock_disp(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    (void)cb;
    if (dispatches < 32) { dispatch_gx[dispatches] = (int)x; dispatch_gy[dispatches] = (int)y; dispatch_gz[dispatches] = (int)z; }
    dispatches++;
}
static VKAPI_ATTR VkResult VKAPI_CALL create_view(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v) {
    (void)d, (void)a;
    last_view_swizzle = ci->components;
    last_view_fmt = ci->format;
    static uintptr_t n;
    *v = (VkImageView)(0x10000 + ++n);
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_view(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { (void)d, (void)v, (void)a; }
static VKAPI_ATTR void VKAPI_CALL get_fmt_props(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p) {
    (void)pd, (void)f;
    *p = (VkFormatProperties){
        .optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,
    };
}
PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer = copy_i2b;
PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = copy_b2i;
PFN_vkCmdCopyImage vkCmdCopyImage = copy_i2i;
PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2 = barrier2;
PFN_vkCreateImageView vkCreateImageView = create_view;
PFN_vkDestroyImageView vkDestroyImageView = destroy_view;
PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = get_fmt_props;
PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = mock_dsl;
PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout = mock_ddsl;
PFN_vkCreatePipelineLayout vkCreatePipelineLayout = mock_pl;
PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout = mock_dpl;
PFN_vkCreateSampler vkCreateSampler = mock_smp;
PFN_vkDestroySampler vkDestroySampler = mock_dsmp;
PFN_vkCreateShaderModule vkCreateShaderModule = mock_sm;
PFN_vkDestroyShaderModule vkDestroyShaderModule = mock_dsm;
PFN_vkCreateComputePipelines vkCreateComputePipelines = mock_cp;
PFN_vkDestroyPipeline vkDestroyPipeline = mock_dp;
PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets = mock_uds;
PFN_vkCmdBindPipeline vkCmdBindPipeline = mock_bp;
PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets = mock_bds;
PFN_vkCmdPushConstants vkCmdPushConstants = mock_pc;
PFN_vkCmdDispatch vkCmdDispatch = mock_disp;

static int failures;
static void check(const char *name, bool ok) {
    printf("%s %s (shadows %d, last %llux%llux%llu, readbacks %d of %d regions, uploads %d, shadow fills %d of %llu blocks, shadow copies %d of %d levels)\n",
           ok ? "ok  " : "FAIL", name, images, (unsigned long long)image_extent[0], (unsigned long long)image_extent[1],
           (unsigned long long)image_extent[2], readbacks, readback_regions, uploads, fills, (unsigned long long)filled_blocks,
           image_copies, image_copy_regions);
    failures += !ok;
}

// A 32x32x32 BC4 volume (6 levels) in guest memory, decoded into R8 (bc_vf), as BOTW's dissolve noise.
static uint8_t guest[1 << 20];
static void outside(void);
static void setup(void) {
    if (tex.backend) outside();  // (the previous case's shadows decoded: off the dirty list)
    memset(&tex, 0, sizeof tex), memset(&be, 0, sizeof be);
    tex.width = tex.height = tex.depth = 32, tex.format = 0x49, tex.backend = &be, tex.addr = (uintptr_t)guest;
    tex.layout = (TexLayout){.width = 32, .height = 32, .depth = 32, .layers = 1, .levels = 6, .fmt = &bc4};
    tegra_layout_init(&tex.layout);
    be.bc_vf = VK_FORMAT_BC4_UNORM_BLOCK, be.format = VK_FORMAT_R8_UNORM, be.base_type = VK_IMAGE_VIEW_TYPE_3D;
    be.width = be.height = be.depth = 32, be.layers = 1, be.levels = 6, be.samples = 1, be.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    images = readbacks = readback_regions = uploads = fills = image_copies = image_copy_regions = 0;
    readback_allocs = flushes = dispatches = all_cmds_barriers = barrier_count = 0;
    last_b2i_rowlen = last_b2i_imgh = last_b2i_w = last_b2i_h = last_b2i_n = 0;
    last_shadow_usage = 0;
    watch_dst2 = VK_NULL_HANDLE;
    filled_blocks = 0;
}

static VkImageView draw(uint16_t fmt, uint8_t level) {  // a pass drawing into `level` through a view of nvn format fmt
    NvnTexture *targets[1] = {&tex};
    NvnTextureView v = {.format = fmt, .setmask = 4 | 1, .base_level = level};
#ifdef OLD_RESOLVE_API
    vk_bc_shadows_resolve(targets, 1);
#else
    uint8_t has = 1;
    vk_bc_shadows_resolve(targets, &v, &has, 1);
#endif
    VkFormat f;
    uint32_t w, h;
    return vk_bc_shadow_view(&tex, &v, &f, &w, &h);
}

static void outside(void) {  // anything outside a pass
#ifdef OLD_RESOLVE_API
    vk_bc_shadows_resolve(NULL, 0);
#else
    vk_bc_shadows_resolve(NULL, NULL, NULL, 0);
#endif
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);  // (a crash keeps what was printed)
    setenv("LARECOMP_3D_RT", "2", 1);  // (3D targets at every level: the dissolve volume's mips are drawn)
    // P1: level 0 drawn as RGBA16_UINT, then level 1 as RG32_UINT (another 8-byte format): level 0's blocks are decoded
    // before its shadow goes, and level 1's afterwards
    setup();
    draw(0x2C, 0);
    draw(0x17, 1);
    check("P1: format change after a draw: level 0 decoded first", readbacks == 1);
    outside();
    check("P1: then level 1 decoded", readbacks == 2);
    // control: the same format in both passes - one shadow, both levels decoded together outside the passes
    setup();
    draw(0x2C, 0);
    draw(0x2C, 1);
    check("control: same format - nothing decoded between the passes", readbacks == 0 && images == 1);
    outside();
    check("control: both levels decoded together", readbacks == 1 && readback_regions == 2);  // (a slice each)
    // a pass in the shadow's format through a view that draws without a shadow (here: a level past the texture's):
    // the shadow is decoded first, the pass drawing into the decoded image itself
    setup();
    draw(0x2C, 0);
    draw(0x2C, 7);
    check("P1: same format, view without a shadow: decoded first", readbacks == 1);
    // P2: a new shadow holds the texture's blocks before the first draw (a draw may cover part of a slice; the whole
    // slice is decoded): every level's blocks from guest memory - 8x8x32 + 4x4x16 + 2x2x8 + 1x1x4 + 1x1x2 + 1x1x1
    setup();
    draw(0x2C, 1);
    check("P2: new shadow filled from guest memory, all 6 levels", fills == 6 && filled_blocks == 2048 + 256 + 32 + 4 + 2 + 1);
    outside();
    draw(0x17, 2);  // another format: the old shadow's blocks (level 1 drawn since) go into the new one
    check("P2: a shadow in another format takes the old one's blocks", image_copies == 1 && image_copy_regions == 6 && fills == 6);
    // P3: the shadow's level 0 as small as its levels allow - the 32x32x32 volume's 8x8 blocks (not 32x32); a 2048x16
    // texture with 12 levels: 512x4 blocks, widened to 2048 for the level count (not 2048x2048); 20x20 with 5 levels
    setup();
    draw(0x2C, 0);
    check("P3: 32x32x32, 6 levels: shadow 8x8x32", image_extent[0] == 8 && image_extent[1] == 8 && image_extent[2] == 32);
    setup();
    tex.width = be.width = 2048, tex.height = be.height = 16, tex.depth = be.depth = 1, be.levels = 12;
    be.base_type = VK_IMAGE_VIEW_TYPE_2D;
    tex.layout = (TexLayout){.width = 2048, .height = 16, .depth = 1, .layers = 1, .levels = 12, .fmt = &bc4};
    tegra_layout_init(&tex.layout);
    draw(0x2C, 0);
    check("P3: 2048x16, 12 levels: shadow 2048x4", image_extent[0] == 2048 && image_extent[1] == 4 && image_extent[2] == 1);
    setup();
    tex.width = be.width = 20, tex.height = be.height = 20, tex.depth = be.depth = 1, be.levels = 5;
    be.base_type = VK_IMAGE_VIEW_TYPE_2D;
    tex.layout = (TexLayout){.width = 20, .height = 20, .depth = 1, .layers = 1, .levels = 5, .fmt = &bc4};
    tegra_layout_init(&tex.layout);
    draw(0x2C, 0);
    check("P3: 20x20, 5 levels: shadow 16x8", image_extent[0] == 16 && image_extent[1] == 8 && image_extent[2] == 1);
    {   // Overflow guard: pitch64 > INT_MAX logs once and returns without writing out.
        uint8_t sentinel[64];
        memset(sentinel, 0xA5, sizeof sentinel);
        uint8_t block[16] = {0};
        bc_decode_rows(VK_FORMAT_BC7_UNORM_BLOCK, block, UINT32_MAX / 4u, 0, 1, 16, sentinel, 4);
        bool clean = true;
        for (size_t i = 0; i < sizeof sentinel; i++) clean &= sentinel[i] == 0xA5;
        check("bc_decode_rows pitch64 overflow guard returns without writing", clean);
    }
#ifdef __ANDROID__
    {   // BC3 and BC5_UNORM ASTC shadow resolve dispatches respective transcoders; BC5 LA view remaps swizzle.
        static const FormatInfo bc16 = {.bw = 4, .bh = 4, .bpb = 16};
        setup();
        tex.depth = be.depth = 1; tex.levels = be.levels = 1; tex.format = 0x4B;
        be.base_type = VK_IMAGE_VIEW_TYPE_2D;
        tex.layout = (TexLayout){.width = 32, .height = 32, .depth = 1, .layers = 1, .levels = 1, .fmt = &bc16};
        tegra_layout_init(&tex.layout);
        be.bc_vf = VK_FORMAT_BC5_UNORM_BLOCK; be.bc_astc_mode = VK_BC_ASTC_LA;
        be.format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        bc3_transcodes = bc5_transcodes = 0;
        setenv("LARECOMP_BC_PARALLEL", "0", 1);
        draw(0x2F, 0);
        outside();
        check("BC5_UNORM shadow resolve invokes bc5_unorm_to_astc_la", bc5_transcodes == 1 && uploads == 1);

        VkComponentMapping la_sw = vk_bc5_la_remap_swizzle((VkComponentMapping){
            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY});
        vk_image_view(&be, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 0, 1, 0, 1, la_sw, VK_IMAGE_ASPECT_COLOR_BIT);
        check("BC5_UNORM LA view expands IDENTITY to (R, A, ZERO, ONE)",
              last_view_swizzle.r == VK_COMPONENT_SWIZZLE_R && last_view_swizzle.g == VK_COMPONENT_SWIZZLE_A &&
              last_view_swizzle.b == VK_COMPONENT_SWIZZLE_ZERO && last_view_swizzle.a == VK_COMPONENT_SWIZZLE_ONE &&
              last_view_fmt == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
        vk_views_forget(&be);

        setup();
        tex.depth = be.depth = 1; tex.levels = be.levels = 1; tex.format = 0x44;
        be.base_type = VK_IMAGE_VIEW_TYPE_2D;
        tex.layout = (TexLayout){.width = 32, .height = 32, .depth = 1, .layers = 1, .levels = 1, .fmt = &bc16};
        tegra_layout_init(&tex.layout);
        be.bc_vf = VK_FORMAT_BC3_UNORM_BLOCK; be.bc_astc_mode = VK_BC_ASTC_RGBA;
        be.format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        bc3_transcodes = bc5_transcodes = 0;
        draw(0x2F, 0);
        outside();
        check("BC3 shadow resolve invokes bc3_to_astc", bc3_transcodes == 1 && uploads == 1);
        vk_views_forget(&be);

        // GPU compute BC4 shader integer-math bit-exact parity check against bcdec_bc4(..., 0):
        uint32_t rng = 0x13572468u;
        bool bc4_math_ok = true;
        static const uint8_t edge[6][2] = {{0, 0}, {255, 255}, {0, 255}, {255, 0}, {1, 0}, {128, 127}};
        for (int tc = 0; tc < 206 && bc4_math_ok; tc++) {
            uint8_t blk[8], ref[16];
            for (int k = 0; k < 8; k++) { rng = rng * 1664525u + 1013904223u; blk[k] = (uint8_t)(rng >> 24); }
            if (tc < 6) { blk[0] = edge[tc][0]; blk[1] = edge[tc][1]; }
            bcdec_bc4(blk, ref, 4, 0);
            for (uint32_t mode = 0; mode < 2; mode++) {
                uint32_t w0, w1;
                if (mode == 0) {
                    uint32_t tx = (uint32_t)blk[0] | ((uint32_t)blk[1] << 8);
                    uint32_t ty = (uint32_t)blk[2] | ((uint32_t)blk[3] << 8);
                    uint32_t tz = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8);
                    uint32_t tw = (uint32_t)blk[6] | ((uint32_t)blk[7] << 8);
                    w0 = (tx & 0xFFFFu) | ((ty & 0xFFFFu) << 16u);
                    w1 = (tz & 0xFFFFu) | ((tw & 0xFFFFu) << 16u);
                } else {
                    memcpy(&w0, blk, 4);
                    memcpy(&w1, blk + 4, 4);
                }
                uint32_t a0 = w0 & 0xFFu, a1 = (w0 >> 8u) & 0xFFu, pal[8];
                pal[0] = a0; pal[1] = a1;
                if (a0 > a1) {
                    pal[2] = (56173u * a0 +  9363u * a1 + 32768u) >> 16u;
                    pal[3] = (46812u * a0 + 18724u * a1 + 32768u) >> 16u;
                    pal[4] = (37450u * a0 + 28086u * a1 + 32768u) >> 16u;
                    pal[5] = (28086u * a0 + 37450u * a1 + 32768u) >> 16u;
                    pal[6] = (18724u * a0 + 46812u * a1 + 32768u) >> 16u;
                    pal[7] = ( 9363u * a0 + 56173u * a1 + 32768u) >> 16u;
                } else {
                    pal[2] = (52429u * a0 + 13107u * a1 + 32768u) >> 16u;
                    pal[3] = (39321u * a0 + 26215u * a1 + 32768u) >> 16u;
                    pal[4] = (26215u * a0 + 39321u * a1 + 32768u) >> 16u;
                    pal[5] = (13107u * a0 + 52429u * a1 + 32768u) >> 16u;
                    pal[6] = 0u; pal[7] = 255u;
                }
                uint32_t idx_lo = (w0 >> 16u) | (w1 << 16u), idx_hi = w1 >> 16u;
                uint32_t rows[4] = {
                    pal[idx_lo & 7u] | (pal[(idx_lo >> 3u) & 7u] << 8u) | (pal[(idx_lo >> 6u) & 7u] << 16u) | (pal[(idx_lo >> 9u) & 7u] << 24u),
                    pal[(idx_lo >> 12u) & 7u] | (pal[(idx_lo >> 15u) & 7u] << 8u) | (pal[(idx_lo >> 18u) & 7u] << 16u) | (pal[(idx_lo >> 21u) & 7u] << 24u),
                    pal[(idx_lo >> 24u) & 7u] | (pal[(idx_lo >> 27u) & 7u] << 8u) | (pal[((idx_lo >> 30u) & 3u) | ((idx_hi & 1u) << 2u)] << 16u) | (pal[(idx_hi >> 1u) & 7u] << 24u),
                    pal[(idx_hi >> 4u) & 7u] | (pal[(idx_hi >> 7u) & 7u] << 8u) | (pal[(idx_hi >> 10u) & 7u] << 16u) | (pal[(idx_hi >> 13u) & 7u] << 24u),
                };
                uint8_t dec[16];
                memcpy(dec, rows, 16);
                if (memcmp(dec, ref, 16) != 0) bc4_math_ok = false;
            }
        }
        check("BC4 integer decode matches bcdec_bc4(..., 0) bit-for-bit", bc4_math_ok);

        // GPU compute BC4 shadow test: 262x40 R16G16B16A16_UINT + 32x32x32 R32G32_UINT, narrow barriers, zero readback/flush.
        unsetenv("LARECOMP_VK_BC4_GPU_DECODE");
        g_vk.dev = (VkDevice)(uintptr_t)0xD00D;
        g_vk.phys = (VkPhysicalDevice)(uintptr_t)0xB00D;
        g_vk.vma = (VmaAllocator)(uintptr_t)0xA00D;
        setup();
        tex.width = be.width = 262; tex.height = be.height = 40; tex.depth = be.depth = 1; tex.levels = be.levels = 1;
        be.base_type = VK_IMAGE_VIEW_TYPE_2D;
        be.image = (VkImage)(uintptr_t)0xBEE1;
        tex.layout = (TexLayout){.width = 262, .height = 40, .depth = 1, .layers = 1, .levels = 1, .fmt = &bc4};
        tegra_layout_init(&tex.layout);
        draw(0x2C, 0);
        check("GPU BC4 262x40 shadow uses SAMPLED_BIT and NOT STORAGE_BIT",
              (last_shadow_usage & VK_IMAGE_USAGE_SAMPLED_BIT) && !(last_shadow_usage & VK_IMAGE_USAGE_STORAGE_BIT));
        barrier_count = 0;
        all_cmds_barriers = 0;
        outside();
        check("GPU BC4 262x40 dispatches (9,2,1), copies rowlen=264 ext=262x40, 0 readback/flush, narrow barriers",
              dispatches == 1 && dispatch_gx[0] == 9 && dispatch_gy[0] == 2 && dispatch_gz[0] == 1 &&
              last_push_u32[0][0] == 66 && last_push_u32[0][1] == 10 && last_push_u32[0][3] == 0 &&
              uploads == 1 && last_b2i_rowlen == 264 && last_b2i_w == 262 && last_b2i_h == 40 &&
              readbacks == 0 && readback_allocs == 0 && flushes == 0 && barrier_count == 3 && all_cmds_barriers == 0);
        bc_shadow_destroy(&be);

        setup();
        tex.width = be.width = 32; tex.height = be.height = 32; tex.depth = be.depth = 1; tex.levels = be.levels = 2;
        be.base_type = VK_IMAGE_VIEW_TYPE_2D;
        be.image = (VkImage)(uintptr_t)0xBEE2;
        tex.layout = (TexLayout){.width = 32, .height = 32, .depth = 1, .layers = 1, .levels = 2, .fmt = &bc4};
        tegra_layout_init(&tex.layout);
        draw(0x17, 1);  // level 1 of 32x32 2D -> 16x16 = 4x4 blocks = (1,1,1) dispatch, R32G32_UINT (mode 1)
        outside();
        check("GPU BC4 32x32 2D R32G32_UINT slice dispatches (1,1,1) with fmt_mode=1 and 0 readbacks",
              dispatches == 1 && dispatch_gx[0] == 1 && dispatch_gy[0] == 1 && last_push_u32[0][3] == 1 &&
              uploads == 1 && readbacks == 0 && flushes == 0 && all_cmds_barriers == 0);
        bc_shadow_destroy(&be);

        // 3D BC4 shadow must safely fall back to CPU (2D-view-of-3D sampling requires VK_EXT_image_2d_view_of_3d).
        setup();
        be.image = (VkImage)(uintptr_t)0xBEE5;
        draw(0x17, 1);
        outside();
        check("3D BC4 shadow safely falls back to CPU decode (no 2D-view-of-3D sampling)",
              dispatches == 0 && readbacks == 1 && uploads == 1);
        bc_shadow_destroy(&be);
        vk_bc_shadows_destroy();

        // Disabled GPU decode falls back and batches multiple simultaneous shadows into 1 readback + 1 flush.
        setenv("LARECOMP_VK_BC4_GPU_DECODE", "0", 1);
        setup();
        tex.width = be.width = 64; tex.height = be.height = 32; tex.depth = be.depth = 1; tex.levels = be.levels = 1;
        be.base_type = VK_IMAGE_VIEW_TYPE_2D; be.image = (VkImage)(uintptr_t)0xBEE3;
        tex.layout = (TexLayout){.width = 64, .height = 32, .depth = 1, .layers = 1, .levels = 1, .fmt = &bc4};
        tegra_layout_init(&tex.layout);
        NvnTexture tex2 = tex; TexBackend be2 = be;
        be2.image = (VkImage)(uintptr_t)0xBEE4; tex2.backend = &be2;
        watch_dst2 = be2.image;
        NvnTextureView v2 = {.format = 0x2C, .setmask = 4};
        VkFormat f2; uint32_t w2, h2;
        vk_bc_shadow_view(&tex, &v2, &f2, &w2, &h2);
        vk_bc_shadow_view(&tex2, &v2, &f2, &w2, &h2);
        outside();
        check("CPU fallback batches 2 dirty shadows into 1 readback alloc + 1 renderer_flush",
              dispatches == 0 && readback_allocs == 1 && flushes == 1 && readbacks == 2 && uploads == 2);
        bc_shadow_destroy(&be);
        bc_shadow_destroy(&be2);
        unsetenv("LARECOMP_VK_BC4_GPU_DECODE");
        vk_bc_shadows_destroy();
        g_vk.dev = VK_NULL_HANDLE; g_vk.phys = VK_NULL_HANDLE; g_vk.vma = NULL;
    }
#endif
    vk_bc_pool_destroy(&g_bc_pool);
    if (failures) { printf("test_bc_shadow: %d check(s) failed\n", failures); return 1; }
    printf("test_bc_shadow: all passed\n");
    return 0;
}
