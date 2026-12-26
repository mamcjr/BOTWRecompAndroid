// Vulkan textures: NVN formats, images, change-detected uploads from guest memory, views and samplers
// (counterpart of the texture half of metal.m and the view helpers of renderer.m).
#include <SDL3/SDL_timer.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#include <sys/mman.h>
#endif

#include "../../benchmark_perf.h"
#include "../../settings.h"
#include "vk.h"
#include "../astc.h"
#include "../renderer.h"
#include "../texpatch.h"
#ifdef __ANDROID__
#include "device_compat.h"
#include "bc_astc_policy.h"
#include "bc_parallel.h"
#include "../bc_eac.h"
#endif
#include "texture_trace.h"
#include "fast_hash.h"
#include "tex_hash_policy.h"
static VkTexHashBudget tex_hash_budget = {.frame = ~0ull};
#ifdef __ANDROID__
#include "astc_pack.h"
#include "bc4_decode_spv.h"
#endif

static bool texture_trace_on(void);
static TtState tt_state;
static pthread_mutex_t tt_lock = PTHREAD_MUTEX_INITIALIZER;
static int tt_kind_of(const TexBackend *b) {
#ifdef __ANDROID__
    if (b->bc_vf) {
        if (b->format >= VK_FORMAT_EAC_R11_UNORM_BLOCK && b->format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) return TT_BC_EAC;
        if (b->format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && b->format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)
            return b->bc_vf == VK_FORMAT_BC3_UNORM_BLOCK || b->bc_vf == VK_FORMAT_BC3_SRGB_BLOCK ? TT_BC3_ASTC : TT_BC1_ASTC;
        return TT_BC_EXPAND;
    }
#endif
    if (b->astc_bw) return TT_ASTC_CPU;
    return b->format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && b->format <= VK_FORMAT_BC7_SRGB_BLOCK ? TT_BC_NATIVE : TT_NATIVE;
}
static void tt_note_upload(const NvnTexture *t, const TexBackend *b, uint64_t blocks, uint64_t in, uint64_t staging, uint64_t ns) {
    pthread_mutex_lock(&tt_lock);
    tt_upload(&tt_state, tt_row(&tt_state, t->format, vk_format(t->format), b->format, tt_kind_of(b)), blocks, in, staging, ns);
    pthread_mutex_unlock(&tt_lock);
}
static void tt_note_alloc(VmaAllocation mem, uint32_t nvn, int32_t src, int32_t dst, int kind, uint64_t guest) {
    if (!mem) return;
    VmaAllocationInfo info;
    vmaGetAllocationInfo(g_vk.vma, mem, &info);
    pthread_mutex_lock(&tt_lock);
    tt_alloc(&tt_state, mem, tt_row(&tt_state, nvn, src, dst, kind), info.size, guest);
    pthread_mutex_unlock(&tt_lock);
}
static void tt_note_gone(VmaAllocation mem, bool freed) {
    pthread_mutex_lock(&tt_lock);
    if (freed) tt_free(&tt_state, mem);
    else tt_retire(&tt_state, mem);
    pthread_mutex_unlock(&tt_lock);
}
static void tt_emit(void *ctx, const char *line) { (void)ctx; LOG("%s\n", line); }
uint64_t renderer_present_count(void);
void vk_texture_trace_tick(void) {
    if (!texture_trace_on()) return;
    pthread_mutex_lock(&tt_lock);
    tt_window(&tt_state, SDL_GetTicksNS(), renderer_present_count(), tt_emit, NULL);
    pthread_mutex_unlock(&tt_lock);
}

// ================================================================== formats
typedef struct { VkFormat vf; uint8_t expand_rgb, alpha_one; } VkFmt;

// DEPTH24_STENCIL8 as itself where the GPU has it for everything the game does with depth (NVIDIA, Intel): half the
// bytes of D32_SFLOAT_S8_UINT (4 instead of 8 per pixel) for every depth test, clear and copy - the game copies its
// full-size depth twice a frame. AMD has no D24S8 attachments: D32S8 there (and on Metal). LARECOMP_VK_D24=0: D32S8.
static VkFormat depth24_stencil8(void) {
    static VkFormat f;
    if (!f) {
        const char *e = getenv("LARECOMP_VK_D24");
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &p);
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        bool ok = (p.optimalTilingFeatures & want) == want && !(e && !atoi(e));
        f = ok ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
        LOG("[vk] depth24 stencil8: %s\n", ok ? "D24_UNORM_S8_UINT" : "D32_SFLOAT_S8_UINT");
    }
    return f;
}

// Maleoon 920 advertises D16 but rejects its image view when the opening scene uses it (#301).
// Keep D16 on other GPUs when it supports every use of these depth textures; D32 is the
// depth-only format already used for NVN DEPTH24/DEPTH32 on this backend.
// The choice: Driver compatibility > 16-bit depth (settings.h depth16), LARECOMP_DEPTH16=d16/d32/d24 over it. Kept as D32 or
// D24, its texels are converted on the way in and out (copies to and from buffers, uploads) and the game's constant
// depth bias is scaled to the wider format's unit (exec.c: a D16 shadow map's bias, 256 times too small as D32 - the
// terrain shadowing itself, scenes dark under a bright sky: #516)
static bool depth_format_ok(VkFormat f) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
    VkFormatFeatureFlags want = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (p.optimalTilingFeatures & want) == want;
}

static VkFormat depth16(void) {
    static VkFormat f;
    if (!f) {
        bool d16_ok = depth_format_ok(VK_FORMAT_D16_UNORM);
        int pick = g_settings.depth16;
        const char *e = getenv("LARECOMP_DEPTH16"), *why = "settings";
        if (e && *e) pick = !strcmp(e, "d16") ? 0 : !strcmp(e, "d32") ? 1 : !strcmp(e, "d24") ? 2 : -1, why = "LARECOMP_DEPTH16";
        // Automatic: D16 where it works; on Maleoon (its driver rejected D16 views, #301) D24 - D32 left whole scenes
        // dark (#516: half the brightness on the POCO with LARECOMP_DEPTH16=d32, D24 as D16 within a few levels) - and
        // D32 only where D24 can't be
        if (pick < 0 && d16_ok && g_vk.props.vendorID != 0x19e5) pick = 0, why = "automatic";
        else if (pick < 0) {
            pick = depth_format_ok(VK_FORMAT_X8_D24_UNORM_PACK32) ? 2 : 1;
            why = d16_ok ? "automatic: the Maleoon driver rejected D16 views, #301" : "automatic: D16 features unavailable";
        }
        f = pick == 0 ? VK_FORMAT_D16_UNORM : pick == 2 ? VK_FORMAT_X8_D24_UNORM_PACK32 : VK_FORMAT_D32_SFLOAT;
        if (!depth_format_ok(f)) {  // (the one chosen can't be: the next that can)
            VkFormat alt[3] = {VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32};
            for (int i = 0; i < 3; i++) if (alt[i] != f && depth_format_ok(alt[i])) { f = alt[i]; break; }
            why = "the one chosen isn't supported for every use here";
        }
        LOG("[vk] depth16: %s (%s)\n", f == VK_FORMAT_D16_UNORM ? "D16_UNORM" : f == VK_FORMAT_D32_SFLOAT ? "D32_SFLOAT instead of D16"
                                       : "X8_D24_UNORM instead of D16", why);
    }
    return f;
}

static VkFmt fmt_of(uint32_t f) {
    switch (f) {
    case 0x01: return (VkFmt){VK_FORMAT_R8_UNORM};
    case 0x02: return (VkFmt){VK_FORMAT_R8_SNORM};
    case 0x03: return (VkFmt){VK_FORMAT_R8_UINT};
    case 0x04: return (VkFmt){VK_FORMAT_R8_SINT};
    case 0x05: return (VkFmt){VK_FORMAT_R16_SFLOAT};
    case 0x06: return (VkFmt){VK_FORMAT_R16_UNORM};
    case 0x07: return (VkFmt){VK_FORMAT_R16_SNORM};
    case 0x08: return (VkFmt){VK_FORMAT_R16_UINT};
    case 0x09: return (VkFmt){VK_FORMAT_R16_SINT};
    case 0x0A: return (VkFmt){VK_FORMAT_R32_SFLOAT};
    case 0x0B: return (VkFmt){VK_FORMAT_R32_UINT};
    case 0x0C: return (VkFmt){VK_FORMAT_R32_SINT};
    case 0x0D: return (VkFmt){VK_FORMAT_R8G8_UNORM};
    case 0x0E: return (VkFmt){VK_FORMAT_R8G8_SNORM};
    case 0x0F: return (VkFmt){VK_FORMAT_R8G8_UINT};
    case 0x10: return (VkFmt){VK_FORMAT_R8G8_SINT};
    case 0x11: return (VkFmt){VK_FORMAT_R16G16_SFLOAT};
    case 0x12: return (VkFmt){VK_FORMAT_R16G16_UNORM};
    case 0x13: return (VkFmt){VK_FORMAT_R16G16_SNORM};
    case 0x14: return (VkFmt){VK_FORMAT_R16G16_UINT};
    case 0x15: return (VkFmt){VK_FORMAT_R16G16_SINT};
    case 0x16: return (VkFmt){VK_FORMAT_R32G32_SFLOAT};
    case 0x17: return (VkFmt){VK_FORMAT_R32G32_UINT};
    case 0x18: return (VkFmt){VK_FORMAT_R32G32_SINT};
    case 0x19: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 1, 1};  // RGB8: expanded on upload
    case 0x25: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    case 0x26: return (VkFmt){VK_FORMAT_R8G8B8A8_SNORM};
    case 0x27: return (VkFmt){VK_FORMAT_R8G8B8A8_UINT};
    case 0x28: return (VkFmt){VK_FORMAT_R8G8B8A8_SINT};
    case 0x29: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT};
    case 0x2A: return (VkFmt){VK_FORMAT_R16G16B16A16_UNORM};
    case 0x2B: return (VkFmt){VK_FORMAT_R16G16B16A16_SNORM};
    case 0x2C: return (VkFmt){VK_FORMAT_R16G16B16A16_UINT};
    case 0x2D: return (VkFmt){VK_FORMAT_R16G16B16A16_SINT};
    case 0x2E: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT};
    case 0x2F: return (VkFmt){VK_FORMAT_R32G32B32A32_UINT};
    case 0x30: return (VkFmt){VK_FORMAT_R32G32B32A32_SINT};
    case 0x31: return (VkFmt){VK_FORMAT_S8_UINT};
    case 0x32: return (VkFmt){depth16()};
    case 0x33: return (VkFmt){VK_FORMAT_D32_SFLOAT};  // DEPTH24 (as on Metal: no 24-bit depth there)
    case 0x34: return (VkFmt){VK_FORMAT_D32_SFLOAT};
    case 0x35: return (VkFmt){depth24_stencil8()};
    case 0x36: return (VkFmt){VK_FORMAT_D32_SFLOAT_S8_UINT};
    case 0x37: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB, 0, 1};
    case 0x38: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB};
    case 0x39: return (VkFmt){VK_FORMAT_R4G4B4A4_UNORM_PACK16};   // Metal ABGR4Unorm
    case 0x3A: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};     // Metal B5G6R5Unorm
    case 0x3B: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};   // Metal A1BGR5Unorm
    case 0x3C: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};
    case 0x3D: return (VkFmt){VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    case 0x3E: return (VkFmt){VK_FORMAT_A2B10G10R10_UINT_PACK32};
    case 0x3F: return (VkFmt){VK_FORMAT_B10G11R11_UFLOAT_PACK32};
    case 0x40: return (VkFmt){VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
    case 0x41: case 0x42: return (VkFmt){VK_FORMAT_BC1_RGBA_UNORM_BLOCK};
    case 0x43: return (VkFmt){VK_FORMAT_BC2_UNORM_BLOCK};
    case 0x44: return (VkFmt){VK_FORMAT_BC3_UNORM_BLOCK};
    case 0x45: case 0x46: return (VkFmt){VK_FORMAT_BC1_RGBA_SRGB_BLOCK};
    case 0x47: return (VkFmt){VK_FORMAT_BC2_SRGB_BLOCK};
    case 0x48: return (VkFmt){VK_FORMAT_BC3_SRGB_BLOCK};
    case 0x49: return (VkFmt){VK_FORMAT_BC4_UNORM_BLOCK};
    case 0x4A: return (VkFmt){VK_FORMAT_BC4_SNORM_BLOCK};
    case 0x4B: return (VkFmt){VK_FORMAT_BC5_UNORM_BLOCK};
    // 0x4C = signed RGTC2; LARECOMP_BC5_UNORM=1 decodes it unsigned (see metal.m / notes/PLAN.md)
    case 0x4C: return (VkFmt){getenv("LARECOMP_BC5_UNORM") ? VK_FORMAT_BC5_UNORM_BLOCK : VK_FORMAT_BC5_SNORM_BLOCK};
    case 0x4D: return (VkFmt){VK_FORMAT_BC7_UNORM_BLOCK};
    case 0x4E: return (VkFmt){VK_FORMAT_BC7_SRGB_BLOCK};
    case 0x4F: return (VkFmt){VK_FORMAT_BC6H_SFLOAT_BLOCK};
    case 0x50: return (VkFmt){VK_FORMAT_BC6H_UFLOAT_BLOCK};
    case 0x6D: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 0, 1};
    case 0x71: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1};
    case 0x76: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT, 0, 1};
    case 0x79: return (VkFmt){VK_FORMAT_ASTC_4x4_UNORM_BLOCK};
    case 0x7A: return (VkFmt){VK_FORMAT_ASTC_5x4_UNORM_BLOCK};
    case 0x7B: return (VkFmt){VK_FORMAT_ASTC_5x5_UNORM_BLOCK};
    case 0x7C: return (VkFmt){VK_FORMAT_ASTC_6x5_UNORM_BLOCK};
    case 0x7D: return (VkFmt){VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
    case 0x7E: return (VkFmt){VK_FORMAT_ASTC_8x5_UNORM_BLOCK};
    case 0x7F: return (VkFmt){VK_FORMAT_ASTC_8x6_UNORM_BLOCK};
    case 0x80: return (VkFmt){VK_FORMAT_ASTC_8x8_UNORM_BLOCK};
    case 0x81: return (VkFmt){VK_FORMAT_ASTC_10x5_UNORM_BLOCK};
    case 0x82: return (VkFmt){VK_FORMAT_ASTC_10x6_UNORM_BLOCK};
    case 0x83: return (VkFmt){VK_FORMAT_ASTC_10x8_UNORM_BLOCK};
    case 0x84: return (VkFmt){VK_FORMAT_ASTC_10x10_UNORM_BLOCK};
    case 0x85: return (VkFmt){VK_FORMAT_ASTC_12x10_UNORM_BLOCK};
    case 0x86: return (VkFmt){VK_FORMAT_ASTC_12x12_UNORM_BLOCK};
    case 0x87: return (VkFmt){VK_FORMAT_ASTC_4x4_SRGB_BLOCK};
    case 0x88: return (VkFmt){VK_FORMAT_ASTC_5x4_SRGB_BLOCK};
    case 0x89: return (VkFmt){VK_FORMAT_ASTC_5x5_SRGB_BLOCK};
    case 0x8A: return (VkFmt){VK_FORMAT_ASTC_6x5_SRGB_BLOCK};
    case 0x8B: return (VkFmt){VK_FORMAT_ASTC_6x6_SRGB_BLOCK};
    case 0x8C: return (VkFmt){VK_FORMAT_ASTC_8x5_SRGB_BLOCK};
    case 0x8D: return (VkFmt){VK_FORMAT_ASTC_8x6_SRGB_BLOCK};
    case 0x8E: return (VkFmt){VK_FORMAT_ASTC_8x8_SRGB_BLOCK};
    case 0x8F: return (VkFmt){VK_FORMAT_ASTC_10x5_SRGB_BLOCK};
    case 0x90: return (VkFmt){VK_FORMAT_ASTC_10x6_SRGB_BLOCK};
    case 0x91: return (VkFmt){VK_FORMAT_ASTC_10x8_SRGB_BLOCK};
    case 0x92: return (VkFmt){VK_FORMAT_ASTC_10x10_SRGB_BLOCK};
    case 0x93: return (VkFmt){VK_FORMAT_ASTC_12x10_SRGB_BLOCK};
    case 0x94: return (VkFmt){VK_FORMAT_ASTC_12x12_SRGB_BLOCK};
    case 0x95: case 0x96: case 0x97: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x98: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM, 0, 1};
    case 0x99: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM};
    case 0x9A: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB, 0, 1};
    case 0x9B: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB};
    default: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    }
}

bool renderer_format_is_depth(uint32_t f) { return f >= 0x31 && f <= 0x36; }
bool renderer_format_has_stencil(uint32_t f) { return f == 0x31 || f == 0x35 || f == 0x36; }
VkFormat vk_format(uint32_t f) { return fmt_of(f).vf; }
bool vk_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }
bool renderer_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }

static VkImageAspectFlags aspect_of(uint32_t f) {
    if (f == 0x31) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (f == 0x35 || f == 0x36) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (renderer_format_is_depth(f)) return VK_IMAGE_ASPECT_DEPTH_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool format_supports(VkFormat f, VkFormatFeatureFlags want) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
    return (p.optimalTilingFeatures & want) == want;
}

#ifdef __ANDROID__
// BC textures on a GPU without BC (Mali, and others outside Adreno): decoded on the CPU at upload (bcdec, MIT /
// Unlicense) into the smallest plain format that holds them - BC4 R8, BC5 RG8 (2x the size), BC2/3/7 RGBA8 (4x),
// BC6H RGBA16F - and BC1 into ASTC 4x4 where the GPU has it (bc1_astc), else RGBA8 (8x). They used to become RGBA8
// images left unwritten: colored 4x4 garbage on every BC texture (a Mali-G615, 2026-10-17).
#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#define BCDEC_BC4BC5_PRECISE  // (signed BC4 / BC5: the game's normal maps)
#include "../bcdec.h"
#include "../bc1_astc.h"

// BC1 / BC3 / BC5_UNORM -> ASTC 4x4 on BC-less ASTC-capable GPUs (Mali):
// - BC1 -> ASTC 4x4 (2x BC1 size instead of 8x RGBA8); LARECOMP_BC1_ASTC=0 disables.
// - BC3 -> ASTC 4x4 (1x BC3 size instead of 4x RGBA8); LARECOMP_BC3_ASTC=0/1 overrides LARECOMP_BC_ASTC_EXT.
// - BC5_UNORM -> ASTC 4x4 LA (1x BC5 size instead of 2x RG8); LARECOMP_BC5_ASTC=0/1 overrides LARECOMP_BC_ASTC_EXT.
static bool astc_4x4_supported(void) {
    static _Atomic int ok = -1;
    int v = atomic_load_explicit(&ok, memory_order_acquire);
    if (v < 0) {
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        v = (format_supports(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, need) &&
             format_supports(VK_FORMAT_ASTC_4x4_SRGB_BLOCK, need)) ? 1 : 0;
        atomic_store_explicit(&ok, v, memory_order_release);
    }
    return v != 0;
}

static void bc_astc_cfg(bool *bc1_on, bool *bc3_on, bool *bc5_on) {
    static _Atomic int state = 0;  // bit 0: initialized, bit 1: BC1, bit 2: BC3, bit 3: BC5_UNORM
    int m = atomic_load_explicit(&state, memory_order_acquire);
    if (!(m & 1)) {
        bool sup = astc_4x4_supported();
        bool b1 = true, b_ext = true, b3 = true, b5 = true;
        bool has_e1 = vk_compat_parse_env_bool(getenv("LARECOMP_BC1_ASTC"), &b1);
        bool has_ext = vk_compat_parse_env_bool(getenv("LARECOMP_BC_ASTC_EXT"), &b_ext);
        bool has_e3 = vk_compat_parse_env_bool(getenv("LARECOMP_BC3_ASTC"), &b3);
        bool has_e5 = vk_compat_parse_env_bool(getenv("LARECOMP_BC5_ASTC"), &b5);
        bool ext_def = has_ext ? b_ext : true;
        bool s1 = sup && (has_e1 ? b1 : true);
        bool s3 = sup && (has_e3 ? b3 : ext_def);
        bool s5 = sup && (has_e5 ? b5 : ext_def);
        m = 1 | (s1 ? 2 : 0) | (s3 ? 4 : 0) | (s5 ? 8 : 0);
        int expected = 0;
        if (atomic_compare_exchange_strong_explicit(&state, &expected, m, memory_order_acq_rel, memory_order_acquire)) {
            if (sup) LOG("[vk] BC -> ASTC 4x4: BC1=%s BC3=%s BC5u=%s\n",
                         s1 ? "on" : "off", s3 ? "on" : "off", s5 ? "on" : "off");
        } else {
            m = expected;
        }
    }
    if (bc1_on) *bc1_on = (m & 2) != 0;
    if (bc3_on) *bc3_on = (m & 4) != 0;
    if (bc5_on) *bc5_on = (m & 8) != 0;
}

// Experimental M05 (off by default): LARECOMP_BC_EAC=1 keeps BC4/BC5 compressed as EAC R11/RG11 (8/16 bytes per block,
// including signed BC4/BC5 normal maps) on GPUs without BC. Palettes are fitted in a background thread and cached.
static bool is_eac(VkFormat f) { return f >= VK_FORMAT_EAC_R11_UNORM_BLOCK && f <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK; }
static uint32_t bc_out_block(VkFormat bc) { return bc == VK_FORMAT_BC4_UNORM_BLOCK || bc == VK_FORMAT_BC4_SNORM_BLOCK ? 8 : 16; }
static bool bc_eac_on(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_acquire);
    if (v < 0) {
        const char *e = getenv("LARECOMP_BC_EAC");
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        v = (e && atoi(e) && format_supports(VK_FORMAT_EAC_R11_UNORM_BLOCK, need) &&
             format_supports(VK_FORMAT_EAC_R11_SNORM_BLOCK, need) &&
             format_supports(VK_FORMAT_EAC_R11G11_UNORM_BLOCK, need) &&
             format_supports(VK_FORMAT_EAC_R11G11_SNORM_BLOCK, need)) ? 1 : 0;
        int expected = -1;
        if (atomic_compare_exchange_strong_explicit(&on, &expected, v, memory_order_acq_rel, memory_order_acquire)) {
            if (e && atoi(e)) LOG("[vk] BC4 / BC5 textures as EAC R11 / RG11 (LARECOMP_BC_EAC): %s\n", v ? "on" : "EAC not sampled here");
            if (v) bc_eac_warmup_start();
        } else {
            v = expected;
        }
    }
    return v != 0;
}

// The format a BC texture is decoded into without BC; *bpp: bytes per texel (0: ASTC 4x4 or EAC blocks).
static VkFormat bc_target_ex(VkFormat bc, bool allow_astc, bool allow_eac, uint32_t *bpp, uint8_t *astc_mode) {
    bool bc1_on = false, bc3_on = false, bc5_on = false;
    if (allow_astc) bc_astc_cfg(&bc1_on, &bc3_on, &bc5_on);
    bool eac = allow_eac && bc_eac_on();
    if (astc_mode) *astc_mode = VK_BC_ASTC_NONE;
    switch (bc) {
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        if (bc1_on) { *bpp = 0; if (astc_mode) *astc_mode = VK_BC_ASTC_RGBA; return VK_FORMAT_ASTC_4x4_UNORM_BLOCK; }
        *bpp = 4; return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        if (bc1_on) { *bpp = 0; if (astc_mode) *astc_mode = VK_BC_ASTC_RGBA; return VK_FORMAT_ASTC_4x4_SRGB_BLOCK; }
        *bpp = 4; return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_BC3_UNORM_BLOCK:
        if (bc3_on) { *bpp = 0; if (astc_mode) *astc_mode = VK_BC_ASTC_RGBA; return VK_FORMAT_ASTC_4x4_UNORM_BLOCK; }
        *bpp = 4; return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_BC3_SRGB_BLOCK:
        if (bc3_on) { *bpp = 0; if (astc_mode) *astc_mode = VK_BC_ASTC_RGBA; return VK_FORMAT_ASTC_4x4_SRGB_BLOCK; }
        *bpp = 4; return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_BC5_UNORM_BLOCK:
        if (eac) { *bpp = 0; return VK_FORMAT_EAC_R11G11_UNORM_BLOCK; }
        if (bc5_on) { *bpp = 0; if (astc_mode) *astc_mode = VK_BC_ASTC_LA; return VK_FORMAT_ASTC_4x4_UNORM_BLOCK; }
        *bpp = 2; return VK_FORMAT_R8G8_UNORM;
    case VK_FORMAT_BC4_UNORM_BLOCK:
        if (eac) { *bpp = 0; return VK_FORMAT_EAC_R11_UNORM_BLOCK; }
        *bpp = 1; return VK_FORMAT_R8_UNORM;
    case VK_FORMAT_BC4_SNORM_BLOCK:
        if (eac) { *bpp = 0; return VK_FORMAT_EAC_R11_SNORM_BLOCK; }
        *bpp = 1; return VK_FORMAT_R8_SNORM;
    case VK_FORMAT_BC5_SNORM_BLOCK:
        if (eac) { *bpp = 0; return VK_FORMAT_EAC_R11G11_SNORM_BLOCK; }
        *bpp = 2; return VK_FORMAT_R8G8_SNORM;
    case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK: *bpp = 8; return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VK_FORMAT_BC2_SRGB_BLOCK:
    case VK_FORMAT_BC7_SRGB_BLOCK: *bpp = 4; return VK_FORMAT_R8G8B8A8_SRGB;
    default: *bpp = 4; return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

static bool is_bc(VkFormat f) { return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK; }

// wb x hb blocks (bsize bytes each, rows of blocks) -> texels, rows of wb * 4 texels of bpp bytes
static void bc_decode_rows(VkFormat bc, const uint8_t *blocks, uint32_t wb, uint32_t y0, uint32_t y1, uint32_t bsize,
                           uint8_t *out, uint32_t bpp) {
    uint64_t pitch64 = (uint64_t)wb * 4 * bpp;
    if (pitch64 > (uint64_t)INT_MAX) {
        static _Atomic bool logged;
        if (!atomic_exchange_explicit(&logged, true, memory_order_relaxed))
            LOG("[vk] bc_decode_rows: pitch overflow (wb=%u bpp=%u)\n", wb, bpp);
        return;
    }
    int pitch = (int)pitch64;
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = 0; x < wb; x++) {
            const uint8_t *b = blocks + ((uint64_t)y * wb + x) * bsize;
            uint8_t *o = out + (uint64_t)y * 4 * pitch64 + (uint64_t)x * 4 * bpp;
            switch (bc) {
            case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
            case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: bcdec_bc1(b, o, pitch); break;
            case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: bcdec_bc2(b, o, pitch); break;
            case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: bcdec_bc3(b, o, pitch); break;
            case VK_FORMAT_BC4_UNORM_BLOCK: bcdec_bc4(b, o, pitch, 0); break;
            case VK_FORMAT_BC4_SNORM_BLOCK: bcdec_bc4(b, o, pitch, 1); break;
            case VK_FORMAT_BC5_UNORM_BLOCK: bcdec_bc5(b, o, pitch, 0); break;
            case VK_FORMAT_BC5_SNORM_BLOCK: bcdec_bc5(b, o, pitch, 1); break;
            case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK: {  // (RGB halves -> RGBA, alpha 1)
                uint16_t rgb[16 * 3];
                bcdec_bc6h_half(b, rgb, 4 * 3, bc == VK_FORMAT_BC6H_SFLOAT_BLOCK);
                for (int py = 0; py < 4; py++) {
                    uint16_t *d = (uint16_t *)(o + (uint64_t)py * pitch64);
                    for (int px = 0; px < 4; px++) {
                        d[px * 4 + 0] = rgb[(py * 4 + px) * 3 + 0];
                        d[px * 4 + 1] = rgb[(py * 4 + px) * 3 + 1];
                        d[px * 4 + 2] = rgb[(py * 4 + px) * 3 + 2];
                        d[px * 4 + 3] = 0x3C00;
                    }
                }
                break;
            }
            default: bcdec_bc7(b, o, pitch); break;
            }
        }
}

static VkBcPool g_bc_pool;

// BC turned off on a GPU that lists it: LARECOMP_NO_BC=1 (a test: as a GPU without BC, the CPU decode on an Adreno),
// and PanVK unless LARECOMP_NO_BC=0 - (2026-12-12, from TOTKDroid 60ec7423) PanVK faux123 v1.1.8 / v1.1.9 on a
// Mali-G68 lists BC, but the game's draws into its BC textures hang the GPU at the boot logo; decoded on the CPU
// there, as on Arm's own driver, which has no BC
static bool bc_off(void) {
    static int off = -1;
    if (off < 0) {
        extern bool vk_driver_is_panvk(void);
        const char *e = getenv("LARECOMP_NO_BC");
        off = e ? atoi(e) != 0 || !*e : g_vk.phys && vk_driver_is_panvk();
        if (off && !e) LOG("[vk] PanVK: BC textures decoded on the CPU (its BC hangs the GPU when drawn into)\n");
    }
    return off;
}

static bool bc_cpu_device(void) {
    if (!g_vk.phys) return true;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return !format_supports(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, need) ||
           !format_supports(VK_FORMAT_BC7_UNORM_BLOCK, need) || bc_off();
}

static int bc_parallel_threads_cfg(void) {
    static _Atomic int cached = -1;
    int n = atomic_load_explicit(&cached, memory_order_relaxed);
    if (n > 0) return n;
    const char *no_e = getenv("LARECOMP_NO_BC_PARALLEL");
    bool no_env = no_e && atoi(no_e) != 0;
    bool cpu_bc = !no_env && bc_cpu_device();
    const char *e = no_env ? NULL : getenv("LARECOMP_BC_THREADS");
    bool from_env = false;
    int env_n = e ? vk_bc_parallel_threads(e, false, false, 1, &from_env) : 1;
    // On Mali SoCs with little cores (cpu_capacity < 300, e.g. Pixel 9 Pro A520 cap 188), worker threads run on little
    // cores while render_main runs on a big core, stalling frame pacing on stragglers. A 300 cutoff keeps helpers on
    // all-big-core Dimensity SoCs (A720 cap ~494-509). LARECOMP_BC_THREADS overrides.
    bool mali_little = false;
    if (cpu_bc && !from_env && g_vk.props.vendorID == 0x13B5) {
        for (int c = 0; c < 64 && !mali_little; c++) {
            char path[96];
            long cap = 0;
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
            FILE *f = fopen(path, "re");
            if (f) { if (fscanf(f, "%ld", &cap) == 1 && cap > 0 && cap < 300) mali_little = true; fclose(f); }
        }
    }
    int def_threads = (cpu_bc && !from_env && !mali_little) ? vk_bc_detect_default_threads() : 1;
    n = from_env ? env_n : vk_bc_parallel_threads(e, no_env, cpu_bc, def_threads, &from_env);
    if (atomic_exchange_explicit(&cached, n, memory_order_relaxed) < 0 && (cpu_bc || n > 1 || no_env)) {
        const char *why = no_env ? "LARECOMP_NO_BC_PARALLEL"
            : from_env ? "LARECOMP_BC_THREADS"
            : mali_little ? "Mali little-core default" : "driver default";
        LOG("[vk] parallel BC CPU decode: %d thread%s (%s)\n", n, n == 1 ? "" : "s", why);
    }
    return n;
}

typedef struct {
    VkFormat bc;
    const uint8_t *blocks;
    uint32_t wb;
    uint32_t bsize;
    uint8_t *out;
    uint32_t bpp;
} BcDecodeTask;

static void bc_decode_task(void *ctx, uint32_t start, uint32_t count) {
    const BcDecodeTask *t = (const BcDecodeTask *)ctx;
    bc_decode_rows(t->bc, t->blocks, t->wb, start, start + count, t->bsize, t->out, t->bpp);
}

typedef struct {
    VkFormat bc;
    const uint8_t *blocks;
    uint8_t *astc;
    bool eac;
} BcAstcTask;

static void bc_astc_task(void *ctx, uint32_t start, uint32_t count) {
    const BcAstcTask *t = (const BcAstcTask *)ctx;
    if (t->eac) {
        switch (t->bc) {
        case VK_FORMAT_BC4_UNORM_BLOCK: bc4_to_eac(t->blocks + (uint64_t)start * 8, t->astc + (uint64_t)start * 8, count, 0); break;
        case VK_FORMAT_BC4_SNORM_BLOCK: bc4_to_eac(t->blocks + (uint64_t)start * 8, t->astc + (uint64_t)start * 8, count, 1); break;
        case VK_FORMAT_BC5_UNORM_BLOCK: bc5_to_eac(t->blocks + (uint64_t)start * 16, t->astc + (uint64_t)start * 16, count, 0); break;
        case VK_FORMAT_BC5_SNORM_BLOCK: bc5_to_eac(t->blocks + (uint64_t)start * 16, t->astc + (uint64_t)start * 16, count, 1); break;
        default: break;
        }
        return;
    }
    switch (t->bc) {
    case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK:
        bc3_to_astc(t->blocks + (uint64_t)start * 16, t->astc + (uint64_t)start * 16, count);
        break;
    case VK_FORMAT_BC5_UNORM_BLOCK:
        bc5_unorm_to_astc_la(t->blocks + (uint64_t)start * 16, t->astc + (uint64_t)start * 16, count);
        break;
    default:
        bc1_to_astc(t->blocks + (uint64_t)start * 8, t->astc + (uint64_t)start * 16, count);
        break;
    }
}

static void bc_decode(VkFormat bc, const uint8_t *blocks, uint32_t wb, uint32_t hb, uint32_t bsize, uint8_t *out, uint32_t bpp) {
    int threads = bc_parallel_threads_cfg();
    if (vk_bc_parallel_should_split(bc, wb, hb, false, threads)) {
        BcDecodeTask task = {bc, blocks, wb, bsize, out, bpp};
        WdMark wm = vk_wd_enter(WD_R_BC_DECODE, (uint64_t)bc);
        vk_bc_pool_run(&g_bc_pool, bc_decode_task, &task, hb, 2, threads);
        vk_wd_leave(wm);
        return;
    }
    bc_decode_rows(bc, blocks, wb, 0, hb, bsize, out, bpp);
}

static uint8_t *texture_scratch(size_t size);
VkSpan vk_bc_decode_copy(const TexBackend *b, const uint8_t *src, uint64_t row, uint64_t img, uint32_t wb, uint32_t hb, uint32_t nz,
                         uint32_t bsize) {
    uint32_t bpp = 0;
    uint8_t astc_mode = VK_BC_ASTC_NONE;
    bool dst_eac = is_eac(b->format);
    bc_target_ex(b->bc_vf, b->bc_astc_mode != VK_BC_ASTC_NONE, dst_eac, &bpp, &astc_mode);
    uint64_t slice_in = (uint64_t)wb * hb * bsize;
    uint64_t slice_out = bpp ? (uint64_t)wb * 4 * hb * 4 * bpp : (uint64_t)wb * hb * (dst_eac ? bc_out_block(b->bc_vf) : 16u);
    uint8_t *blocks = texture_scratch(slice_in * nz);
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++)
            memcpy(blocks + z * slice_in + (uint64_t)y * wb * bsize, src + z * img + y * row, (uint64_t)wb * bsize);
    VkSpan s = vk_transient(slice_out * nz, 16);
    for (uint32_t z = 0; z < nz; z++) {
        if (bpp) bc_decode(b->bc_vf, blocks + z * slice_in, wb, hb, bsize, (uint8_t *)s.ptr + z * slice_out, bpp);
        else if (dst_eac) {
            switch (b->bc_vf) {
            case VK_FORMAT_BC4_UNORM_BLOCK: bc4_to_eac(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb, 0); break;
            case VK_FORMAT_BC4_SNORM_BLOCK: bc4_to_eac(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb, 1); break;
            case VK_FORMAT_BC5_UNORM_BLOCK: bc5_to_eac(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb, 0); break;
            case VK_FORMAT_BC5_SNORM_BLOCK: bc5_to_eac(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb, 1); break;
            default: break;
            }
        } else if (astc_mode == VK_BC_ASTC_LA)
            bc5_unorm_to_astc_la(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb);
        else if (b->bc_vf == VK_FORMAT_BC3_UNORM_BLOCK || b->bc_vf == VK_FORMAT_BC3_SRGB_BLOCK)
            bc3_to_astc(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb);
        else
            bc1_to_astc(blocks + z * slice_in, (uint8_t *)s.ptr + z * slice_out, (uint64_t)wb * hb);
    }
    return s;
}
#endif

// ================================================================== output resolution / per-frame clears
// Render targets are allocated at one of two scales (runtime/nvn/output_scale.c sets both every presented frame;
// the rules come from SavageWindRecomp, which scales BOTW 1.8.2 the same way):
//   RS_OUT    the game's final image (1920x1080, its halves) and the display images: the screen's resolution, so the
//             HUD and menus are drawn sharp
//   RS_SCENE  the 3D scene's targets (1600x900 docked, the game's dynamic sizes down to 1280x720, their fractions):
//             the internal resolution (Video > Internal resolution)
static float g_rs[3][2] = {{1, 1}, {1, 1}, {1, 1}};
void renderer_get_scale(float *sx, float *sy) { *sx = g_rs[RS_OUT][0]; *sy = g_rs[RS_OUT][1]; }
void renderer_set_scale(float sx, float sy) { g_rs[RS_OUT][0] = sx; g_rs[RS_OUT][1] = sy; }
void renderer_get_scene_scale(float *sx, float *sy) { *sx = g_rs[RS_SCENE][0]; *sy = g_rs[RS_SCENE][1]; }
void renderer_set_scene_scale(float sx, float sy) { g_rs[RS_SCENE][0] = sx; g_rs[RS_SCENE][1] = sy; }
uint64_t renderer_present_count(void);
static bool rs_stale(const TexBackend *b) {
    return b->rs_group && (b->sx != g_rs[b->rs_group][0] || b->sy != g_rs[b->rs_group][1]);
}

// Which scale a texture takes (RS_*): the game's screen-sized targets are 16:9 2D images or 2D arrays (BOTW renders
// some half-size passes into layers of 800x450x2 arrays) with the compressible flag (render targets) or the display
// flag. Everything else keeps its guest size: shadow maps, LUTs, cubemaps, the small odd-sized steps of the bloom and
// exposure chains (sampled with normalized coordinates, they work at any size). LARECOMP_NO_SCALE=1: none scaled.
static uint8_t tex_scale_group(const NvnTexture *t) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_NO_SCALE") == NULL;
    if (!on) return RS_NONE;
    if ((t->target != 1 && t->target != 4) || t->samples > 1 || !(t->flags & 9) || t->width < 32 || t->height < 16) return RS_NONE;
    float a = (float)t->width / (float)t->height;
    if (a < 1.74f || a > 1.81f) return RS_NONE;
    if (t->flags & 1) return RS_OUT;  // NVN_TEXTURE_FLAGS_DISPLAY: the images the game presents
    for (int k = 0; k < 4; k++)       // the final image's 1920x1080 and its halves (rounded either way)
        if ((t->width == 1920u >> k || t->width == (1920u + (1u << k) - 1) >> k) &&
            (t->height == 1080u >> k || t->height == (1080u + (1u << k) - 1) >> k))
            return RS_OUT;
    return RS_SCENE;
}

bool renderer_texture_first_write(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    uint64_t total_frames = renderer_present_count();
    if (!b || !b->presented || (b->sx == b->sy) || b->touched_frame == total_frames + 1) return false;
    b->touched_frame = total_frames + 1;
    return true;
}

static uint32_t g_level_gen = 1;
void vk_level_change_check(void) {
    extern const char *game_level_name(void);
    static char last[64];
    const char *lv = game_level_name();
    if (strncmp(lv, last, sizeof last - 1) != 0) {
        strlcpy(last, lv, sizeof last);
        if (!strncmp(lv, "TelephoneBox", 12) || getenv("LARECOMP_CLEAR_ALL_LEVELS")) g_level_gen++;
    }
}

// (Link's Awakening cleared its scaled scene targets at their first use in each frame. BOTW keeps data in them from
// frame to frame, as on the Switch, where nothing clears them: opt-in, LARECOMP_FRAME_CLEAR=1.)
bool renderer_texture_frame_fresh(NvnTexture *t) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_FRAME_CLEAR") != NULL;
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    uint64_t total_frames = renderer_present_count();
    if (!on || !b || !b->scalable || b->frame_cleared == total_frames + 1) return false;
    b->frame_cleared = total_frames + 1;
    return true;
}

bool renderer_texture_level_fresh(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    static int keep = -1;
    if (keep < 0) keep = getenv("LARECOMP_KEEP_TARGETS") != NULL;
    if (!b || keep || b->level_gen == g_level_gen) return false;
    if (!b->scalable) { b->level_gen = g_level_gen; return false; }
    bool fresh = b->level_gen != 0;
    b->level_gen = g_level_gen;
    return fresh;
}

void renderer_texture_mark_presented(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (b) b->presented = true;
}

bool renderer_texture_presented(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    return b && b->presented;
}

void renderer_texture_scale(NvnTexture *t, float *sx, float *sy) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (b && b->scalable) { *sx = b->sx; *sy = b->sy; }
    else { *sx = 1; *sy = 1; }
}

// ================================================================== images
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = img,
                               .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS},
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
}

// Images destroyed by the guest are kept until the submissions that may use them have completed.
typedef struct { VkImage img; VkBuffer buf; VmaAllocation mem; VkImageView view; uint64_t seq; } Dead;
static Dead *dead;
static int ndead, cap_dead;
static void views_forget(TexBackend *b);
#ifdef __ANDROID__
// (the render thread (vulkan/async.c) collects and defers too, the game thread meanwhile: the list grew under a
// collection - a crash in free() after a level change)
static pthread_mutex_t dead_lock = PTHREAD_MUTEX_INITIALIZER;
#define DEAD_LOCK() pthread_mutex_lock(&dead_lock)
#define DEAD_UNLOCK() pthread_mutex_unlock(&dead_lock)
#else
#define DEAD_LOCK() ((void)0)
#define DEAD_UNLOCK() ((void)0)
#endif

// Views destroyed and not handed out again since (issue #176: Mali's driver crashed in vkCmdBeginRendering after
// ~30 min, twice at the same place - a destroyed attachment view is the suspect): exec.c begin_pass logs a pass that
// begins with one ("DEAD VIEW"). On unless LARECOMP_CHECK_VIEWS=0; a lock and a short probe per view, per pass.
#define DV_N 65536
static uint64_t dv_tab[DV_N];
static pthread_mutex_t dv_lock = PTHREAD_MUTEX_INITIALIZER;
static int dv_on = -1;
static void dv_set(VkImageView v, bool dead) {
    if (dv_on < 0) { const char *e = getenv("LARECOMP_CHECK_VIEWS"); dv_on = !e || atoi(e) != 0; }
    if (!dv_on || !v) return;
    uint64_t k = (uint64_t)v, h = (k * 0x9E3779B97F4A7C15ull) >> 48;
    pthread_mutex_lock(&dv_lock);
    for (int p = 0; p < 64; p++, h = (h + 1) & (DV_N - 1)) {
        if (dead && dv_tab[h] <= 1) { dv_tab[h] = k; break; }  // (an empty slot or a tombstone)
        if (dv_tab[h] == k) { if (!dead) dv_tab[h] = 1; break; }  // (1: a tombstone)
    }
    pthread_mutex_unlock(&dv_lock);
}
bool vk_view_is_dead(VkImageView v) {
    if (dv_on <= 0 || !v) return false;
    uint64_t k = (uint64_t)v, h = (k * 0x9E3779B97F4A7C15ull) >> 48;
    bool r = false;
    pthread_mutex_lock(&dv_lock);
    for (int p = 0; p < 64 && dv_tab[h]; p++, h = (h + 1) & (DV_N - 1))
        if (dv_tab[h] == k) { r = true; break; }
    pthread_mutex_unlock(&dv_lock);
    return r;
}

void vk_collect_dead(void) {
    uint64_t done = vk_completed_seq();
    DEAD_LOCK();
    int k = 0;
    for (int i = 0; i < ndead; i++) {
        if (dead[i].seq > done) { dead[k++] = dead[i]; continue; }
        if (dead[i].view) dv_set(dead[i].view, true);  // (#176: the check above)
        if (dead[i].view) vk_rp_forget_view(dead[i].view), vkDestroyImageView(g_vk.dev, dead[i].view, NULL);
        else if (dead[i].buf) vmaDestroyBuffer(g_vk.vma, dead[i].buf, dead[i].mem);
        else {
            if (dead[i].mem && texture_trace_on()) tt_note_gone(dead[i].mem, true);
            vmaDestroyImage(g_vk.vma, dead[i].img, dead[i].mem);
        }
    }
    ndead = k;
    DEAD_UNLOCK();
    vk_rp_collect(done);
}

static VkFormat resolve_tex_format(const NvnTexture *t, VkFormat *bc_vf_out, uint8_t *bc_astc_out, bool *astc_out, bool quiet) {
    VkFormat vf = fmt_of(t->format).vf;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    VkFormat bc_vf = VK_FORMAT_UNDEFINED;
    uint8_t bc_am = 0;
    bool astc_used = false;
#ifdef __ANDROID__
    if (!format_supports(vf, need) || (is_bc(vf) && bc_off())) {
#else
    if (!format_supports(vf, need)) {
#endif
        bool astc = vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        const FormatInfo *fi = t->layout.fmt;
#ifdef __ANDROID__
        uint32_t bpp;
        static int keep_f4 = -1;
        if (keep_f4 < 0) {
            keep_f4 = getenv("LARECOMP_BC_KEEP_FLAG4") && atoi(getenv("LARECOMP_BC_KEEP_FLAG4"));
            if (keep_f4) LOG("[vk] BC textures with image flag 0x4 kept compressed as EAC too (LARECOMP_BC_KEEP_FLAG4)\n");
        }
        bool allow_astc = !(t->flags & 8) && t->target != 0 && t->target != 2 && t->target != 3 && t->samples <= 1;
        bool allow_eac = allow_astc && (keep_f4 || !(t->flags & 4));
        VkFormat target_vf = is_bc(vf) ? bc_target_ex(vf, allow_astc, allow_eac, &bpp, &bc_am) : VK_FORMAT_UNDEFINED;
        if (is_bc(vf) && fi && (fi->bpb == 8 || fi->bpb == 16) && fi->bw == 4 && fi->bh == 4 &&
            format_supports(target_vf, need)) {
            if (!quiet) {
                static bool told;
                if (!told) { told = true; LOG("[vk] no BC textures on this GPU: decoded on the CPU at upload\n"); }
            }
            bc_vf = vf;
            vf = target_vf;
        } else {
            bc_am = 0;
#endif
        if (astc && fi && fi->bpb == 16) {  // desktop GPUs: decoded on the CPU into an RGBA8 image of the same colour space
            astc_used = true;
            vf = t->format >= 0x87 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        } else {
            if (!quiet) {
                static int nlog;
                if (nlog++ < 20) LOG("[vk] format %d (nvn %#x) not supported: RGBA8 instead\n", vf, t->format);
            }
            vf = VK_FORMAT_R8G8B8A8_UNORM;
        }
#ifdef __ANDROID__
        }
#endif
    }
    if (bc_vf_out) *bc_vf_out = bc_vf;
    if (bc_astc_out) *bc_astc_out = bc_am;
    if (astc_out) *astc_out = astc_used;
    return vf;
}

static void create_image(NvnTexture *t, TexBackend *b) {
    b->scalable = b->rs_group != RS_NONE;
    b->sx = g_rs[b->rs_group][0];
    b->sy = g_rs[b->rs_group][1];
    uint32_t tw = t->width ? t->width : 1, th = t->height ? t->height : 1;
    if (b->scalable) {
        tw = (uint32_t)lroundf(tw * b->sx); th = (uint32_t)lroundf(th * b->sy);
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
    }
    VkImageType type = VK_IMAGE_TYPE_2D;
    uint32_t layers = 1, depth = 1;
    switch (t->target) {
    case 0: type = VK_IMAGE_TYPE_1D; th = 1; break;
    case 2: type = VK_IMAGE_TYPE_3D; depth = t->depth ? t->depth : 1; break;
    case 3: type = VK_IMAGE_TYPE_1D; layers = t->height ? t->height : 1; th = 1; break;
    case 4: case 6: layers = t->depth ? t->depth : 1; break;
    case 8: layers = 6; break;
    case 9: layers = t->depth ? t->depth : 6; break;
    default: break;
    }
    uint32_t levels = t->levels ? t->levels : 1;
    {   // never more levels than the size allows (scaled targets, odd guest values)
        uint32_t m = 1, sz = tw > th ? tw : th;
        if (depth > sz) sz = depth;
        while (sz > 1) { sz >>= 1; m++; }
        if (levels > m) levels = m;
    }
    uint32_t samples = t->samples > 1 ? t->samples : 1;
    if (samples > 1) levels = 1;
    b->astc_bw = b->astc_bh = 0;
    VkFormat bc_vf = VK_FORMAT_UNDEFINED;
    uint8_t bc_am = 0;
    bool astc_used = false;
    VkFormat vf = resolve_tex_format(t, &bc_vf, &bc_am, &astc_used, false);
#ifdef __ANDROID__
    b->bc_vf = bc_vf;
    b->bc_astc_mode = bc_am;
#else
    (void)bc_am;
#endif
    if (astc_used) {
        const FormatInfo *fi = t->layout.fmt;
        b->astc_bw = fi->bw;
        b->astc_bh = fi->bh;
        b->astc_srgb = t->format >= 0x87;
    }
    bool depthfmt = renderer_format_is_depth(t->format);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (depthfmt) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (format_supports(vf, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageCreateFlags flags = 0;
    // Render targets (NVN's COMPRESSIBLE flag) without MUTABLE_FORMAT, but for their sRGB / UNORM twin named in a format
    // list: a Mali driver doesn't compress (AFBC) an image whose views may take any format - each pass's loads and
    // stores move it whole (from p5r-android's notes). BOTW views none in another format (title, world: logged) but the
    // window's sRGB; a view that asks for one gets the image's own (vk_view). On Turnip it made no difference (UBWC,
    // docs/BOTW-PORT.md), and it once broke a compressed image there (exec.c post_image). On the Xclipse 960 (0x144D)
    // neither RADV nor Samsung's driver compresses (DCC) a target whose views may take any format either (PR #789).
    // Mali and Xclipse GPUs only. LARECOMP_VK_RT_FORMAT_LIST=1 / 0 (LARECOMP_VK_NO_MUTABLE=1 as 1).
    static int rt_list = -1;
    if (rt_list < 0) {
        const char *e = getenv("LARECOMP_VK_RT_FORMAT_LIST");
        uint32_t vendor = g_vk.props.vendorID;
        extern bool vk_driver_is_panvk(void);
        rt_list = e ? atoi(e) != 0 : getenv("LARECOMP_VK_NO_MUTABLE") != NULL || ((vendor == 0x13B5 && !vk_driver_is_panvk()) || vendor == 0x144D);
        if (rt_list) LOG("[vk] render targets without mutable formats (their sRGB twin in a format list)\n");
    }
    VkFormat twin = vf == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : vf == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM
                  : vf == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB : vf == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM
                  : vf == VK_FORMAT_A8B8G8R8_UNORM_PACK32 ? VK_FORMAT_A8B8G8R8_SRGB_PACK32
                  : vf == VK_FORMAT_A8B8G8R8_SRGB_PACK32 ? VK_FORMAT_A8B8G8R8_UNORM_PACK32 : VK_FORMAT_UNDEFINED;
    VkFormat listed[2] = {vf, twin};
    VkImageFormatListCreateInfo fl = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2,
                                      .pViewFormats = listed};
    bool fixed = rt_list && !depthfmt && (t->flags & 8) && (!twin || g_vk.api >= VK_API_VERSION_1_2);
    b->fixed_fmt = fixed;
    b->view_alt = fixed ? twin : VK_FORMAT_UNDEFINED;
    if (!depthfmt && (!fixed || twin))
        flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;  // format views (NVN texture views, raw sRGB views)
    if (type == VK_IMAGE_TYPE_2D && layers >= 6 && tw == th && samples == 1) flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (type == VK_IMAGE_TYPE_3D && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;  // (its slices rendered to through 2D views: vk_view)
    {   // Low RAM (exec.c vk_low_ram, or LARECOMP_HALF_TEXTURES=1 / 0): a mipmapped texture the game only samples starts
        // at its second level - a quarter of the memory. A 4 GB tablet ran out of memory loading the world with 330 MB
        // of textures on the GPU (Galaxy Tab A9+, 2026-11-08). Not render targets, linear or small ones.
        static int half = -1;
        if (half < 0) {
            extern bool vk_low_ram(void);
            const char *e = getenv("LARECOMP_HALF_TEXTURES");
            half = e ? atoi(e) != 0 : vk_low_ram();
            if (half) LOG("[vk] textures from their second level (half size): low RAM\n");
        }
        b->skip = 0;
        // Only block-compressed ones (BC / ASTC: colours, materials, most of the memory): an uncompressed one may be data
        // a shader reads texel by texel - the terrain's heights (R16, 1024x1024x8) at half size left the ground around
        // Link missing (Galaxy Tab A9+, 2026-11-13).
        bool compressed = t->layout.fmt && t->layout.fmt->bw > 1;
        if (half && compressed && !depthfmt && b->rs_group == RS_NONE && !(t->flags & (8 | 0x50)) && type == VK_IMAGE_TYPE_2D &&
            samples == 1 && levels >= 2 && t->layout.levels >= 2 && tw >= 128 && th >= 128) {
            tw >>= 1, th >>= 1, levels--, b->skip = 1;
        }
    }
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = fixed && twin ? &fl : NULL,
                            .flags = flags, .imageType = type, .format = vf,
                            .extent = {tw, th, depth}, .mipLevels = levels, .arrayLayers = layers,
                            .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    extern long long vk_mnow(void);
    extern void vk_mgrow_add(int what, long long since);
    long long mg0 = vk_mnow();
    VkResult r = vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL);
    vk_mgrow_add(3, mg0);  // (exec.c MG_IMAGE)
    if (r != VK_SUCCESS) {
        LOG("[vk] image creation failed (%d): nvn fmt %#x %ux%ux%u target %u\n", r, t->format, t->width, t->height, t->depth, t->target);
        ci.format = vf = VK_FORMAT_R8G8B8A8_UNORM;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.flags &= ~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, ci.pNext = NULL, b->fixed_fmt = false, b->view_alt = VK_FORMAT_UNDEFINED;
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
        depthfmt = false;
        b->astc_bw = b->astc_bh = 0;
        b->astc_srgb = false;
#ifdef __ANDROID__
        b->bc_vf = VK_FORMAT_UNDEFINED;
        b->bc_astc_mode = VK_BC_ASTC_NONE;
#endif
    }
    b->format = vf;
    b->width = tw; b->height = th; b->depth = depth; b->layers = layers; b->levels = levels; b->samples = samples;
    b->aspect = depthfmt ? aspect_of(t->format) : VK_IMAGE_ASPECT_COLOR_BIT;
    b->base_type = type == VK_IMAGE_TYPE_1D ? (layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D)
                 : type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D
                 : t->target == 8 ? VK_IMAGE_VIEW_TYPE_CUBE : t->target == 9 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
                 : layers > 1 || t->target == 4 || t->target == 6 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vk_image_init_layout(vk_upload_cmd(), b->image, b->aspect);
    if (b->scalable && !depthfmt) {  // (made again at a new scale: no stale memory in what frames keep)
        VkClearColorValue zero = {{0}};
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        vkCmdClearColorImage(vk_upload_cmd(), b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    }
    if (depthfmt) {
        // New depth / stencil images start zeroed (as fresh memory reads on Apple GPUs). The game builds its depth
        // pyramid with depth-only copies, so the stencil of those images was never written: whatever the memory
        // held, different per image and per run, then failed or passed the depth-of-field passes' stencil test in
        // patches (flicker that came and went between runs, every other frame, below 1x internal resolution).
        VkCommandBuffer cb = vk_upload_cmd();
        VkClearDepthStencilValue zero = {0.0f, 0};
        VkImageSubresourceRange rg = {b->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        vkCmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    }
    if (depthfmt || (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        // Render-target-capable color images start zeroed too: BOTW draws its UI layers over what the target held
        // without clearing it (on the Switch: the memory's old contents, zeros at first), and a new target's
        // VkImage held whatever memory the driver recycled - colored noise behind the save list (Turnip).
        VkCommandBuffer cb = vk_upload_cmd();
        if (!depthfmt) {
            VkClearColorValue zero = {{0}};
            VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
            vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
        }
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
    }
    if (texture_trace_on())
        tt_note_alloc(b->mem, t->format, vk_format(t->format), b->format, tt_kind_of(b), tegra_total_size(&t->layout));
}

static void defer(Dead d) {
    if (d.mem && texture_trace_on()) tt_note_gone(d.mem, false);
    d.seq = vk_pending_seq();
    DEAD_LOCK();
    if (ndead == cap_dead) { cap_dead = cap_dead ? cap_dead * 2 : 256; dead = realloc(dead, cap_dead * sizeof *dead); }
    dead[ndead++] = d;
    DEAD_UNLOCK();
}

void vk_defer_image(VkImage img, VmaAllocation mem) { defer((Dead){.img = img, .mem = mem}); }
void vk_defer_view(VkImageView v) { defer((Dead){.view = v}); }

void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv);  // (exec.c: LARECOMP_VK_DEVLOST_TRACE)

static uint32_t level_w(const TexBackend *b, uint32_t lv) { uint32_t v = b->width >> lv; return v ? v : 1; }
static uint32_t level_h(const TexBackend *b, uint32_t lv) { uint32_t v = b->height >> lv; return v ? v : 1; }

#ifdef __ANDROID__
static void bc_shadow_destroy(TexBackend *b);

// wb x hb blocks of a BC texture the GPU lacks (bsize bytes each, rows of blocks) decoded into level lv of its image,
// at layer (3D: slice z); the decoded size. *decode_ns (when given): the decode's time.
static uint64_t bc_upload_blocks(VkCommandBuffer cb, TexBackend *b, const uint8_t *blocks, uint32_t wb, uint32_t hb,
                                 uint32_t bsize, uint32_t lv, uint32_t layer, uint32_t z, uint64_t *decode_ns) {
    uint32_t bpp;
    bool dst_eac = is_eac(b->format);
    bc_target_ex(b->bc_vf, b->bc_astc_mode != VK_BC_ASTC_NONE, dst_eac, &bpp, NULL);
    uint64_t out_size = bpp ? (uint64_t)wb * 4 * hb * 4 * bpp : (uint64_t)wb * hb * bc_out_block(b->bc_vf);
    VkSpan s = vk_transient(out_size, 16);
    bool measure_decode = bench_on();
    uint64_t decode_start = (decode_ns || measure_decode) ? SDL_GetTicksNS() : 0;

    /* Skip dynamic GPU-rendered BC shadow targets so transient readbacks never pollute astc_cache.pack. */
    AstcPack *apk = b->bc_shadow ? NULL : vk_astc_pack_global();
    bool apk_allow_low_ratio = false;
    bool apk_eligible = apk && out_size <= ASTC_PACK_MAX_RAW &&
                        astc_pack_format_eligible((uint32_t)b->bc_vf, (uint32_t)b->format, wb, hb,
                                                  vk_astc_pack_bc1_large_enabled(), &apk_allow_low_ratio);
    uint64_t apk_hi = 0, apk_lo = 0;
    bool apk_hit = false;
    if (apk_eligible) {
        uint64_t in_bytes = (uint64_t)wb * (uint64_t)hb * (uint64_t)bsize;
        uint8_t dmode = dst_eac ? 3u : b->bc_astc_mode;
        astc_pack_make_key((uint32_t)b->bc_vf, (uint32_t)b->format, dmode, wb, hb, blocks, (size_t)in_bytes,
                           &apk_hi, &apk_lo);
        apk_hit = astc_pack_lookup(apk, apk_hi, apk_lo, s.ptr, (size_t)out_size);
    }

    if (!apk_hit) {
        /* Decode into cached RAM when enqueueing to astc_pack so we never read back from the
         * write-combined Vulkan staging ring, then stream sequentially into s.ptr and hand ownership
         * of cached_dst directly to the async writer. */
        uint8_t *cached_dst = (apk_eligible && astc_pack_can_enqueue(apk, (size_t)out_size))
                                  ? (uint8_t *)malloc((size_t)out_size)
                                  : NULL;
        void *decode_dst = cached_dst ? (void *)cached_dst : s.ptr;
        if (bpp) {
            bc_decode(b->bc_vf, blocks, wb, hb, bsize, decode_dst, bpp);
        } else {
            uint64_t nblocks = (uint64_t)wb * hb;
            int threads = bc_parallel_threads_cfg();
            if (nblocks <= UINT32_MAX && vk_bc_parallel_should_split(b->bc_vf, wb, hb, true, threads)) {
                BcAstcTask task = {b->bc_vf, blocks, decode_dst, dst_eac};
                WdMark wm = vk_wd_enter(WD_R_BC_DECODE, (uint64_t)b->bc_vf);
                vk_bc_pool_run(&g_bc_pool, bc_astc_task, &task, (uint32_t)nblocks, 256, threads);
                vk_wd_leave(wm);
            } else if (dst_eac) {
                switch (b->bc_vf) {
                case VK_FORMAT_BC4_UNORM_BLOCK: bc4_to_eac(blocks, decode_dst, nblocks, 0); break;
                case VK_FORMAT_BC4_SNORM_BLOCK: bc4_to_eac(blocks, decode_dst, nblocks, 1); break;
                case VK_FORMAT_BC5_UNORM_BLOCK: bc5_to_eac(blocks, decode_dst, nblocks, 0); break;
                case VK_FORMAT_BC5_SNORM_BLOCK: bc5_to_eac(blocks, decode_dst, nblocks, 1); break;
                default: break;
                }
            } else {
                switch (b->bc_vf) {
                case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK:
                    bc3_to_astc(blocks, decode_dst, nblocks);
                    break;
                case VK_FORMAT_BC5_UNORM_BLOCK:
                    bc5_unorm_to_astc_la(blocks, decode_dst, nblocks);
                    break;
                default:
                    bc1_to_astc(blocks, decode_dst, nblocks);
                    break;
                }
            }
            if (dst_eac) {
                static uint64_t next_log = 1024;
                uint64_t n = bc_eac_fits();
                if (n >= next_log) {
                    next_log = n * 2;
                    LOG("[vk] EAC palettes fitted: %llu (warm-up %llu, state %d, phase %d)\n", (unsigned long long)n,
                        (unsigned long long)bc_eac_warm_fits(), bc_eac_warm_state(), bc_eac_warm_phase());
                }
            }
        }
        if (cached_dst) {
            memcpy(s.ptr, cached_dst, (size_t)out_size);
            astc_pack_enqueue_owned(apk, apk_hi, apk_lo, cached_dst, (size_t)out_size, apk_allow_low_ratio);
        }
    }
    if (decode_start) {
        uint64_t elapsed = SDL_GetTicksNS() - decode_start;
        if (decode_ns) *decode_ns = elapsed;
        if (measure_decode) bench_record(BP_BC_NS, elapsed);
    }
    uint32_t iw = level_w(b, lv), ih = level_h(b, lv);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = wb * 4, .bufferImageHeight = hb * 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, layer, 1}, .imageOffset = {0, 0, (int32_t)z},
                            .imageExtent = {iw < wb * 4 ? iw : wb * 4, ih < hb * 4 ? ih : hb * 4, 1}};
    vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, lv);
    vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    return out_size;
}

#endif

static uint64_t tex_discarded_bytes;

static void undiscard(TexBackend *b) {
    tex_discarded_bytes = tex_discarded_bytes > b->discarded ? tex_discarded_bytes - b->discarded : 0;
    b->discarded = 0;
    b->disc_hash = 0;
}

static void destroy_image(TexBackend *b) {
#ifdef __ANDROID__
    bc_shadow_destroy(b);
#endif
    views_forget(b);
    if (b->image || b->mem) defer((Dead){.img = b->image, .mem = b->mem});  // (never the same allocation twice)
    b->image = VK_NULL_HANDLE;
    b->mem = VK_NULL_HANDLE;
    undiscard(b);
    b->uploaded = false;
    b->data_hash = 0;
    b->sample_hash = 0;
    b->wgen = 0;
    b->full_wgen = 0;
}

// Live game textures: an in-place reboot (vk_textures_reset) destroys them all.
static NvnTexture **g_live;
static int g_nlive, g_cap_live;
// Their images' bytes on the GPU (the memory mappings log), *targets: the render targets' share (any thread: a racy sum)
uint64_t vk_texture_bytes(uint64_t *targets) {
    uint64_t all = 0, rt = 0;
    for (int i = 0; i < g_nlive; i++) {
        TexBackend *b = g_live[i] ? g_live[i]->backend : NULL;
        if (!b || !b->mem) continue;
        VmaAllocationInfo info;
        vmaGetAllocationInfo(g_vk.vma, b->mem, &info);
        all += info.size;
        if (vk_texture_scale_group(g_live[i]) != RS_NONE || renderer_format_is_depth(g_live[i]->format)) rt += info.size;
    }
    if (targets) *targets = rt;
    return all;
}
int vk_texture_count(void) {
    static int log_diag = -1;
    if (log_diag < 0) log_diag = getenv("LARECOMP_LOG_TEXDIAG") ? 1 : 0;
    if (log_diag) {
        extern uint64_t g_tex_stat_init, g_tex_stat_reinit, g_tex_stat_reused, g_tex_stat_fin_owner, g_tex_stat_fin_copy, g_tex_stat_reg;
        int fin_held = 0, dup_addr = 0, gpu_own = 0, upl = 0;
        for (int i = 0; i < g_nlive; i++) {
            NvnTexture *t = g_live[i];
            TexBackend *b = t->backend;
            if (t->finalized) fin_held++;
            if (b && b->gpu_owned) gpu_own++;
            if (b && b->uploaded) upl++;
            for (int j = 0; j < i; j++) {
                if (g_live[j]->addr && g_live[j]->addr == t->addr) { dup_addr++; break; }
            }
        }
        LOG("[tex-diag] live_vk=%d (fin_held=%d dup_addr=%d gpu_own=%d upl=%d) init=%llu reused=%llu reinit=%llu fin_own=%llu fin_copy=%llu reg=%llu\n",
            g_nlive, fin_held, dup_addr, gpu_own, upl,
            (unsigned long long)g_tex_stat_init, (unsigned long long)g_tex_stat_reused, (unsigned long long)g_tex_stat_reinit,
            (unsigned long long)g_tex_stat_fin_owner, (unsigned long long)g_tex_stat_fin_copy,
            (unsigned long long)g_tex_stat_reg);
        extern uint64_t g_tex_drain_ns, g_tex_drains;
        LOG("[tex-diag] slot replacements waited for the render thread: %llu, %.1f ms in all\n",
            (unsigned long long)__atomic_exchange_n(&g_tex_drains, 0, __ATOMIC_RELAXED),
            __atomic_exchange_n(&g_tex_drain_ns, 0, __ATOMIC_RELAXED) / 1e6);
        for (int i = g_nlive >= 3 ? g_nlive - 3 : 0; i < g_nlive; i++) {
            NvnTexture *t = g_live[i];
            LOG("[tex-sample #%d] addr=%llx %ux%ux%u fmt=%#x tgt=%u flags=%#x refs=%u fin=%d label=%s\n",
                i, (unsigned long long)t->addr, t->width, t->height, t->depth, t->format, t->target, t->flags, t->refs, t->finalized, t->label);
        }
    }
    return g_nlive;
}
// (diagnosis, exec.c vk_dump_watch_frame) the live texture over guest address addr with the most levels x layers
NvnTexture *vk_texture_at(uint64_t addr) {
    NvnTexture *best = NULL;
    for (int i = 0; i < g_nlive; i++) {
        NvnTexture *t = g_live[i];
        if (t->addr != addr || !t->backend) continue;
        if (!best || t->levels * t->layout.layers > best->levels * best->layout.layers) best = t;
    }
    return best;
}

static void live_add(NvnTexture *t, TexBackend *b) {
    if (g_nlive == g_cap_live) { g_cap_live = g_cap_live ? g_cap_live * 2 : 1024; g_live = realloc(g_live, g_cap_live * sizeof *g_live); }
    g_live[g_nlive++] = t;
    b->reg = g_nlive;
}
static void live_remove(TexBackend *b) {
    if (!b->reg) return;
    NvnTexture *last = g_live[--g_nlive];
    g_live[b->reg - 1] = last;
    if (last->backend) ((TexBackend *)last->backend)->reg = b->reg;
    b->reg = 0;
}

static TexBackend *tex_backend(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (b) {
        if (rs_stale(b)) {  // output resolution changed: reallocate
            destroy_image(b);
            create_image(t, b);
        }
        return b;
    }
    vk_collect_dead();
    b = calloc(1, sizeof *b);
    b->rs_group = tex_scale_group(t);
    create_image(t, b);
    t->backend = b;
    live_add(t, b);
    return b;
}

static void texture_snapshot_forget(TexBackend *b);
static void tex_check_forget(TexBackend *b);

void backend_texture_destroyed(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (!b) return;
#ifdef __ANDROID__
    extern void vk_async_drain(void);
    vk_async_drain();  // (the render thread idle: vulkan/async.c)
#endif
    extern void vk_alias_texture_destroyed(NvnTexture *t);  // (exec.c copy aliases: a source's contents handed over)
    vk_alias_texture_destroyed(t);
    live_remove(b);
    destroy_image(b);
    texture_snapshot_forget(b);
    tex_check_forget(b);
    free(b->pending_rgba);
    free(b);
    t->backend = NULL;
}


// Reboot (device.c backend_reset; GPU idle): every game texture and its views go.
void vk_textures_reset(void) {
    int n = g_nlive;
    extern void vk_alias_reset(void);
    vk_alias_reset();
    while (g_nlive > 0) backend_texture_destroyed(g_live[g_nlive - 1]);
    vk_collect_dead();
#ifdef __ANDROID__
    vk_bc_shadows_destroy();
    vk_tex_budget_reset(&tex_hash_budget);
#endif
    LOG("[vk] reboot: %d textures released\n", n);
}

// ================================================================== uploads (same change detection as metal.m)
static uint64_t full_hash_budget, full_hash_budget_frame;

// Low RAM (exec.c vk_low_ram): the periodic full hash of textures the page write tracking saw unwritten is left out
// (LARECOMP_TEX_PERIODIC=1 / 0); on a 4 GB tablet the game's memory is mostly in swap, and the safety net read every
// texture back in.
static bool tex_periodic(void) {
    static int on = -1;
    if (on < 0) {
        extern bool vk_low_ram(void);
        const char *e = getenv("LARECOMP_TEX_PERIODIC");
        on = e ? atoi(e) != 0 : !vk_low_ram();
        if (!on) LOG("[vk] textures: no periodic full hash of unwritten ones (low RAM)\n");
    }
    return on;
}

// Low RAM (exec.c vk_low_ram; LARECOMP_TEX_DISCARD=1 / 0): a sampled texture's guest bytes go back to the OS once
// uploaded - the guest copy of every texture otherwise sat in RAM next to its image. On a Galaxy Tab A9+ (3.4 GB)
// ~190 MB, and ~14.5 fps after 9 minutes instead of ~10 (2026-11-13). Only where the page write tracking watches it,
// so a CPU write (new contents) is still seen.
// Given back with MADV_PAGEOUT: the pages go to swap (zram) with their contents kept. MADV_DONTNEED (=2: as before)
// left zero pages, and the game counts on those bytes: it destroys a texture object and later makes a new one over the
// same memory without loading it again - the zoomed-in map's tiles (840x840 BC1) came back black after a pan or a
// zoom, and the minimap with them (#471 #478 #489: "dark map with RAM saving on"). Kernels without MADV_PAGEOUT
// (before Linux 5.4): MADV_COLD, the same contents kept, reclaimed first under pressure.
static int tex_discard_mode(void) {  // 0 off, 1 contents kept (pageout / cold), 2 zero pages (DONTNEED)
    static int on = -1;
    if (on < 0) {
        extern bool vk_low_ram(void);
        const char *e = getenv("LARECOMP_TEX_DISCARD");
        on = e ? atoi(e) : vk_low_ram() ? 1 : 0;
        if (on < 0 || on > 2) on = 1;
        if (on) LOG("[vk] textures: guest bytes given back after upload (low RAM; %s)\n",
                    on == 2 ? "zero pages, LARECOMP_TEX_DISCARD=2" : "to swap, contents kept");
    }
    return on;
}
static bool tex_discard(void) { return tex_discard_mode() != 0; }
static int tex_alias_logs;

// The guest bytes of the textures uploaded from memory, and of those discarded (the memory log)
uint64_t vk_texture_guest_bytes(uint64_t *discarded) {
    uint64_t all = 0;
    for (int i = 0; i < g_nlive; i++) {
        NvnTexture *t = g_live[i];
        TexBackend *b = t ? t->backend : NULL;
        if (!b || !b->uploaded || b->gpu_owned || !t->addr) continue;
        all += tegra_total_size(&t->layout);
    }
    if (discarded) *discarded = tex_discarded_bytes;
    return all;
}

// Four independent lanes (one serial multiply chain ran at ~1.5 bytes/cycle; dynamic textures are hashed every
// frame). Values are only compared within a run.
static uint64_t hash_full(const uint8_t *p, uint64_t n) { return vk_fast_hash_words(0xcbf29ce484222325ull, p, (size_t)n); }


// (1024 bytes spread over the texture: without page write tracking (Android) every check samples, and 4096 a texture -
// cache misses mostly - were ~10% of the render thread in the overworld; the periodic full hash stays the safety net)
static uint64_t fnv_sample(const uint8_t *p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
    uint64_t step = n > 1024 ? n / 1024 : 1;
    for (uint64_t i = 0; i < n; i += step) { h ^= p[i]; h *= 1099511628211ull; }
    return h ^ n;
}

static pthread_mutex_t pending_lock = PTHREAD_MUTEX_INITIALIZER;

// Guest texels for a scaled image (the CPU filled a render target: the title screen's save pictures): they go into a
// guest-size image of their own, then a filtered blit brings them to the allocation's size (SavageWindRecomp's).
static void upload_scaled(VkCommandBuffer cb, TexBackend *b, VkSpan s, VkBufferImageCopy rg, uint32_t gw, uint32_t gh) {
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = b->format,
                            .extent = {gw, gh, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage img;
    VmaAllocation mem;
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL) != VK_SUCCESS) return;
    vk_image_init_layout(cb, img, VK_IMAGE_ASPECT_COLOR_BIT);
    uint32_t lv = rg.imageSubresource.mipLevel, layer = rg.imageSubresource.baseArrayLayer;
    rg.imageSubresource.mipLevel = 0;
    rg.imageSubresource.baseArrayLayer = 0;
    rg.imageExtent = (VkExtent3D){gw, gh, 1};
    vkCmdCopyBufferToImage(cb, s.buf, img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    vk_full_barrier(cb);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)gw, (int32_t)gh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, layer, 1},
                      .dstOffsets = {{0, 0, 0}, {(int32_t)level_w(b, lv), (int32_t)level_h(b, lv), 1}}};
    bool lin = format_supports(b->format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    vkCmdBlitImage(cb, img, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    vk_full_barrier(cb);
    vk_defer_image(img, mem);
}

static void upload_pending(TexBackend *b) {
    pthread_mutex_lock(&pending_lock);
    void *px = b->pending_rgba;
    uint32_t w = b->pending_w, h = b->pending_h, stride = b->pending_stride;
    b->pending_rgba = NULL;
    pthread_mutex_unlock(&pending_lock);
    if (!px) return;
    bool scaled = b->scalable && (w != b->width || h != b->height);
    if (!scaled && w > b->width) w = b->width;
    if (!scaled && h > b->height) h = b->height;
    VkSpan s = vk_transient_copy(px, (uint64_t)stride * h, 16);
    free(px);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = stride / 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    VkCommandBuffer cb = vk_upload_cmd();
    if (scaled) { upload_scaled(cb, b, s, rg, w, h); return; }
    vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
}

// Upload conversion runs on the render thread. Keep one scratch allocation instead of one per mip/layer.
static uint8_t *upload_scratch;
static size_t upload_scratch_size;
static uint8_t *texture_scratch(size_t size) {
    if (size > upload_scratch_size) {
        uint8_t *next = realloc(upload_scratch, size);
        if (!next) abort();
        upload_scratch = next;
        upload_scratch_size = size;
    }
    return upload_scratch;
}

// Exact comparisons replace repeated hashing for stable dynamic textures without relying on page tracking.
// At most eight 1 MB snapshots. The hash tag prevents reuse after an upload bypassed this cache.
typedef struct { TexBackend *owner; uint64_t hash, size; uint8_t *bytes; } TextureSnapshot;
static TextureSnapshot texture_snapshots[8];
static void texture_snapshot_forget(TexBackend *b) {
    for (int i = 0; i < 8; i++) if (texture_snapshots[i].owner == b) texture_snapshots[i].owner = NULL;
}
static bool texture_unchanged(TexBackend *b, const uint8_t *mem, uint64_t size) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("LARECOMP_TEX_SNAPSHOTS"); enabled = !e || atoi(e) != 0; }
    if (!enabled || !size || size > (1u << 20)) return false;
    TextureSnapshot *e = &texture_snapshots[((uintptr_t)b >> 6) & 7];
    if (e->owner == b && e->hash == b->data_hash && e->size == size && !memcmp(e->bytes, mem, size)) return true;
    if (e->size != size) {
        uint8_t *next = realloc(e->bytes, size ? size : 1);
        if (!next) return false;
        e->bytes = next;
    }
    memcpy(e->bytes, mem, size);
    e->owner = b; e->hash = b->data_hash; e->size = size;
    return false;
}

uint64_t prof_tex_checks, prof_tex_samples, prof_tex_full, prof_tex_full_bytes, prof_tex_dyn, prof_tex_watch_skips;
// Opt-in CPU measurements only: no GPU queries, flushes or waits. Called on the texture upload path.
static bool texture_trace_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("LARECOMP_TEXTURE_TRACE"); on = e && atoi(e) != 0; }
    return on;
}
enum { TEX_TRACE_NATIVE, TEX_TRACE_BC, TEX_TRACE_ASTC };
static void texture_trace_record(int kind, uint64_t source, uint64_t upload, uint64_t decode_ns) {
    if (!texture_trace_on()) return;
    static uint64_t since, levels[3], source_bytes[3], upload_bytes[3], decode[3], max_decode[3];
    uint64_t now = SDL_GetTicksNS();
    if (!since) since = now;
    levels[kind]++; source_bytes[kind] += source; upload_bytes[kind] += upload; decode[kind] += decode_ns;
    if (decode_ns > max_decode[kind]) max_decode[kind] = decode_ns;
    if (now - since < 2000000000ull) return;
    static const char *const names[] = {"native", "bc-cpu", "astc-cpu"};
    for (int i = 0; i < 3; i++) {
        LOG("[texture-trace] window %.2fs frame %llu kind %s levels %llu source %.2fMiB staging %.2fMiB cpu-decode %.3fms max-level %.3fms\n",
            (now - since) / 1e9, (unsigned long long)vk_frame_counter(), names[i], (unsigned long long)levels[i],
            source_bytes[i] / 1048576.0, upload_bytes[i] / 1048576.0, decode[i] / 1e6, max_decode[i] / 1e6);
        levels[i] = source_bytes[i] = upload_bytes[i] = decode[i] = max_decode[i] = 0;
    }
    since = now;
}
static void tex_emit_image_barrier(VkCommandBuffer cb, const TexBackend *b, VkPipelineStageFlags2 src_stage,
                                   VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                .srcStageMask = src_stage,
                                .srcAccessMask = src_access,
                                .dstStageMask = dst_stage,
                                .dstAccessMask = dst_access,
                                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = b->image,
                                .subresourceRange = {b->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// ---- the sampled checks of textures not seen changing, on a helper thread (the render thread queues them and goes
// on): a sample that differs marks the texture (check_suspect), and its next use checks it on the render thread at once
// - instead of at its turn, one frame in eight. A change shows up a frame later at most than when the render thread
// sampled it itself. Destroying a texture waits for the helper to be done with it (tex_check_forget).
// LARECOMP_TEX_CHECK_THREAD=0: on the render thread, as before; LARECOMP_AB=<frames>:texhelper alternates it.
// Woken 16 checks at a time (and at each present: tex_check_kick) to avoid a futex syscall per check;
// LARECOMP_TEX_CHECK_BATCH=0 / LARECOMP_AB=<frames>:tcbatch alternates per-check wake.
enum { TCHECK_N = 1024 };
static struct {
    TexBackend *b;
    const uint8_t *mem;
    uint64_t size, expect;
    uint32_t hash_gen;
    uint8_t full_hash;
} tcheck_q[TCHECK_N];
static unsigned tcheck_head, tcheck_tail;  // (head: next to take; tail: next free - under tcheck_lock)
static TexBackend *tcheck_cur;             // (the one the helper is hashing now)
static uintptr_t tcheck_cancel_target;     // (__atomic builtins) target b being destroyed -> chunked hash aborts < 0.3 ms
static pthread_mutex_t tcheck_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tcheck_more = PTHREAD_COND_INITIALIZER, tcheck_idle = PTHREAD_COND_INITIALIZER;
static int tcheck_started;
uint64_t prof_tex_helper_jobs, prof_tex_helper_hits;
uint64_t prof_tex_periodic_async, prof_tex_periodic_deferred, prof_tex_periodic_hits, prof_tex_wt_o1_skips;
static void *tcheck_main(void *arg) {
    (void)arg;
#ifdef __ANDROID__
    uint32_t aff_epoch = 0;
#if defined(__ANDROID__) && defined(__ELF__)
    { extern uint32_t plat_cpu_affinity_epoch(void) __attribute__((weak)); if (plat_cpu_affinity_epoch) aff_epoch = plat_cpu_affinity_epoch(); }
#endif
#if defined(__ANDROID__) && defined(__ELF__)
    { extern bool plat_worker_thread_pin(void) __attribute__((weak)); if (plat_worker_thread_pin) plat_worker_thread_pin(); }
#endif
#endif
    pthread_mutex_lock(&tcheck_lock);
    for (;;) {
        while (tcheck_head == tcheck_tail) pthread_cond_wait(&tcheck_more, &tcheck_lock);
#ifdef __ANDROID__
        uint32_t cur_epoch = 0;
#if defined(__ANDROID__) && defined(__ELF__)
        { extern uint32_t plat_cpu_affinity_epoch(void) __attribute__((weak)); if (plat_cpu_affinity_epoch) cur_epoch = plat_cpu_affinity_epoch(); }
#endif
        if (cur_epoch != aff_epoch) {
            aff_epoch = cur_epoch;
        #if defined(__ANDROID__) && defined(__ELF__)
    { extern bool plat_worker_thread_pin(void) __attribute__((weak)); if (plat_worker_thread_pin) plat_worker_thread_pin(); }
#endif
        }
#endif
        unsigned i = tcheck_head++ % TCHECK_N;
        TexBackend *b = tcheck_q[i].b;
        if (!b) continue;  // (forgotten: tex_check_forget)
        const uint8_t *mem = tcheck_q[i].mem;
        uint64_t size = tcheck_q[i].size, expect = tcheck_q[i].expect;
        uint32_t job_gen = tcheck_q[i].hash_gen;
        bool is_full = tcheck_q[i].full_hash != 0;
        if (is_full && __atomic_load_n(&b->hash_gen, __ATOMIC_ACQUIRE) != job_gen) {
            __atomic_store_n(&b->check_queued, 0, __ATOMIC_RELEASE);
            continue;  // (stale queued periodic job: texture already re-uploaded/discarded)
        }
        tcheck_cur = b;
        pthread_mutex_unlock(&tcheck_lock);
        bool cancelled = false;
        bool differs = false;
        if (is_full) {
            uint64_t h = vk_fast_hash_words_cancellable(0x9E3779B97F4A7C15ull ^ size, mem, (size_t)size,
                                                        VK_TEX_HASH_CHUNK_BYTES, &tcheck_cancel_target,
                                                        (uintptr_t)b, &cancelled);
            if (!cancelled) differs = (h != expect);
        } else {
            differs = fnv_sample(mem, size) != expect;
        }
        pthread_mutex_lock(&tcheck_lock);
        bool forgetting = __atomic_load_n(&tcheck_cancel_target, __ATOMIC_ACQUIRE) == (uintptr_t)b;
        if (!forgetting) {
            __atomic_store_n(&b->check_queued, 0, __ATOMIC_RELEASE);
            if (!cancelled && differs &&
                (!is_full || __atomic_load_n(&b->hash_gen, __ATOMIC_ACQUIRE) == job_gen)) {
                __atomic_store_n(&b->check_suspect, 1, __ATOMIC_RELEASE);
                prof_tex_helper_hits++;
                if (is_full) prof_tex_periodic_hits++;
            }
        } else {
            __atomic_store_n(&tcheck_cancel_target, 0, __ATOMIC_RELEASE);
        }
        tcheck_cur = NULL;
        pthread_cond_broadcast(&tcheck_idle);
    }
    return NULL;
}
static bool tex_check_thread_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_TEX_CHECK_THREAD") || atoi(getenv("LARECOMP_TEX_CHECK_THREAD"));
    extern int vk_ab(const char *what);
    int ab = vk_ab("texhelper");
    return ab >= 0 ? ab == 1 : on;
}
static bool tex_periodic_async_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_TEX_PERIODIC_ASYNC");
        on = !e || atoi(e) != 0;
    }
    return on != 0 && tex_check_thread_on();
}
static bool tex_check_queue_ex(TexBackend *b, const uint8_t *mem, uint64_t size, uint64_t expect,
                               uint32_t hash_gen, bool full_hash) {  // false: full queue or already queued
    pthread_mutex_lock(&tcheck_lock);
    if (__atomic_load_n(&b->check_queued, __ATOMIC_ACQUIRE)) {
        pthread_mutex_unlock(&tcheck_lock);
        return false;
    }
    if (!tcheck_started) {
        pthread_t th;
        tcheck_started = pthread_create(&th, NULL, tcheck_main, NULL) == 0 ? 1 : -1;
#ifdef __ANDROID__
        if (tcheck_started > 0) pthread_setname_np(th, "tex check");
#endif
    }
    bool ok = tcheck_started > 0 && tcheck_tail - tcheck_head < TCHECK_N;
    if (ok) {
        __atomic_store_n(&b->check_queued, 1, __ATOMIC_RELEASE);
        tcheck_q[tcheck_tail++ % TCHECK_N] = (typeof(tcheck_q[0])){b, mem, size, expect, hash_gen, full_hash ? 1u : 0u};
        prof_tex_helper_jobs++;
        static int batch = -1;
        if (batch < 0) batch = !getenv("LARECOMP_TEX_CHECK_BATCH") || atoi(getenv("LARECOMP_TEX_CHECK_BATCH"));
        extern int vk_ab(const char *what);
        int ab = vk_ab("tcbatch");
        if (full_hash || !(ab >= 0 ? ab == 1 : batch) || tcheck_tail - tcheck_head >= 16)
            pthread_cond_signal(&tcheck_more);
    }
    pthread_mutex_unlock(&tcheck_lock);
    return ok;
}
static bool tex_check_queue(TexBackend *b, const uint8_t *mem, uint64_t size, uint64_t expect) {
    return tex_check_queue_ex(b, mem, size, expect, 0, false);
}
static bool try_queue_periodic_async(TexBackend *b, const uint8_t *mem, uint64_t total, uint64_t frame) {
    if (__atomic_load_n(&b->check_queued, __ATOMIC_ACQUIRE)) return false;
    if (!vk_tex_budget_take_async(&tex_hash_budget, total)) {
        prof_tex_periodic_deferred++;
        return false;
    }
    if (tex_check_queue_ex(b, mem, total, b->data_hash, __atomic_load_n(&b->hash_gen, __ATOMIC_RELAXED), true)) {
        b->full_frame = frame;
        prof_tex_periodic_async++;
        return true;
    }
    prof_tex_periodic_deferred++;
    return false;
}
void tex_check_kick(void) {  // (each present: the checks queued since the last wake)
    if (!tcheck_started) return;
    pthread_mutex_lock(&tcheck_lock);
    if (tcheck_tail != tcheck_head) pthread_cond_signal(&tcheck_more);
    pthread_mutex_unlock(&tcheck_lock);
}
static void tex_check_forget(TexBackend *b) {  // (before b is freed)
    pthread_mutex_lock(&tcheck_lock);
    for (unsigned i = tcheck_head; i != tcheck_tail; i++)
        if (tcheck_q[i % TCHECK_N].b == b) tcheck_q[i % TCHECK_N].b = NULL;
    if (tcheck_cur == b) {
        __atomic_store_n(&tcheck_cancel_target, (uintptr_t)b, __ATOMIC_RELEASE);
        while (tcheck_cur == b) pthread_cond_wait(&tcheck_idle, &tcheck_lock);
        __atomic_store_n(&tcheck_cancel_target, 0, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&tcheck_lock);
}

static bool upload_texture_impl(NvnTexture *t, TexBackend *b, bool for_rt_load) {
    if (!t->addr || t->target == 10) return false;
    uint64_t frame = vk_frame_counter();
    if (!for_rt_load && b->uploaded && b->checked_frame == frame) return false;
    // A texture that never changed since its upload is checked every 8th frame - but a linear one (flag 0x40 / 0x10)
    // every frame: BOTW fills its terrain height tiles (256x256 R16, 64x64, linear) on the CPU and draws them into the
    // terrain's arrays (512x512x8 RGBA8) right away, once. Read up to 7 frames late, an array layer was built from the
    // tile's old contents and kept them: the stretched "curtains" after a fast travel or a tower, until the save was
    // loaded again (2026-11-01, POCO, 1.9.0: in two sessions of fast travels none with every frame, and the first ones
    // back at once with every 8th; a bisection over the GPU-drawn textures had pointed at that array). There are few
    // linear textures, and page tracking makes most checks free. LARECOMP_LIN_STAGGER=1: every 8th frame, as before.
    static int lin_every = -1;
    if (lin_every < 0) lin_every = !getenv("LARECOMP_LIN_STAGGER");
    if (!for_rt_load && b->uploaded && !b->dynamic && !(lin_every && (t->flags & 0x50)) &&
        ((frame + ((uintptr_t)b >> 6)) & 7) && !__atomic_load_n(&b->check_suspect, __ATOMIC_ACQUIRE))
        return false;
    const FormatInfo *fi = t->layout.fmt;
    if (!fi || !fi->bpb) return false;
    VkFmt mf = fmt_of(t->format);
    uint64_t total = tegra_total_size(&t->layout);
    b->checked_frame = frame;
    prof_tex_checks++;
    bool suspect = __atomic_load_n(&b->check_suspect, __ATOMIC_ACQUIRE) && __atomic_exchange_n(&b->check_suspect, 0, __ATOMIC_ACQ_REL);
    if (t->flags & 0x10) b->dynamic = true;
    vk_tex_budget_begin(&tex_hash_budget, frame);
    const uint8_t *mem = (const uint8_t *)(uintptr_t)t->addr;
    static int always_full = -1;
    if (always_full < 0) always_full = getenv("LARECOMP_TEX_FULLHASH") ? 1 : 0;
    bool full = for_rt_load || b->dynamic || !b->uploaded || always_full || suspect;
    // Staggered periodic safety-net expiry ([120..183] frames) breaks the 120 % 8 == 0 phase-lock;
    // periodic full-hash verification of unwritten textures runs asynchronously on cpu0-3 in 1 MiB chunks.
    uint64_t periodic_interval = vk_tex_periodic_interval((uintptr_t)b >> 6);
    bool periodic_due = b->uploaded && !for_rt_load && !always_full && (frame - b->full_frame >= periodic_interval);
    bool async_periodic = tex_periodic_async_on();
    if (!b->tp) b->tp = texpatch_identify(t) + 1;  // (button prompts / Hero Mode icon: re-uploaded when their look changes)
    bool restyle = b->tp > 0 && b->uploaded && b->tp_gen != texpatch_generation();
    // The OS's page write tracking (exec.c vk_pages_changed_fast, shared with the vertex cache): texture memory the CPU
    // hasn't written since the last check is not hashed at all (O(1) dirty-gen fastpath avoids rescanning cold pages).
    // The periodic full hash stays as a safety net (offloaded to cpu0-3 when async_periodic is active). LARECOMP_VK_TEX_WATCH=0: off.
    static int watch = -1;
    if (watch < 0) { const char *e = getenv("LARECOMP_VK_TEX_WATCH"); watch = !e || atoi(e) != 0; }
    // Pages the CPU wrote are hashed whole, never only sampled: this check takes the written-since mark, so a change the
    // sample missed was then never seen until the periodic full hash, which a large texture waits long for (its budget).
    // In TOTK the font's glyph cache (R8 2048x4096, written a few letters at a time) kept new letters missing.
    // LARECOMP_TEX_WATCH_FULL=0: sampled, as before.
    static int watch_full = -1;
    if (watch_full < 0) { const char *e = getenv("LARECOMP_TEX_WATCH_FULL"); watch_full = !e || atoi(e) != 0; }
    bool tracked = false;
    int pages_ch = -1;
    uint32_t prev_wgen = b->wgen, now = 0;
    if (watch && !always_full) {
        extern int vk_pages_changed_fast(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now,
                                         uint64_t *wt_clean_gen, uint32_t *wt_vc_epoch, uint64_t *o1_skips);
        int ch = vk_pages_changed_fast(t->addr, total, b->wgen, &now, &b->wt_clean_gen, &b->wt_vc_epoch, &prof_tex_wt_o1_skips);
        pages_ch = ch;
        if (ch > 0 && watch_full) full = true;
        if (ch >= 0) {
            tracked = true;
            b->wgen = now;
            if (ch && b->discarded) {  // (written after its bytes were given back: the rest of it reads zeros now)
                static int n;
                if (n++ < 60)
                    LOG("[discard] frame %llu: written after discard: %ux%ux%u fmt %#x levels %u layers %u flags %#x target %u at %llx+%llx\n",
                        (unsigned long long)frame, t->width, t->height, t->depth, t->format, t->layout.levels,
                        t->layout.layers, t->flags, t->target, (unsigned long long)t->addr, (unsigned long long)total);
            }
            if (!ch && b->uploaded && !restyle && !suspect && (!for_rt_load || prev_wgen == b->full_wgen)) {
                // (low RAM: no periodic full hash of a texture the CPU hasn't written - it read every texture back
                // in from swap, ~90 MB each 2 s on a 4 GB tablet; LARECOMP_TEX_PERIODIC=1 / 0)
                if (for_rt_load) b->full_wgen = now;
                if (for_rt_load || !periodic_due || !tex_periodic()) { prof_tex_watch_skips++; return false; }
                if (vk_tex_periodic_should_offload(async_periodic, b->uploaded, for_rt_load, restyle,
                                                   b->discarded != 0, suspect, (t->flags & 0x50) != 0, ch,
                                                   b->dynamic)) {
                    try_queue_periodic_async(b, mem, total, frame);
                    return false;
                }
                if (!vk_tex_budget_take_sync(&tex_hash_budget, total, !async_periodic)) {
                    prof_tex_watch_skips++;
                    return false;
                }
                full = true;
            }
        }
    }
    if (!full && periodic_due && tex_periodic()) {
        if (vk_tex_periodic_should_offload(async_periodic, b->uploaded, for_rt_load, restyle, b->discarded != 0,
                                           suspect, (t->flags & 0x50) != 0, pages_ch, b->dynamic)) {
            if (try_queue_periodic_async(b, mem, total, frame)) return false;
        } else if (vk_tex_budget_take_sync(&tex_hash_budget, total, !async_periodic)) {
            full = true;
        }
    }
    if (!for_rt_load && b->uploaded && b->dynamic && !always_full && !restyle && !periodic_due && texture_unchanged(b, mem, total)) return false;
    if (!full && !restyle) {
        prof_tex_samples++;
        // (a non-linear texture not seen changing: its sample on the helper thread, unless that already found it differing)
        if (!suspect && b->uploaded && !b->dynamic && !(lin_every && (t->flags & 0x50)) && tex_check_thread_on() &&
            tex_check_queue(b, mem, total, b->sample_hash))
            return false;
        uint64_t sh = fnv_sample(mem, total);
        if (sh == b->sample_hash) return false;
    }
    prof_tex_full++; prof_tex_full_bytes += total; if (b->dynamic) prof_tex_dyn++;
    uint64_t h = hash_full(mem, total), last_full = b->full_frame, old_sample = b->sample_hash;
    b->full_frame = frame;
    b->sample_hash = fnv_sample(mem, total);
    if (b->discarded && h == b->disc_hash && !restyle) {
        if (tracked) b->full_wgen = now;
        return false;  // (its zero pages, as discarded: nothing new)
    }
    if (b->uploaded && h == b->data_hash && !restyle) {
        if (tracked) b->full_wgen = now;
        return false;
    }
    if (!b->uploaded && tex_discard() && tex_alias_logs < 40) {  // (a new texture over discarded bytes: it reads zeros)
        for (int i = 0; i < g_nlive; i++) {
            NvnTexture *e = g_live[i];
            TexBackend *eb = e ? e->backend : NULL;
            if (!eb || eb == b || !eb->discarded || !e->addr) continue;
            uint64_t ee = e->addr + tegra_total_size(&e->layout);
            if (e->addr >= t->addr + total || ee <= t->addr) continue;
            tex_alias_logs++;
            LOG("[discard] frame %llu: %ux%ux%u fmt %#x levels %u at %llx+%llx first uploaded over the discarded %ux%ux%u fmt "
                "%#x levels %u at %llx+%llx\n", (unsigned long long)frame, t->width, t->height, t->depth, t->format,
                t->layout.levels, (unsigned long long)t->addr, (unsigned long long)total, e->width, e->height, e->depth,
                e->format, e->layout.levels, (unsigned long long)e->addr, (unsigned long long)(ee - e->addr));
            break;
        }
    }
    if (b->uploaded && h != b->data_hash && !b->dynamic && !always_full) {
        // LARECOMP_LOG_TEX_MISS=1 (diagnosis): a change the sampled check didn't see, found by the periodic full hash -
        // the texture showed its old contents meanwhile (the stretched-terrain curtains after a tower: gone with
        // LARECOMP_TEX_FULLHASH=1, 2026-10-26)
        static int on = -1, n;
        if (on < 0) on = getenv("LARECOMP_LOG_TEX_MISS") != NULL;
        if (on && n++ < 200)
            LOG("[texmiss] frame %llu: %ux%ux%u fmt %#x flags %#x target %u levels %u at %llx+%llx changed, found %llu frames "
                "after the last full hash; the samples %s\n", (unsigned long long)frame, t->width, t->height, t->depth,
                t->format, t->flags, t->target, t->levels, (unsigned long long)t->addr, (unsigned long long)total,
                (unsigned long long)(frame - last_full), b->sample_hash == old_sample ? "unchanged (missed)" : "changed");
    }
    if (b->uploaded && h != b->data_hash) b->dynamic = true;
    if (b->tp > 0) b->tp_gen = texpatch_generation();
    {   // LARECOMP_LOG_STALE_UPLOAD=1 (diagnosis): an upload from guest memory that a render target the GPU drew into
        // covers - its object's own image, where the drawing never reaches memory: the texture reads what was there
        // before (MacNativeGames PR #511: BOTW's terrain height map, drawn through one object and sampled through
        // another, kept zeros - Link's feet under the ground). Each pair once, 60 at most.
        static int on = -1, n;
        if (on < 0) on = getenv("LARECOMP_LOG_STALE_UPLOAD") != NULL;
        for (int i = 0; on && n < 60 && i < g_nlive; i++) {
            NvnTexture *e = g_live[i];
            if (e == t || !e->addr || !e->backend || !((TexBackend *)e->backend)->gpu_owned) continue;
            uint64_t ee = e->addr + tegra_total_size(&e->layout);
            if (e->addr >= t->addr + total || ee <= t->addr) continue;
            n++;
            LOG("[stale] frame %llu: %ux%u fmt %#x flags %#x at %llx+%llx uploaded from memory under the drawn target "
                "%ux%u fmt %#x flags %#x at %llx+%llx\n", (unsigned long long)frame, t->width, t->height, t->format, t->flags,
                (unsigned long long)t->addr, (unsigned long long)total, e->width, e->height, e->format, e->flags,
                (unsigned long long)e->addr, (unsigned long long)(ee - e->addr));
        }
    }
    bench_add(BP_TEX_BYTES, total);
    bool in_main = for_rt_load && b->uploaded;
    b->data_hash = h;
    __atomic_fetch_add(&b->hash_gen, 1, __ATOMIC_RELEASE);
    b->wt_clean_gen = 0;
    b->uploaded = true;
    if (tracked) b->full_wgen = now;
    undiscard(b);
#ifdef __ANDROID__
    if (b->format != mf.vf && !b->astc_bw && !b->bc_vf) return false;  // unsupported format: nothing sensible to copy
#else
    if (b->format != mf.vf && !b->astc_bw) return false;  // unsupported format: nothing sensible to copy
#endif
    uint64_t bench_upload_start = bench_clock();
    VkCommandBuffer cb;
    if (in_main) {
        // Already uploaded once: earlier draws in s->main (or s->upload's prior copy) may reference the old contents.
        // End any previous open pass, record the replacement in program order on s->main, wait for all prior reads/
        // writes on b->image (WAR/WAW) before TRANSFER_WRITE, and publish to subsequent attachment/shader/transfer
        // consumers (RAW/WAW) below.
#ifdef __ANDROID__
        if (b->image) 
#endif
        vk_end_pass();
        cb = vk_cmd();
        tex_emit_image_barrier(cb, b, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    } else {
        cb = vk_upload_cmd();
    }
    uint32_t layers = t->layout.layers ? t->layout.layers : 1;
    if (layers > b->layers && b->depth == 1) layers = b->layers;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    // Linear textures: flag 0x10, rows t->stride apart; flag 0x40 (BOTW's terrain height tiles, 256x256 R16 filled by the
    // CPU) too, rows packed at their width - their stride field doesn't fit their storage. Read as block-linear, those
    // tiles gave the terrain's heights in stripes: walls stretched into vertical "curtains", spikes in the shrine.
    bool linear = (t->flags & 0x50) != 0;
#define LIN_STRIDE(row_bytes) ((t->flags & 0x10) ? t->stride : (uint64_t)(row_bytes))
    uint32_t levels = t->layout.levels < b->levels + b->skip ? t->layout.levels : b->levels + b->skip;  // (guest levels; b->skip: the image starts at that one)
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t lv = b->skip; lv < levels; lv++) {
            LevelLayout l = tegra_level(&t->layout, lv);
            uint32_t il = lv - b->skip;  // (the image's level)
            if (b->astc_bw) {  // blocks -> linear block rows -> RGBA8 texels
                const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
                uint8_t *blocks = texture_scratch((uint64_t)l.wb * l.hb * 16);
                if (linear) for (uint32_t y = 0; y < l.hb; y++) memcpy(blocks + (uint64_t)y * l.wb * 16, src + (uint64_t)y * LIN_STRIDE(l.wb * 16), l.wb * 16);
                else tegra_deswizzle(src, blocks, l.wb, l.hb, 1, 16, l.block_height_log2, l.block_depth_log2);
                if (b->tp > 0 && layer == 0) texpatch_apply(b->tp - 1, lv, blocks, l.w, l.h, l.wb * 16);
                VkSpan s = vk_transient((uint64_t)l.w * l.h * 4, 16);
                bool measure_decode = bench_on();
                uint64_t decode_start = (texture_trace_on() || measure_decode) ? SDL_GetTicksNS() : 0;
                astc_decode_ldr(blocks, l.w, l.h, b->astc_bw, b->astc_bh, b->astc_srgb, s.ptr);
                uint64_t decode_ns = decode_start ? SDL_GetTicksNS() - decode_start : 0;
                if (measure_decode) bench_record(BP_ASTC_NS, decode_ns);
                VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = l.w, .bufferImageHeight = l.h,
                                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, il, layer, 1},
                                        .imageExtent = {l.w < level_w(b, il) ? l.w : level_w(b, il), l.h < level_h(b, il) ? l.h : level_h(b, il), 1}};
                vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
                texture_trace_record(TEX_TRACE_ASTC, (uint64_t)l.wb * l.hb * 16, (uint64_t)l.w * l.h * 4, decode_ns);
                if (texture_trace_on()) tt_note_upload(t, b, (uint64_t)l.wb * l.hb, (uint64_t)l.wb * l.hb * 16, (uint64_t)l.w * l.h * 4, decode_ns);
                continue;
            }
#ifdef __ANDROID__
            if (b->bc_vf) {  // blocks -> linear block rows -> texels (bc_upload_blocks)
                uint32_t bsize = fi->bpb;
                const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
                uint8_t *blocks = texture_scratch((uint64_t)l.wb * l.hb * bsize);
                if (linear) for (uint32_t y = 0; y < l.hb; y++) memcpy(blocks + (uint64_t)y * l.wb * bsize, src + (uint64_t)y * LIN_STRIDE(l.wb * bsize), l.wb * bsize);
                else tegra_deswizzle(src, blocks, l.wb, l.hb, 1, bsize, l.block_height_log2, l.block_depth_log2);
                if (b->tp > 0 && layer == 0) texpatch_apply(b->tp - 1, lv, blocks, l.w, l.h, l.wb * bsize);
                uint64_t decode_ns = 0;
                uint64_t out_size = bc_upload_blocks(cb, b, blocks, l.wb, l.hb, bsize, il, layer, 0, texture_trace_on() ? &decode_ns : NULL);
                texture_trace_record(TEX_TRACE_BC, (uint64_t)l.wb * l.hb * bsize, out_size, decode_ns);
                if (texture_trace_on()) tt_note_upload(t, b, (uint64_t)l.wb * l.hb, (uint64_t)l.wb * l.hb * bsize, out_size, decode_ns);
                continue;
            }
#endif
            uint32_t row = l.wb * fi->bpb;
            uint64_t sz = (uint64_t)row * l.hb * l.d;
            bool expand = mf.expand_rgb && fi->bpb == 3;
            bool depth16_expand = vk_depth16_wide(t->format, b->format);
            uint32_t out_row = expand || depth16_expand ? l.wb * 4 : row;
            VkSpan s = vk_transient((uint64_t)out_row * l.hb * l.d, 16);
            uint8_t *lin = expand || depth16_expand ? texture_scratch(sz) : s.ptr;
            const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
            if (linear) {
                for (uint32_t y = 0; y < l.hb; y++) memcpy(lin + (uint64_t)y * row, src + (uint64_t)y * LIN_STRIDE(row), row);
            } else {
                tegra_deswizzle(src, lin, l.wb, l.hb, l.d, fi->bpb, l.block_height_log2, l.block_depth_log2);
            }
            {   // LARECOMP_DUMP_TEX=<w>x<h>x<d>,<path prefix>: level 0 of each upload of that shape, guest bytes (.raw)
                // and deswizzled (.lin), the first 8 (diagnosis)
                static int dw = -1, dh, dd, ndump;
                static char dpre[256];
                if (dw < 0) {
                    dw = 0;
                    const char *e = getenv("LARECOMP_DUMP_TEX");
                    if (e && sscanf(e, "%dx%dx%d,%255s", &dw, &dh, &dd, dpre) != 4) dw = 0;
                }
                if (dw && lv == 0 && layer == 0 && (int)t->width == dw && (int)t->height == dh && (int)t->depth == dd &&
                    ndump < 8) {
                    char p[300];
                    snprintf(p, sizeof p, "%s%d.lin", dpre, ndump);
                    FILE *f = fopen(p, "wb");
                    if (f) { fwrite(lin, 1, sz, f); fclose(f); }
                    snprintf(p, sizeof p, "%s%d.raw", dpre, ndump);
                    f = fopen(p, "wb");
                    if (f) { fwrite(src, 1, tegra_level(&t->layout, 0).offset + tegra_layer_size(&t->layout), f); fclose(f); }
                    LOG("[tex] dump %d: %ux%ux%u fmt %#x bh %u bd %u linear %d at %llx -> %s\n", ndump, t->width, t->height,
                        t->depth, t->format, l.block_height_log2, l.block_depth_log2, linear, (unsigned long long)t->addr, p);
                    ndump++;
                }
            }
            if (b->tp > 0 && layer == 0) texpatch_apply(b->tp - 1, lv, lin, l.w, l.h, row);
            if (expand) {  // RGB8 -> RGBA8
                uint8_t *o = s.ptr;
                uint64_t n = (uint64_t)l.wb * l.hb * l.d;
                for (uint64_t i = 0; i < n; i++) { o[i * 4] = lin[i * 3]; o[i * 4 + 1] = lin[i * 3 + 1]; o[i * 4 + 2] = lin[i * 3 + 2]; o[i * 4 + 3] = 255; }
            } else if (depth16_expand) {  // NVN's normalized D16 texels -> the D32 or D24 image (depth16)
                uint32_t *out = s.ptr;
                uint64_t n = (uint64_t)l.wb * l.hb * l.d;
                for (uint64_t i = 0; i < n; i++) {
                    uint16_t value;
                    memcpy(&value, lin + i * 2, sizeof value);
                    out[i] = vk_depth16_out(value, b->format);
                }
            }
            uint32_t w = l.w, hh = l.h, d = l.d;
            // the copy stays inside the image's level: a texture allocated at the internal resolution (16:9, render
            // target sized) can still be filled from the CPU - the save slots' screenshots on the title screen. Its
            // full-size data overran the scaled image (only the width was clamped): GPU writes past the allocation,
            // a device loss below 1x after a seed switch.
            if (w > level_w(b, il)) w = level_w(b, il);
            if (hh > level_h(b, il)) hh = level_h(b, il);
            VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = l.wb * fi->bw, .bufferImageHeight = l.hb * fi->bh,
                                    .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect, il,
                                                         b->depth > 1 ? 0 : layer, 1},
                                    .imageExtent = {w, b->base_type == VK_IMAGE_VIEW_TYPE_1D || b->base_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? 1 : hh,
                                                    b->depth > 1 ? d : 1}};
            if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) continue;  // packed D/S: no CPU layout
            if (b->scalable && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT && b->depth == 1 &&
                (l.w != level_w(b, il) || l.h != level_h(b, il))) {
                upload_scaled(cb, b, s, rg, l.w, l.h);
                continue;
            }
            vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
            texture_trace_record(TEX_TRACE_NATIVE, sz, (uint64_t)out_row * l.hb * l.d, 0);
            if (texture_trace_on()) tt_note_upload(t, b, (uint64_t)l.wb * l.hb * l.d, sz, (uint64_t)out_row * l.hb * l.d, 0);
        }
    }
    if (in_main) {
        VkAccessFlags2 att_access = (b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
            ? (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
            : (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        tex_emit_image_barrier(cb, b, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                   VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               att_access | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                                   VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    }
    bench_elapsed(BP_TEX_NS, bench_upload_start);
#ifdef __ANDROID__
    // (low RAM: tex_discard) its guest bytes back to the OS: the whole pages inside it, once its
    // contents are in the image (the copies above took them). Not dynamic, linear, drawn-into or restyled ones.
    if (tex_discard() && tracked && !b->dynamic && !linear && b->rs_group == RS_NONE && !b->gpu_owned && !b->scalable &&
        b->tp <= 0 && total >= (64u << 10)) {
        uint64_t lo = (t->addr + 0xFFF) & ~0xFFFull, hi = (t->addr + total) & ~0xFFFull;
        bool zero = tex_discard_mode() == 2;
        static int pageout = 1;  // (MADV_PAGEOUT refused once - EINVAL, an older kernel: MADV_COLD from then on)
        int adv = zero ? MADV_DONTNEED : pageout ? MADV_PAGEOUT : MADV_COLD;
        int r = hi > lo ? madvise((void *)(uintptr_t)lo, hi - lo, adv) : -1;
        if (r && !zero && pageout && errno == EINVAL) {
            pageout = 0;
            LOG("[vk] textures: MADV_PAGEOUT not supported, MADV_COLD instead\n");
            r = madvise((void *)(uintptr_t)lo, hi - lo, MADV_COLD);
        }
        if (!r) {
            undiscard(b);
            b->discarded = hi - lo;
            b->wt_clean_gen = 0;
            tex_discarded_bytes += b->discarded;
            if (zero) {
                b->disc_hash = hash_full(mem, total);
                b->sample_hash = fnv_sample(mem, total);
            } else
                b->disc_hash = h;  // (the contents stay: reading them now would only bring the pages straight back)
        }
    }
#endif
    return true;
}

static void upload_texture(NvnTexture *t, TexBackend *b) { (void)upload_texture_impl(t, b, false); }

TexBackend *vk_tex(NvnTexture *t, bool for_render) {
    TexBackend *b = tex_backend(t);
    if (b->pending_rgba) upload_pending(b);
    if (for_render && !b->gpu_owned && t->addr) {  // (LARECOMP_LOG_STALE_UPLOAD: textures uploaded before, over it)
        static int on = -1, n;
        if (on < 0) on = getenv("LARECOMP_LOG_STALE_UPLOAD") != NULL;
        uint64_t te = t->addr + tegra_total_size(&t->layout);
        for (int i = 0; on && n < 60 && i < g_nlive; i++) {
            NvnTexture *e = g_live[i];
            TexBackend *eb = e->backend;
            if (e == t || !e->addr || !eb || eb->gpu_owned || !eb->uploaded) continue;
            uint64_t ee = e->addr + tegra_total_size(&e->layout);
            if (e->addr >= te || ee <= t->addr) continue;
            n++;
            LOG("[stale] frame %llu: target %ux%u fmt %#x flags %#x at %llx+%llx first drawn over %ux%u fmt %#x flags %#x "
                "at %llx+%llx, uploaded from memory\n", (unsigned long long)vk_frame_counter(), t->width, t->height, t->format,
                t->flags, (unsigned long long)t->addr, (unsigned long long)(te - t->addr), e->width, e->height, e->format,
                e->flags, (unsigned long long)e->addr, (unsigned long long)(ee - e->addr));
        }
    }
    if (for_render) b->gpu_owned = true;
    else if (!b->gpu_owned) {
        extern uint64_t prof_up_ns;
        uint64_t t0 = prof_up_ns != ~0ull ? SDL_GetTicksNS() : 0;
        upload_texture(t, b);
        if (prof_up_ns != ~0ull) {
            extern uint64_t prof_up_cum;  // (exec.c: per-frame in LARECOMP_LOG_PACE)
            uint64_t d = SDL_GetTicksNS() - t0;
            prof_up_ns += d, prof_up_cum += d;
        }
    }
    return b;
}

void renderer_mark_gpu_owned(NvnTexture *t) { tex_backend(t)->gpu_owned = true; }
bool renderer_is_gpu_owned(NvnTexture *t) { return tex_backend(t)->gpu_owned; }

bool renderer_texture_scalable(NvnTexture *t) { return tex_backend(t)->scalable; }
uint8_t vk_texture_scale_group(NvnTexture *t) { return tex_backend(t)->rs_group; }

// Render at the scale of `like` from now on (another attachment of the same pass): a target drawn into together with
// scaled ones (its contents so far, kept at the guest size, are dropped: the pass about to run writes it)
void vk_make_scalable_like(NvnTexture *t, NvnTexture *like) {
    TexBackend *b = tex_backend(t);
    uint8_t g = tex_backend(like)->rs_group;
    if (b->rs_group || !g || (t->target != 1 && t->target != 4) || t->samples > 1) return;  // (a group stays)
    b->rs_group = g;
    destroy_image(b);
    create_image(t, b);
}
void backend_pool_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

// Host-produced texel data (decoded video, any thread): applied on the render thread at the texture's next use.
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
#ifdef __ANDROID__
    extern void vk_async_drain(void);
    vk_async_drain();  // (the render thread idle: vulkan/async.c)
#endif
    TexBackend *b = t->backend;
    if (!b) return;  // the game binds the texture before decoding into it; first frames may arrive earlier
    void *copy = malloc((size_t)stride * h);
    memcpy(copy, rgba, (size_t)stride * h);
    pthread_mutex_lock(&pending_lock);
    free(b->pending_rgba);
    b->pending_rgba = copy;
    b->pending_w = w; b->pending_h = h; b->pending_stride = stride;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
}

// ================================================================== views
#define VIEW_TAB 16384
typedef struct { TexBackend *b; uint64_t k1, k2; VkImageView view; } ViewEnt;
static ViewEnt view_tab[VIEW_TAB];

// Views may still be referenced by submitted or pending work: destroyed once that has completed.
void vk_views_forget(TexBackend *b) { views_forget(b); }
uint32_t vk_view_gen;  // bumped whenever a cached view may be destroyed (exec.c's per-frame texture memo)
void vk_texture_views_drop(TexBackend *b);  // (lsfg/lsfg_present.c: its outputs, before they go)
static void views_forget(TexBackend *b) {
    static int check = -1;
    if (check < 0) check = getenv("LARECOMP_VIEWS_CHECK") && atoi(getenv("LARECOMP_VIEWS_CHECK"));
    vk_view_gen++;
    if (b->view_count <= 4) {
        for (int i = 0; i < b->view_count; i++) {
            ViewEnt *e = &view_tab[b->view_slots[i]];
            if (e->b == b) { defer((Dead){.view = e->view}); e->b = NULL; e->view = VK_NULL_HANDLE; }
        }
    }
    if (b->view_count > 4 || check) {
        int left = 0;
        for (int i = 0; i < VIEW_TAB; i++)
            if (view_tab[i].b == b) { defer((Dead){.view = view_tab[i].view}); view_tab[i].b = NULL; view_tab[i].view = VK_NULL_HANDLE; left++; }
        if (check && b->view_count <= 4 && left) LOG("[vk] views_forget: %d view(s) not in the texture's slots\n", left);
    }
    b->view_count = 0;
}

VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect) {
    uint64_t k1 = (uint64_t)type | (uint64_t)fmt << 8 | (uint64_t)lv0 << 40 | (uint64_t)nlv << 48 | (uint64_t)aspect << 56;
    uint64_t k2 = (uint64_t)ly0 | (uint64_t)nly << 16 | (uint64_t)sw.r << 32 | (uint64_t)sw.g << 40 | (uint64_t)sw.b << 48 | (uint64_t)sw.a << 56;
    uint64_t h = ((uint64_t)(uintptr_t)b * 0x9E3779B97F4A7C15ull) ^ (k1 * 0xC2B2AE3D27D4EB4Full) ^ (k2 * 0x165667B19E3779F9ull);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VIEW_TAB - 1);
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VIEW_TAB - 1)) {
        ViewEnt *e = &view_tab[slot];
        if (e->b == b && e->k1 == k1 && e->k2 == k2) return e->view;
        if (!e->b) break;
    }
    extern uint64_t prof_views_created;
    prof_views_created++;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = b->image, .viewType = type,
                                .format = fmt, .components = sw, .subresourceRange = {aspect, lv0, nlv, ly0, nly}};
    VkImageView v;
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &v) != VK_SUCCESS) {
        static int nfail;
        if (nfail++ < 20) LOG("[vk] view failed: type %d fmt %d (image fmt %d) levels %u+%u layers %u+%u\n", type, fmt, b->format, lv0, nlv, ly0, nly);
        return VK_NULL_HANDLE;
    }
    dv_set(v, false);  // (#176: a handle the driver hands out again is alive)
    ViewEnt *e = &view_tab[slot];
    if (e->b) { defer((Dead){.view = e->view}); vk_view_gen++; }  // evict (16 probes taken)
    *e = (ViewEnt){b, k1, k2, v};
    if (b->view_count < 4) b->view_slots[b->view_count++] = (uint16_t)slot;
    else b->view_count = 5;
    return v;
}

static VkImageViewType view_type_for(int textype) {
    switch (textype) {
    case TEXTYPE_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case TEXTYPE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case TEXTYPE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TEXTYPE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TEXTYPE_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TEXTYPE_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static const VkComponentMapping IDENTITY = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};

// Draws into 3D textures (vk_view): LARECOMP_3D_RT=0 none / 1 level 0 only / 2 every level (default: 2, 0 on
// Qualcomm's driver, which lost the device on them)
static int rt3d_mode(void) {
    static int rt3d = -1;
    if (rt3d < 0) {
        extern bool vk_driver_is_qualcomm(void);
        const char *e = getenv("LARECOMP_3D_RT");
        rt3d = e ? atoi(e) : vk_driver_is_qualcomm() ? 0 : 2;
    }
    return rt3d;
}

// render: attachment view (one level, one layer). Otherwise a sampled view of type want_textype (TEXTYPE_*),
// with the NVN component swizzle, converting between compatible types the way renderer.m does.
static VkFormat view_format(VkFormat base_fmt, VkFormat bc_vf, uint8_t bc_astc_mode, VkImageAspectFlags aspect,
                            bool fixed_fmt, VkFormat view_alt, const NvnTexture *t, const NvnTextureView *v,
                            bool has_view, bool warn) {
    if (!has_view) v = NULL;
    VkFormat fmt = base_fmt;
    if (v && (v->setmask & 4) && !(aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) {
        VkFormat vf = fmt_of(v->format).vf;
        if (vk_format(t->format) == base_fmt) fmt = vf;  // (fallback images keep their own format)
#ifdef __ANDROID__
        else if (bc_vf && is_bc(vf)) {
            bool img_astc = bc_astc_mode != VK_BC_ASTC_NONE;
            bool img_eac = is_eac(base_fmt);
            uint32_t bpp;
            uint8_t vm = VK_BC_ASTC_NONE;
            VkFormat cand = bc_target_ex(vf, img_astc, img_eac, &bpp, &vm);
            if (img_eac) {
                if (is_eac(cand) && bc_out_block(vf) == bc_out_block(bc_vf)) fmt = cand;
            } else if (!img_astc || vm == bc_astc_mode) {
                fmt = cand;
            }
        }  // (decoded BC: its sRGB / UNORM view)
#else
        (void)bc_astc_mode;
#endif
        if (fixed_fmt && fmt != base_fmt && fmt != view_alt) {  // (not in its format list: create_image)
            if (warn) {
                static int nlog;
                if (nlog++ < 8) LOG("[vk] a view of render target %ux%u (nvn %#x) as nvn %#x: in its own format\n", t->width, t->height,
                                    t->format, v->format);
            }
            fmt = base_fmt;
        }
    }
    return fmt;
}

VkFormat vk_sampled_format(NvnTexture *t, const NvnTextureView *v, bool has_view) {
    if (!t) return VK_FORMAT_UNDEFINED;
    if (t->backend) {
        const TexBackend *b = (const TexBackend *)t->backend;
#ifdef __ANDROID__
        VkFormat bc_vf = b->bc_vf;
        uint8_t bc_am = b->bc_astc_mode;
#else
        VkFormat bc_vf = VK_FORMAT_UNDEFINED;
        uint8_t bc_am = 0;
#endif
        return view_format(b->format, bc_vf, bc_am, b->aspect, b->fixed_fmt, b->view_alt, t, v, has_view, false);
    }
    VkFormat bc_vf = VK_FORMAT_UNDEFINED;
    uint8_t bc_am = 0;
    VkFormat vf = resolve_tex_format(t, &bc_vf, &bc_am, NULL, true);
    VkImageAspectFlags asp = renderer_format_is_depth(t->format) ? aspect_of(t->format) : VK_IMAGE_ASPECT_COLOR_BIT;
    return view_format(vf, bc_vf, bc_am, asp, false, VK_FORMAT_UNDEFINED, t, v, has_view, false);
}

VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype) {
    TexBackend *b = vk_tex(t, render);
    if (!has_view) v = NULL;
#ifdef __ANDROID__
    VkFormat bc_vf = b->bc_vf;
    uint8_t bc_am = b->bc_astc_mode;
#else
    VkFormat bc_vf = VK_FORMAT_UNDEFINED;
    uint8_t bc_am = 0;
#endif
    VkFormat fmt = view_format(b->format, bc_vf, bc_am, b->aspect, b->fixed_fmt, b->view_alt, t, v, has_view, true);
    uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0;
    uint32_t nlv = v && (v->setmask & 1) && v->num_levels ? v->num_levels : b->levels + b->skip - lv0;
    if (b->skip) {  // (the guest's levels, the image's from b->skip on: create_image)
        uint32_t cut = lv0 < b->skip ? b->skip - lv0 : 0;
        lv0 = lv0 > b->skip ? lv0 - b->skip : 0;
        nlv = nlv > cut ? nlv - cut : 1;
    }
    if (!b->skip && !(v && (v->setmask & 1) && v->num_levels)) nlv = b->levels - (lv0 < b->levels ? lv0 : 0);
    uint32_t ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
    uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : b->layers - (ly0 < b->layers ? ly0 : 0);
    if (lv0 >= b->levels) lv0 = b->levels - 1;
    if (lv0 + nlv > b->levels) nlv = b->levels - lv0;
    if (ly0 >= b->layers) ly0 = b->layers - 1;
    if (ly0 + nly > b->layers) nly = b->layers - ly0;
    if (render) {
        if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) {
            // A 3D target: one slice (the view's layer is its depth index at that level) as a 2D view - the image is
            // made 2D_ARRAY_COMPATIBLE. BOTW draws its colour LUT so (8x8x8, the 8 slices as the 8 targets of one draw:
            // the pause menu's background and its panels go through it - empty, they were black) and the mips of a
            // 32x32x32 volume, slice by slice.
            // Qualcomm's own driver lost the device on these draws (at the title screen, 2026-10-25: bisected to
            // bde9d0e): there, as before it, no view - those draws are skipped and the menu's background stays black.
            int rt3d = rt3d_mode();
            static int n3d;  // (which games draw so: TOTK's first frames on Qualcomm's driver lost the device too)
            if (n3d++ < 4) LOG("[vk] 3D target %ux%ux%u level %u: %s\n", t->width, t->height, b->depth, lv0,
                               rt3d == 0 || (rt3d == 1 && lv0 > 0) ? "skipped (LARECOMP_3D_RT)" : "a slice as 2D");
            if (rt3d == 0 || (rt3d == 1 && lv0 > 0)) return VK_NULL_HANDLE;
            uint32_t d = b->depth >> lv0, z = v && (v->setmask & 2) ? v->min_layer : 0;
            if (!d) d = 1;
            if (z >= d) z = d - 1;
            return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, z, 1, IDENTITY, b->aspect);
        }
        return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, ly0, 1, IDENTITY, b->aspect);
    }
    VkImageAspectFlags aspect = b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect;
    {   // sampled formats the GPU can't filter (Maxwell filters them all): a linear sampler on them is undefined in Vulkan
        static uint8_t told[256];
        VkFormatProperties fp;
        if (fmt < 256 && !told[fmt]) {
            vkGetPhysicalDeviceFormatProperties(g_vk.phys, fmt, &fp);
            told[fmt] = 1;
            if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
                LOG("[vk] sampled format %d (nvn %#x, %ux%u) has no linear filtering here\n", fmt, t->format, t->width, t->height);
        }
    }
    VkComponentMapping sw = IDENTITY;
    if (!(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && b->samples == 1) {
        const uint8_t *s = v && (v->setmask & 8) ? v->swizzle : t->swizzle;
        uint8_t c[4];
        for (int i = 0; i < 4; i++) c[i] = s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
        if (c[0] || c[1] || c[2] || c[3]) {  // never set: identity
            if (fmt_of(t->format).alpha_one)
                for (int i = 0; i < 4; i++) if (c[i] == 5) c[i] = 1;
            // NVN swizzle 0 zero, 1 one, 2..5 r,g,b,a == VkComponentSwizzle - 1
            sw = (VkComponentMapping){(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1), (VkComponentSwizzle)(c[2] + 1),
                                      (VkComponentSwizzle)(c[3] + 1)};
        } else if (fmt_of(t->format).alpha_one) {
            sw.a = VK_COMPONENT_SWIZZLE_ONE;
        }
#ifdef __ANDROID__
        if (b->bc_astc_mode == VK_BC_ASTC_LA) sw = vk_bc5_la_remap_swizzle(sw);
#endif
    }
    VkImageViewType want = view_type_for(want_textype);
    VkImageViewType have = b->base_type;
    if (b->samples > 1) return vk_dummy_view(want_textype);  // multisampled images can't be sampled as 2D
    if (want == have) {
        if (have == VK_IMAGE_VIEW_TYPE_CUBE) nly = 6;
        else if (have == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) nly = nly >= 6 ? nly - (nly % 6) : 6;
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, nly, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_2D &&
        (have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE || have == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_2D_ARRAY &&
        (have == VK_IMAGE_VIEW_TYPE_2D || have == VK_IMAGE_VIEW_TYPE_CUBE || have == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, have == VK_IMAGE_VIEW_TYPE_2D ? 1 : nly, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_CUBE && (have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
        b->layers >= 6 && b->width == b->height)
        return vk_image_view(b, want, fmt, lv0, nlv, ly0 + 6 <= b->layers ? ly0 : 0, 6, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && (have == VK_IMAGE_VIEW_TYPE_CUBE || have == VK_IMAGE_VIEW_TYPE_2D_ARRAY) &&
        b->layers >= 6 && b->width == b->height) {
        uint32_t cly = nly >= 6 ? nly - (nly % 6) : 6;
        return vk_image_view(b, want, fmt, lv0, nlv, ly0 + cly <= b->layers ? ly0 : 0, cly, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_1D_ARRAY && have == VK_IMAGE_VIEW_TYPE_1D)
        return vk_image_view(b, want, fmt, lv0, nlv, 0, 1, sw, aspect);
    static int nlog;
    if (nlog++ < 30) LOG("[tex] type mismatch: want %d have %d (%ux%ux%u target %u fmt %#x layers %u)\n", want, have, t->width,
                         t->height, t->depth, t->target, t->format, b->layers);
    return vk_dummy_view(want_textype);
}

#ifdef __ANDROID__
// ---- BC textures the GPU compresses into, on a GPU without BC. BOTW makes its 32x32x32 BC4 noise volume so, once
// after loading: each slice and mip drawn through a view in a format of the block's size (8 bytes: a texel a block).
// Its image here holds the decoded texels (R8), and those block texels went into it as colours - the volume read
// zero, and the fast-travel dissolve lost its noise: a flat dark-blue Link that vanished all at once, never breaking
// up (Mali-G925, 2026-11-03). Such draws go to a shadow image in the view's format at the block grid instead; before
// the texture is next read (a pass that doesn't draw into it, a dispatch, a copy, the present) the blocks drawn come
// back to the CPU (one wait on the GPU each time) and are decoded into the image.
typedef struct BcShadow {
    TexBackend img;      // level lv holds bc_blocks() of the texture's level lv (wider when that isn't a power of two)
    uint32_t bsize;      // bytes a block
    uint32_t first[16];  // level lv's slices (3D) / layers: drawn[first[lv] + z]
    uint8_t *drawn;      // drawn into since the last decode - only those decoded (the rest of the shadow is undefined)
    bool dirty;
} BcShadow;
static TexBackend *bc_dirty[16];  // (the textures with a dirty shadow: a pass's targets at most)
static int nbc_dirty;

static uint32_t bc_blocks(uint32_t v, uint32_t lv) { v >>= lv; return ((v ? v : 1) + 3) / 4; }  // (a level's extent in blocks)
static uint32_t level_slices(const TexBackend *b, uint32_t lv) {
    if (b->base_type != VK_IMAGE_VIEW_TYPE_3D) return b->layers;
    uint32_t v = b->depth >> lv;
    return v ? v : 1;
}

static void bc_shadow_destroy(TexBackend *b) {
    BcShadow *s = b->bc_shadow;
    for (int i = 0; i < nbc_dirty; i++)
        if (bc_dirty[i] == b) bc_dirty[i--] = bc_dirty[--nbc_dirty];
    if (!s) return;
    views_forget(&s->img);
    defer((Dead){.img = s->img.image, .mem = s->img.mem});
    free(s->drawn);
    free(s);
    b->bc_shadow = NULL;
}

// A new shadow holds the texture's blocks before anything is drawn into it: a draw may cover only part of a slice,
// and the whole slice is decoded. From guest memory (the CPU's blocks; tegra layout as upload_texture reads it), or
// from the shadow in another format it replaces (`from`: the blocks drawn since, same size).
static void bc_shadow_fill(NvnTexture *t, TexBackend *b, BcShadow *s, const BcShadow *from) {
    bool is3d = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t nlv = s->img.levels;
    if (from) {
        VkImageCopy c[16];
        for (uint32_t lv = 0; lv < nlv; lv++)
            c[lv] = (VkImageCopy){.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers},
                                  .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers},
                                  .extent = {bc_blocks(b->width, lv), bc_blocks(b->height, lv), is3d ? level_slices(b, lv) : 1}};
        VkCommandBuffer cb = vk_cmd();
        vkCmdCopyImage(cb, from->img.image, VK_IMAGE_LAYOUT_GENERAL, s->img.image, VK_IMAGE_LAYOUT_GENERAL, nlv, c);
        vk_full_barrier(cb);
        return;
    }
    if (!t->addr) return;
    VkCommandBuffer cb = vk_upload_cmd();
    uint32_t layers = t->layout.layers ? t->layout.layers : 1, levels = t->layout.levels < nlv ? t->layout.levels : nlv;
    if (layers > b->layers) layers = b->layers;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    for (uint32_t layer = 0; layer < layers; layer++)
        for (uint32_t lv = 0; lv < levels; lv++) {
            LevelLayout l = tegra_level(&t->layout, lv);
            uint32_t d = is3d ? l.d : 1, row = l.wb * s->bsize;
            VkSpan sp = vk_transient((uint64_t)row * l.hb * d, 16);
            const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
            if (t->flags & 0x50)  // (linear: rows t->stride apart with flag 0x10, packed with 0x40 - upload_texture)
                for (uint32_t y = 0; y < l.hb * d; y++)
                    memcpy((uint8_t *)sp.ptr + (uint64_t)y * row, src + (uint64_t)y * ((t->flags & 0x10) ? t->stride : row), row);
            else tegra_deswizzle(src, sp.ptr, l.wb, l.hb, d, s->bsize, l.block_height_log2, l.block_depth_log2);
            VkBufferImageCopy r = {.bufferOffset = sp.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, layer, 1},
                                   .imageExtent = {l.wb, l.hb, d}};
            vkCmdCopyBufferToImage(cb, sp.buf, s->img.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        }
}

static BcShadow *bc_shadow_create(NvnTexture *t, TexBackend *b, VkFormat vf, uint32_t bsize, BcShadow *from) {
    bool is3d = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t nlv = b->levels < 16 ? b->levels : 16, w = 1, h = 1, nslices = 0;
    BcShadow *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    for (uint32_t lv = 0; lv < nlv; lv++) {  // (level 0 wide enough that each level's blocks fit: 20 texels - 5, 3, 2, 1, 1;
        uint32_t bw = bc_blocks(b->width, lv), bh = bc_blocks(b->height, lv);  // a level of one block fits any: its extent is
        if (bw > 1 && bw << lv > w) w = bw << lv;                               // at least 1)
        if (bh > 1 && bh << lv > h) h = bh << lv;
        s->first[lv] = nslices;
        nslices += level_slices(b, lv);
    }
    {   // (as many levels as the image's largest side allows: that side at least 2^(levels - 1))
        uint32_t big = w > h ? w : h;
        if (is3d && b->depth > big) big = b->depth;
        if (big < 1u << (nlv - 1)) *(w >= h ? &w : &h) = 1u << (nlv - 1);
    }
    TexBackend *i = &s->img;
    i->width = w, i->height = h, i->depth = b->depth, i->layers = b->layers, i->levels = nlv, i->samples = 1;
    i->format = vf, i->aspect = VK_IMAGE_ASPECT_COLOR_BIT, i->base_type = b->base_type;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .flags = is3d ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0,  // (slices drawn through 2D views)
                            .imageType = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = vf,
                            .extent = {w, h, b->depth}, .mipLevels = nlv, .arrayLayers = b->layers,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                     (format_supports(vf, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ? VK_IMAGE_USAGE_SAMPLED_BIT : 0)};  // (bc_shadow_fill + bc4 compute)
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!(s->drawn = calloc(nslices, 1)) || vmaCreateImage(g_vk.vma, &ci, &ai, &i->image, &i->mem, NULL) != VK_SUCCESS) {
        static int nfail;
        if (nfail++ < 4) LOG("[vk] BC %ux%ux%u drawn into as %d: no shadow image\n", t->width, t->height, t->depth, vf);
        free(s->drawn);
        free(s);
        return NULL;
    }
    vk_image_init_layout(vk_upload_cmd(), i->image, VK_IMAGE_ASPECT_COLOR_BIT);
    s->bsize = bsize;
    bc_shadow_fill(t, b, s, from);
    if (from) {  // (replaced: not dirty - vk_bc_shadows_resolve decoded it)
        views_forget(&from->img);
        defer((Dead){.img = from->img.image, .mem = from->img.mem});
        free(from->drawn);
        free(from);
    }
    b->bc_shadow = s;
    static int nlog;
    if (nlog++ < 8) LOG("[vk] BC texture %ux%ux%u (nvn %#x) drawn into as %d: blocks decoded after the draws\n",
                        t->width, t->height, t->depth, t->format, vf);
    return s;
}

// The format of the shadow a render target view of t draws into, VK_FORMAT_UNDEFINED when it draws without one
static VkFormat bc_shadow_format(const NvnTexture *t, const NvnTextureView *v) {
    const TexBackend *b = t->backend;
    if (!b || !b->bc_vf || !v || !(v->setmask & 4) || b->samples > 1) return VK_FORMAT_UNDEFINED;
    const FormatInfo *bf = t->layout.fmt, *vfi = nvn_format_info(v->format);
    if (!bf || !vfi || bf->bw != 4 || bf->bh != 4 || vfi->bw != 1 || vfi->bh != 1 || vfi->bpb != bf->bpb) return VK_FORMAT_UNDEFINED;
    uint32_t lv = v->setmask & 1 ? v->base_level : 0;
    int rt3d = rt3d_mode();
    if (lv >= b->levels || lv >= 16 || (b->base_type == VK_IMAGE_VIEW_TYPE_3D && (rt3d == 0 || (rt3d == 1 && lv > 0))))
        return VK_FORMAT_UNDEFINED;  // (LARECOMP_3D_RT: as vk_view)
    return vk_format(v->format);
}

VkImageView vk_bc_shadow_view(NvnTexture *t, const NvnTextureView *v, VkFormat *fmt, uint32_t *w, uint32_t *h) {
    TexBackend *b = t->backend;
    VkFormat vf = bc_shadow_format(t, v);
    if (!vf) return VK_NULL_HANDLE;
    const FormatInfo *bf = t->layout.fmt;
    uint32_t lv = v->setmask & 1 ? v->base_level : 0, z = v->setmask & 2 ? v->min_layer : 0;
    BcShadow *s = b->bc_shadow, *from = NULL;
    if (s && s->img.format != vf) {  // (one drawn into in another format: vk_bc_shadows_resolve decoded it, unless it is
        if (s->dirty) return VK_NULL_HANDLE;  // a target of this pass too; a new one takes its blocks)
        from = s, s = NULL;
    }
    if (!s && nbc_dirty < (int)(sizeof bc_dirty / sizeof *bc_dirty)) s = bc_shadow_create(t, b, vf, bf->bpb, from);
    if (!s || (!s->dirty && nbc_dirty == (int)(sizeof bc_dirty / sizeof *bc_dirty))) return VK_NULL_HANDLE;
    uint32_t n = level_slices(b, lv);
    if (z >= n) z = n - 1;
    VkImageView view = vk_image_view(&s->img, VK_IMAGE_VIEW_TYPE_2D, vf, lv, 1, z, 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!view) return VK_NULL_HANDLE;
    *fmt = vf;
    *w = bc_blocks(b->width, lv), *h = bc_blocks(b->height, lv);
    s->drawn[s->first[lv] + z] = 1;
    if (!s->dirty) s->dirty = true, bc_dirty[nbc_dirty++] = b;
    return view;
}

// The blocks drawn into b's shadow, back on the CPU and decoded into its image
static void bc_shadow_resolve(TexBackend *b) {
    BcShadow *s = b->bc_shadow;
    bool is3d = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t nlv = s->img.levels, nslices = s->first[nlv - 1] + level_slices(b, nlv - 1), n = 0;
    VkBufferImageCopy *rg = malloc(nslices * sizeof *rg);
    if (!rg) {
        LOG("[vk] BC %ux%ux%u: no memory to decode its shadow\n", b->width, b->height, b->depth);
        memset(s->drawn, 0, nslices);  // (what was drawn is lost; the shadow stays usable)
        s->dirty = false;
        return;
    }
    uint64_t total = 0;
    for (uint32_t lv = 0; lv < nlv; lv++)
        for (uint32_t z = 0; z < level_slices(b, lv); z++) {
            if (!s->drawn[s->first[lv] + z]) continue;
            uint32_t wb = bc_blocks(b->width, lv), hb = bc_blocks(b->height, lv);
            rg[n++] = (VkBufferImageCopy){.bufferOffset = total, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : z, 1},
                                          .imageOffset = {0, 0, is3d ? (int32_t)z : 0}, .imageExtent = {wb, hb, 1}};
            total += (uint64_t)wb * hb * s->bsize;
        }
    if (n) {
        VkSpan rb = vk_readback(total);
        for (uint32_t i = 0; i < n; i++) rg[i].bufferOffset += rb.off;
        VkCommandBuffer cb = vk_cmd();
        vk_full_barrier(cb);
        vkCmdCopyImageToBuffer(cb, s->img.image, VK_IMAGE_LAYOUT_GENERAL, rb.buf, n, rg);
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                               .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
        uint64_t t0 = SDL_GetTicksNS();
        renderer_flush();  // (the blocks on the CPU right after)
        vk_readback_ready(total);
        uint64_t t1 = SDL_GetTicksNS();
        cb = vk_cmd();
        uint64_t bench_up_t = bench_clock();
        for (uint32_t i = 0; i < n; i++) {
            const VkBufferImageCopy *r = &rg[i];
            bc_upload_blocks(cb, b, (const uint8_t *)rb.ptr + (r->bufferOffset - rb.off), r->imageExtent.width,
                             r->imageExtent.height, s->bsize, r->imageSubresource.mipLevel,
                             r->imageSubresource.baseArrayLayer, (uint32_t)r->imageOffset.z, NULL);
        }
        bench_io_done(BP_TEX_NS, BP_TEX_BYTES, bench_up_t, total);
        vk_full_barrier(cb);
        // (each decode: the GPU waited for - the render thread blocked - and the CPU's decode; the first 8, then every 64th)
        static uint64_t nres;
        if (nres++ < 8 || nres % 64 == 0) {
            uint64_t nonzero = 0, t2 = SDL_GetTicksNS();
            for (uint64_t i = 0; i < total; i++) nonzero += ((const uint8_t *)rb.ptr)[i] != 0;
            LOG("[vk] BC %ux%ux%u: decode %llu at frame %llu: %u slices (%llu of %llu bytes nonzero), GPU wait %.2f ms, decode %.2f ms\n",
                b->width, b->height, b->depth, (unsigned long long)nres, (unsigned long long)vk_frame_counter(), n,
                (unsigned long long)nonzero, (unsigned long long)total, (t1 - t0) / 1e6, (t2 - t1) / 1e6);
        }
    }
    free(rg);
    memset(s->drawn, 0, nslices);
    s->dirty = false;
}

typedef struct {
    VkBufferImageCopy rg;
    VkImageView sv;
    uint32_t wb, hb, out_u32;
} Bc4GpuSlice;

static _Atomic int g_bc4_gpu_decode_env = -1;

static bool bc4_gpu_decode_enabled(void) {
    int v = atomic_load_explicit(&g_bc4_gpu_decode_env, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_VK_BC4_GPU_DECODE");
        v = (!e || atoi(e) != 0) ? 1 : 0;
        atomic_store_explicit(&g_bc4_gpu_decode_env, v, memory_order_relaxed);
    }
    return v != 0;
}

void vk_bc_shadows_destroy(void) {
    atomic_store_explicit(&g_bc4_gpu_decode_env, -1, memory_order_relaxed);
    if (g_vk.bc4_buf && g_vk.vma) vmaDestroyBuffer(g_vk.vma, g_vk.bc4_buf, g_vk.bc4_mem);
    g_vk.bc4_buf = VK_NULL_HANDLE;
    g_vk.bc4_mem = NULL;
    g_vk.bc4_buf_size = 0;
    if (g_vk.dev) {
        if (g_vk.bc4_pipe && vkDestroyPipeline) vkDestroyPipeline(g_vk.dev, g_vk.bc4_pipe, NULL);
        if (g_vk.bc4_layout && vkDestroyPipelineLayout) vkDestroyPipelineLayout(g_vk.dev, g_vk.bc4_layout, NULL);
        if (g_vk.bc4_dsl && vkDestroyDescriptorSetLayout) vkDestroyDescriptorSetLayout(g_vk.dev, g_vk.bc4_dsl, NULL);
        if (g_vk.bc4_sampler && vkDestroySampler) vkDestroySampler(g_vk.dev, g_vk.bc4_sampler, NULL);
    }
    g_vk.bc4_pipe = VK_NULL_HANDLE;
    g_vk.bc4_layout = VK_NULL_HANDLE;
    g_vk.bc4_dsl = VK_NULL_HANDLE;
    g_vk.bc4_sampler = VK_NULL_HANDLE;
    g_vk.bc4_init_tried = false;
}

static bool bc4_gpu_init(void) {
    if (g_vk.bc4_pipe) return true;
    if (g_vk.bc4_init_tried) return false;
    g_vk.bc4_init_tried = true;
    if (!g_vk.dev || !vkCreateDescriptorSetLayout || !vkCreatePipelineLayout || !vkCreateSampler ||
        !vkCreateShaderModule || !vkCreateComputePipelines || !vkUpdateDescriptorSets ||
        !vkCmdBindPipeline || !vkCmdBindDescriptorSets || !vkCmdPushConstants || !vkCmdDispatch)
        return false;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 2, .pBindings = bindings};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_vk.bc4_dsl) != VK_SUCCESS) goto fail;
    VkPushConstantRange pcr = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = 16};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1, .pSetLayouts = &g_vk.bc4_dsl,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
    if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_vk.bc4_layout) != VK_SUCCESS) goto fail;
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .maxLod = 0.0f};
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &g_vk.bc4_sampler) != VK_SUCCESS) goto fail;
    VkShaderModule sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo smci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof vk_bc4_decode_spv, .pCode = vk_bc4_decode_spv};
    if (vkCreateShaderModule(g_vk.dev, &smci, NULL, &sm) != VK_SUCCESS || !sm) goto fail;
    VkComputePipelineCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"},
                                       .layout = g_vk.bc4_layout};
    VkResult pr = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &cpi, NULL, &g_vk.bc4_pipe);
    if (vkDestroyShaderModule) vkDestroyShaderModule(g_vk.dev, sm, NULL);
    if (pr != VK_SUCCESS || !g_vk.bc4_pipe) goto fail;
    LOG("[vk] BC4 GPU compute shadow decoder initialized\n");
    return true;
fail:
    vk_bc_shadows_destroy();
    g_vk.bc4_init_tried = true;
    return false;
}

static bool bc4_ensure_buf(uint64_t need) {
    uint64_t alloc = (need + 65535ull) & ~65535ull;
    if (!alloc) alloc = 65536ull;
    if (g_vk.bc4_buf && g_vk.bc4_buf_size >= alloc) return true;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = alloc,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkBuffer nb = VK_NULL_HANDLE;
    VmaAllocation nm = NULL;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &nb, &nm, NULL) != VK_SUCCESS) return false;
    if (g_vk.bc4_buf) defer((Dead){.buf = g_vk.bc4_buf, .mem = g_vk.bc4_mem});
    g_vk.bc4_buf = nb;
    g_vk.bc4_mem = nm;
    g_vk.bc4_buf_size = alloc;
    return true;
}

static bool bc4_gpu_eligible(const TexBackend *b, const BcShadow *s) {
    if (!b || !s || !b->image || !s->img.image) return false;
    if (!bc4_gpu_decode_enabled()) return false;
    if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) return false;  // 2D-view-of-3D sampling requires VK_EXT_image_2d_view_of_3d
    if (b->bc_vf != VK_FORMAT_BC4_UNORM_BLOCK || b->format != VK_FORMAT_R8_UNORM || b->scalable || b->samples != 1)
        return false;
    if (s->img.format != VK_FORMAT_R16G16B16A16_UINT && s->img.format != VK_FORMAT_R32G32_UINT)
        return false;
    if (!format_supports(s->img.format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        return false;
    return bc4_gpu_init();
}

static bool bc4_gpu_resolve(TexBackend *b) {
    BcShadow *s = b->bc_shadow;
    bool is3d = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t nlv = s->img.levels, nslices = s->first[nlv - 1] + level_slices(b, nlv - 1), n = 0;
    Bc4GpuSlice *sl = malloc(nslices * sizeof *sl);
    VkBufferImageCopy *copies = malloc(nslices * sizeof *copies);
    if (!sl || !copies) { free(sl); free(copies); return false; }

    uint64_t total_out = 0;
    for (uint32_t lv = 0; lv < nlv; lv++) {
        uint32_t wb = bc_blocks(b->width, lv), hb = bc_blocks(b->height, lv);
        uint32_t iw = level_w(b, lv), ih = level_h(b, lv);
        uint64_t slice_bytes = (uint64_t)wb * 4u * hb * 4u;
        for (uint32_t z = 0; z < level_slices(b, lv); z++) {
            if (!s->drawn[s->first[lv] + z]) continue;
            VkImageView sv = vk_image_view(&s->img, VK_IMAGE_VIEW_TYPE_2D, s->img.format, lv, 1, z, 1, IDENTITY,
                                           VK_IMAGE_ASPECT_COLOR_BIT);
            if (!sv) { free(sl); free(copies); return false; }
            sl[n] = (Bc4GpuSlice){
                .rg = {.bufferOffset = total_out, .bufferRowLength = wb * 4u, .bufferImageHeight = hb * 4u,
                       .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : z, 1},
                       .imageOffset = {0, 0, is3d ? (int32_t)z : 0},
                       .imageExtent = {iw < wb * 4u ? iw : wb * 4u, ih < hb * 4u ? ih : hb * 4u, 1}},
                .sv = sv, .wb = wb, .hb = hb, .out_u32 = (uint32_t)(total_out >> 2)};
            copies[n] = sl[n].rg;
            n++;
            total_out += slice_bytes;
        }
    }
    if (!n) {
        free(sl); free(copies);
        memset(s->drawn, 0, nslices);
        s->dirty = false;
        return true;
    }
    if ((total_out >> 2) > UINT32_MAX || !bc4_ensure_buf(total_out)) {
        free(sl); free(copies);
        return false;
    }

    VkCommandBuffer cb = vk_cmd();
    VkMemoryBarrier2 pre = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                            .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                            VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                             VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
                            .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo pre_di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &pre};
    vkCmdPipelineBarrier2(cb, &pre_di);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.bc4_pipe);
    uint32_t fmt_mode = s->img.format == VK_FORMAT_R32G32_UINT ? 1u : 0u;
    for (uint32_t i = 0; i < n; i++) {
        VkDescriptorSet ds = vk_alloc_set(g_vk.bc4_dsl);
        VkDescriptorImageInfo dii = {.sampler = g_vk.bc4_sampler, .imageView = sl[i].sv,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo dbi = {.buffer = g_vk.bc4_buf, .offset = 0, .range = total_out};
        VkWriteDescriptorSet writes[2] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi},
        };
        vkUpdateDescriptorSets(g_vk.dev, 2, writes, 0, NULL);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.bc4_layout, 0, 1, &ds, 0, NULL);
        uint32_t push[4] = {sl[i].wb, sl[i].hb, sl[i].out_u32, fmt_mode};
        vkCmdPushConstants(cb, g_vk.bc4_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
        vkCmdDispatch(cb, (sl[i].wb + 7u) / 8u, (sl[i].hb + 7u) / 8u, 1u);
    }

    VkMemoryBarrier2 c2t = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                            .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                            .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                            .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT};
    VkDependencyInfo c2t_di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &c2t};
    vkCmdPipelineBarrier2(cb, &c2t_di);

    for (uint32_t i = 0; i < n; i++)
        vk_dl_note_upload((void *)b->image, copies[i].imageExtent.width, copies[i].imageExtent.height,
                          copies[i].imageSubresource.mipLevel);
    vkCmdCopyBufferToImage(cb, g_vk.bc4_buf, b->image, VK_IMAGE_LAYOUT_GENERAL, n, copies);

    VkMemoryBarrier2 post = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                             .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                             .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                             .dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
                                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT |
                                              VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                                              VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    VkDependencyInfo post_di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &post};
    vkCmdPipelineBarrier2(cb, &post_di);

    static uint64_t nres_gpu;
    if (nres_gpu++ < 8 || nres_gpu % 64 == 0)
        LOG("[vk] BC %ux%ux%u: GPU compute decode %llu at frame %llu: %u slices (%llu bytes), 0.00 ms CPU wait\n",
            b->width, b->height, b->depth, (unsigned long long)nres_gpu, (unsigned long long)vk_frame_counter(), n,
            (unsigned long long)total_out);

    free(sl);
    free(copies);
    memset(s->drawn, 0, nslices);
    s->dirty = false;
    return true;
}

typedef struct {
    TexBackend *b;
    uint32_t start, n, nslices;
    uint64_t off, bytes;
} BcCpuJob;

static void bc_shadows_resolve_cpu_batch(TexBackend **targets, int count) {
    BcCpuJob jobs[16];
    uint32_t total_regions = 0;
    uint64_t grand_total = 0;
    for (int t = 0; t < count; t++) {
        TexBackend *b = targets[t];
        BcShadow *s = b->bc_shadow;
        uint32_t nlv = s->img.levels, nslices = s->first[nlv - 1] + level_slices(b, nlv - 1);
        uint32_t cnt = 0;
        uint64_t tbytes = 0;
        for (uint32_t lv = 0; lv < nlv; lv++) {
            uint32_t wb = bc_blocks(b->width, lv), hb = bc_blocks(b->height, lv);
            for (uint32_t z = 0; z < level_slices(b, lv); z++) {
                if (!s->drawn[s->first[lv] + z]) continue;
                cnt++;
                tbytes += (uint64_t)wb * hb * s->bsize;
            }
        }
        jobs[t] = (BcCpuJob){b, total_regions, cnt, nslices, grand_total, tbytes};
        total_regions += cnt;
        grand_total += tbytes;
    }
    VkBufferImageCopy *rg = total_regions ? malloc(total_regions * sizeof *rg) : NULL;
    if (total_regions && !rg) {
        for (int t = 0; t < count; t++) {
            BcShadow *s = targets[t]->bc_shadow;
            LOG("[vk] BC %ux%ux%u: no memory to decode its shadow\n", targets[t]->width, targets[t]->height, targets[t]->depth);
            memset(s->drawn, 0, jobs[t].nslices);
            s->dirty = false;
        }
        return;
    }
    if (total_regions) {
        for (int t = 0; t < count; t++) {
            TexBackend *b = targets[t];
            BcShadow *s = b->bc_shadow;
            bool is3d = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
            uint32_t nlv = s->img.levels, idx = jobs[t].start;
            uint64_t off = jobs[t].off;
            for (uint32_t lv = 0; lv < nlv; lv++) {
                uint32_t wb = bc_blocks(b->width, lv), hb = bc_blocks(b->height, lv);
                for (uint32_t z = 0; z < level_slices(b, lv); z++) {
                    if (!s->drawn[s->first[lv] + z]) continue;
                    rg[idx++] = (VkBufferImageCopy){.bufferOffset = off,
                                                    .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : z, 1},
                                                    .imageOffset = {0, 0, is3d ? (int32_t)z : 0},
                                                    .imageExtent = {wb, hb, 1}};
                    off += (uint64_t)wb * hb * s->bsize;
                }
            }
        }
        VkSpan rb = vk_readback(grand_total);
        for (uint32_t i = 0; i < total_regions; i++) rg[i].bufferOffset += rb.off;
        VkCommandBuffer cb = vk_cmd();
        vk_full_barrier(cb);
        for (int t = 0; t < count; t++) {
            if (!jobs[t].n) continue;
            vkCmdCopyImageToBuffer(cb, targets[t]->bc_shadow->img.image, VK_IMAGE_LAYOUT_GENERAL, rb.buf,
                                   jobs[t].n, &rg[jobs[t].start]);
        }
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                               .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
        uint64_t t0 = SDL_GetTicksNS();
        renderer_flush();
        vk_readback_ready(grand_total);
        uint64_t t1 = SDL_GetTicksNS();
        cb = vk_cmd();
        for (int t = 0; t < count; t++) {
            if (!jobs[t].n) continue;
            TexBackend *b = targets[t];
            BcShadow *s = b->bc_shadow;
            uint64_t bench_up_t = bench_clock();
            for (uint32_t i = 0; i < jobs[t].n; i++) {
                const VkBufferImageCopy *r = &rg[jobs[t].start + i];
                bc_upload_blocks(cb, b, (const uint8_t *)rb.ptr + (r->bufferOffset - rb.off), r->imageExtent.width,
                                 r->imageExtent.height, s->bsize, r->imageSubresource.mipLevel,
                                 r->imageSubresource.baseArrayLayer, (uint32_t)r->imageOffset.z, NULL);
            }
            bench_io_done(BP_TEX_NS, BP_TEX_BYTES, bench_up_t, jobs[t].bytes);
        }
        vk_full_barrier(cb);
        static uint64_t nres;
        if (nres++ < 8 || nres % 64 == 0) {
            uint64_t nonzero = 0, t2 = SDL_GetTicksNS();
            for (uint64_t i = 0; i < grand_total; i++) nonzero += ((const uint8_t *)rb.ptr)[i] != 0;
            TexBackend *b0 = targets[0];
            LOG("[vk] BC %ux%ux%u: decode %llu (%d target(s)) at frame %llu: %u slices (%llu of %llu bytes nonzero), "
                "GPU wait %.2f ms, decode %.2f ms\n",
                b0->width, b0->height, b0->depth, (unsigned long long)nres, count, (unsigned long long)vk_frame_counter(),
                total_regions, (unsigned long long)nonzero, (unsigned long long)grand_total,
                (t1 - t0) / 1e6, (t2 - t1) / 1e6);
        }
    }
    free(rg);
    for (int t = 0; t < count; t++) {
        BcShadow *s = targets[t]->bc_shadow;
        memset(s->drawn, 0, jobs[t].nslices);
        s->dirty = false;
    }
}

void vk_bc_shadows_resolve(NvnTexture *const *targets, const NvnTextureView *views, const uint8_t *has_view, int ntargets) {
    TexBackend *cpu_batch[16];
    int ncpu = 0;
    for (int k = 0; k < nbc_dirty; k++) {
        TexBackend *b = bc_dirty[k];
        bool drawn = false;  // (still being drawn into: the next pass's target, through a view in the shadow's format -
                             // another one replaces the shadow, vk_bc_shadow_view)
        for (int i = 0; i < ntargets; i++)
            drawn |= targets[i] && targets[i]->backend == b && has_view[i] &&
                     bc_shadow_format(targets[i], &views[i]) == b->bc_shadow->img.format;
        if (drawn) continue;
        if (bc4_gpu_eligible(b, b->bc_shadow) && bc4_gpu_resolve(b)) {
            bc_dirty[k--] = bc_dirty[--nbc_dirty];
            continue;
        }
        cpu_batch[ncpu++] = b;
        bc_dirty[k--] = bc_dirty[--nbc_dirty];
    }
    if (ncpu) bc_shadows_resolve_cpu_batch(cpu_batch, ncpu);
}
#endif

// A texture first drawn into at a level past 0, its mips made from the level the CPU filled: that level uploaded
// before the texture becomes the GPU's. BOTW fills its 32x32x32 noise volume on the CPU and draws the mips from it (then
// compresses it to BC4); never uploaded, it stayed zero - the fast-travel dissolve without its noise.
void vk_tex_upload_for_mips(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (b && (b->gpu_owned || b->uploaded)) return;
    static int nlog;
    if (nlog++ < 8) LOG("[vk] %ux%ux%u (nvn %#x) first drawn into at a level past 0: its CPU contents uploaded first\n",
                        t->width, t->height, t->depth, t->format);
    vk_tex(t, false);
}

// A write-back target drawn into at level 0 without a whole-target clear (LOAD_OP_LOAD): the pass keeps its
// untouched texels and writes the whole image back to guest memory at the end (#296: an evicted 64x64 water height
// clipmap tile drawn into along a 3-texel border wrote zeros back over the rest, dropping Link onto the riverbed).
// Called once b->gpu_owned is set so tex_discard leaves guest pages alone; if never uploaded, uses s->upload, and if
// already sampled (`b->uploaded`) with a subsequent CPU write before becoming gpu_owned, re-uploads in order on s->main.
bool vk_tex_upload_for_load(NvnTexture *t) {
    TexBackend *b = tex_backend(t);
    extern uint64_t prof_up_ns;
    uint64_t t0 = prof_up_ns != ~0ull ? SDL_GetTicksNS() : 0;
    bool did = upload_texture_impl(t, b, true);
    if (prof_up_ns != ~0ull) {
        extern uint64_t prof_up_cum;
        uint64_t d = SDL_GetTicksNS() - t0;
        prof_up_ns += d, prof_up_cum += d;
    }
    return did;
}

// 1x1 black textures for unbound slots, per type
VkImageView vk_dummy_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype < 0 || textype >= 10) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    TexBackend *b = &dummies[textype];
    VkImageViewType vt = view_type_for(textype);
    bool cube = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                                       : vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = cube ? 6 : 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6 : 1};
    vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->levels = 1;
    b->layers = cube ? 6 : 1;
    views[textype] = vk_image_view(b, vt, b->format, 0, 1, 0, cube ? 6 : 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    return views[textype];
}


// ================================================================== samplers
static VkCompareOp compare_op(uint32_t f) {
    switch (f) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

static VkSampler make_sampler(const NvnSamplerDesc *d, bool compare);

VkSampler vk_sampler(NvnSamplerDesc *d) {
    if (!d->backend) d->backend = (void *)make_sampler(d, true);
    return (VkSampler)d->backend;
}

// The sampler for a lookup without depth comparison (a plain texture() in the shader): a comparison sampler there is
// undefined in Vulkan. Turnip ignores the comparison; Qualcomm's driver applies it - BOTW's linear-depth pass samples
// its depth buffer through a comparison sampler and got 0 everywhere: no lighting, Link a black silhouette. Kept per
// comparison sampler (the slot's VkSampler), so the descriptor struct the game sees stays as it is.
VkSampler vk_sampler_plain(NvnSamplerDesc *d) {
    VkSampler s = vk_sampler(d);
    if (!d->compare_mode) return s;
    static struct { VkSampler cmp, plain; } tab[256];
    static int n, next;
    for (int i = 0; i < n; i++) if (tab[i].cmp == s) return tab[i].plain;
    VkSampler p = make_sampler(d, false);
    int i = n < 256 ? n++ : next++ % 256;  // (full: the oldest pair goes; its sampler stays alive, as the slots' do)
    tab[i].cmp = s; tab[i].plain = p;
    return p;
}

bool vk_format_is_int(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT:
    case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8_SINT:
    case VK_FORMAT_B8G8R8_UINT: case VK_FORMAT_B8G8R8_SINT:
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_B8G8R8A8_UINT: case VK_FORMAT_B8G8R8A8_SINT:
    case VK_FORMAT_A8B8G8R8_UINT_PACK32: case VK_FORMAT_A8B8G8R8_SINT_PACK32:
    case VK_FORMAT_A2R10G10B10_UINT_PACK32: case VK_FORMAT_A2R10G10B10_SINT_PACK32:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2B10G10R10_SINT_PACK32:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16_SINT:
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32_SINT:
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT:
    case VK_FORMAT_R64_UINT: case VK_FORMAT_R64_SINT:
    case VK_FORMAT_S8_UINT:
        return true;
    default:
        return false;
    }
}

static _Atomic int g_any_no_linear;

bool vk_any_format_no_linear(void) {
    int v = atomic_load_explicit(&g_any_no_linear, memory_order_relaxed);
    if (v & 1) return (v & 2) != 0;
    int bits = 1;
    if (!getenv("LARECOMP_NO_FILTER_FALLBACK") &&
        !format_supports(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        bits |= 2;
    v = atomic_fetch_or_explicit(&g_any_no_linear, bits, memory_order_relaxed) | bits;
    return (v & 2) != 0;
}

// A format the GPU can't filter linearly (no SAMPLED_IMAGE_FILTER_LINEAR): undefined through a linear sampler. Mali's
// drivers list R16G16B16A16_UNORM so - BOTW's grass reads one in its vertex shader, and an older driver returned
// garbage: the grass stretched and black (#307 Immortalis-G715, #258 G68; #244, Propinbo). Those take the sampler's
// nearest twin instead (exec.c). LARECOMP_NO_FILTER_FALLBACK=1: as before.
bool vk_format_filters_linear(VkFormat f) {
    static _Atomic uint8_t lut[256];
    static _Atomic int no_fb = -1;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { VkFormat f; bool ok; } cache[64];
    static int n;
    if ((uint32_t)f < 256u) {
        uint8_t c = atomic_load_explicit(&lut[(uint32_t)f], memory_order_acquire);
        if (c) return c == 2;
    }
    int nf = atomic_load_explicit(&no_fb, memory_order_relaxed);
    if (nf < 0) {
        nf = getenv("LARECOMP_NO_FILTER_FALLBACK") != NULL ? 1 : 0;
        atomic_store_explicit(&no_fb, nf, memory_order_relaxed);
    }
    pthread_mutex_lock(&mu);
    if ((uint32_t)f < 256u) {
        uint8_t c = atomic_load_explicit(&lut[(uint32_t)f], memory_order_relaxed);
        if (c) {
            pthread_mutex_unlock(&mu);
            return c == 2;
        }
    } else {
        for (int i = 0; i < n; i++) {
            if (cache[i].f == f) {
                bool ok = cache[i].ok;
                pthread_mutex_unlock(&mu);
                return ok;
            }
        }
    }
    bool ok = format_supports(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) || nf;
    if (!ok) {
        if (!vk_format_is_int(f)) atomic_fetch_or_explicit(&g_any_no_linear, 3, memory_order_relaxed);
        LOG("[vk] format %d can't be filtered linearly on this GPU: its textures sampled nearest\n", f);
    }
    if ((uint32_t)f < 256u) atomic_store_explicit(&lut[(uint32_t)f], ok ? 2u : 1u, memory_order_release);
    else if (n < 64) cache[n].f = f, cache[n].ok = ok, n++;
    pthread_mutex_unlock(&mu);
    return ok;
}


static VkSampler make_sampler_nearest(const NvnSamplerDesc *d, bool compare);
VkSampler vk_sampler_nearest(NvnSamplerDesc *d, bool compare) {
    static struct { const NvnSamplerDesc *d; bool compare; VkSampler s; } tab[256];
    static int n, next;
    for (int i = 0; i < n; i++) if (tab[i].d == d && tab[i].compare == compare) return tab[i].s;
    VkSampler s = make_sampler_nearest(d, compare);
    int i = n < 256 ? n++ : next++ % 256;  // (full: the oldest goes; its sampler stays alive)
    tab[i].d = d, tab[i].compare = compare, tab[i].s = s;
    return s;
}

static bool g_force_nearest;  // (make_sampler_nearest)
static VkSampler make_sampler_nearest(const NvnSamplerDesc *d, bool compare) {
    g_force_nearest = true;
    VkSampler s = make_sampler(d, compare);
    g_force_nearest = false;
    return s;
}

static VkSampler make_sampler(const NvnSamplerDesc *d, bool compare) {
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = d->mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    uint32_t mf = d->min_filter;
    si.minFilter = (mf == 1 || mf == 3 || mf == 5) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mf == 4 || mf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (g_force_nearest) si.magFilter = si.minFilter = VK_FILTER_NEAREST, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode modes[3];
    bool border = false;
    for (int i = 0; i < 3; i++) {
        switch (d->wrap[i]) {
        // NVN wrap modes: 0 clamp, 1 repeat, 2 mirror clamp, 3 mirror clamp to edge, 4 mirror clamp to border, 5 clamp to
        // border, 6 mirrored repeat, 7 clamp to edge. BOTW's agl table (main + 0x1c21ccc, agl wrap -> NVN: [1, 6, 7, 5, 3,
        // 0, 3, 4]) is in agl's own order, not GX2's: read as GX2 it swapped 3 and 5, and the sun's shadow map (wrap 5,
        // clamp to border) turned mirror-once - sunlight through the shrine's walls.
        case 0: case 7: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
        case 1: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
        case 2: case 3: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; break;
        case 4: case 5: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; border = true; break;
        case 6: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; break;
        default: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }
    si.addressModeU = modes[0]; si.addressModeV = modes[1]; si.addressModeW = modes[2];
    si.minLod = d->lod_min;
    si.maxLod = d->lod_max > 1000 ? VK_LOD_CLAMP_NONE : d->lod_max;
    if (mf <= 1) si.maxLod = si.minLod + 0.25f;  // not mipmapped: stay on the base level
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    si.mipLodBias = d->lod_bias;
    if (d->max_aniso > 1) { si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = fminf(d->max_aniso, 16); }
    static float lodmin = -1;
    if (lodmin < 0) lodmin = getenv("LARECOMP_LOD_MIN") ? (float)atof(getenv("LARECOMP_LOD_MIN")) : 0;
    if (lodmin > 0 && mf > 1) si.minLod = fmaxf(si.minLod, lodmin);
    static int stest = -1;
    if (stest < 0) stest = getenv("LARECOMP_SAMPLER_TEST") != NULL;
    if (stest && mf > 1) { si.minLod = 0; si.maxLod = VK_LOD_CLAMP_NONE; si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = 16; }
    if (g_force_nearest) { si.anisotropyEnable = VK_FALSE; si.maxAnisotropy = 1.0f; }
    if (d->compare_mode && compare) {
        si.compareEnable = VK_TRUE;
        si.compareOp = getenv("LARECOMP_NO_SHADOW") ? VK_COMPARE_OP_ALWAYS : compare_op(d->compare_func);
    }
    VkSamplerCustomBorderColorCreateInfoEXT cb = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    if (border) {
        const float *c = d->border;
        if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0) si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        else if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if (g_vk.custom_border) {
            memcpy(cb.customBorderColor.float32, c, 16);
            si.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            si.pNext = &cb;
        } else si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    return s;
}

VkSampler vk_default_sampler(bool linear) {
    static VkSampler s[2];
    if (!s[linear]) {
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                  .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s[linear]));
    }
    return s[linear];
}

void vk_texture_views_drop(TexBackend *b) { views_forget(b); }
