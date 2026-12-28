// Host (Clang/GCC) / Android Bionic unit tests for S2.2 classic VkRenderPass ROAA multi-subpass:
//  1) local_read.h classic ROAA gating, subpass helpers, slot lookup & self-write mask
//  2) translate.c static VS/FS analyzer positive & negative controls + subpassInput/subpassLoad codegen & fail-closed checks
//  3) shaders.c vk_reflect() SPIR-V reflection of OpTypeImage(Dim=SubpassData) -> VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT
//  4) render_hotpath.h vk_build_descriptor_plan() placement of VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT
//  5) shader_meta_cache.h v4 screen_uv_mask / local_read_var roundtrip and STAGE_VERTEX key canonicalization
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__ANDROID__) && !defined(VK_NO_PROTOTYPES)
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>
#include <shaderc/shaderc.h>

#include "../runtime/nvn/maxwell/translate.c"
#undef F
#undef R
#include "../runtime/nvn/vulkan/local_read.h"
#if __has_include("../runtime/nvn/vulkan/render_hotpath.h")
#define TEST_HAS_RENDER_HOTPATH 1
#include "../runtime/nvn/vulkan/render_hotpath.h"
#endif
#include "../runtime/nvn/vulkan/shader_meta_cache.h"
#include "../runtime/nvn/vulkan/shaders.c"

// ---- minimal stubs for shaders.c when compiled standalone
VkG g_vk = {.sync2 = true, .dyn_render = false, .classic_roaa = true, .roaa_color = true};
const char smaa_hlsl_src[] = "";
long long vk_mnow(void) { return 0; }
void vk_mgrow_add(int what, long long since) { (void)what; (void)since; }
void rt_fatal_trace(void) { abort(); }
void rt_fatal_message(const char *fmt, ...) { (void)fmt; abort(); }
void vk_device_fault_report(void) {}
#ifdef __ANDROID__
static VKAPI_ATTR VkResult VKAPI_CALL stub_csm(VkDevice d, const VkShaderModuleCreateInfo *c,
                                                const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d; (void)c; (void)a; if (m) *m = VK_NULL_HANDLE; return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL stub_cdsl(VkDevice d, const VkDescriptorSetLayoutCreateInfo *c,
                                                 const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) {
    (void)d; (void)c; (void)a; if (l) *l = VK_NULL_HANDLE; return VK_SUCCESS;
}
PFN_vkCreateShaderModule vkCreateShaderModule = stub_csm;
PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = stub_cdsl;
uint64_t vk_fp_host(const char *where) { (void)where; return 0; }
void vk_fp_put(uint64_t v) { (void)v; }
ShaderPack *vk_shader_pack_global(void) { return NULL; }
bool vk_shader_pack_allow_loose_fallback(void) { return true; }
bool shader_pack_has(ShaderPack *p, uint8_t kind, uint64_t h1, uint64_t h2) { (void)p; (void)kind; (void)h1; (void)h2; return false; }
uint8_t *shader_pack_load(ShaderPack *p, uint8_t kind, uint64_t h1, uint64_t h2, size_t *sz, uint32_t *a32, uint64_t *a64) {
    (void)p; (void)kind; (void)h1; (void)h2; (void)sz; (void)a32; (void)a64; return NULL;
}
bool shader_pack_store(ShaderPack *p, uint8_t kind, uint8_t stg, uint64_t h1, uint64_t h2,
                       uint32_t a32, uint64_t a64, const void *pay, size_t sz, bool ow) {
    (void)p; (void)kind; (void)stg; (void)h1; (void)h2; (void)a32; (void)a64; (void)pay; (void)sz; (void)ow; return false;
}
#else
VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *c,
                                                    const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d; (void)c; (void)a; if (m) *m = VK_NULL_HANDLE; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *c,
                                                         const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) {
    (void)d; (void)c; (void)a; if (l) *l = VK_NULL_HANDLE; return VK_SUCCESS;
}
#endif
shaderc_compiler_t shaderc_compiler_initialize(void) { return (shaderc_compiler_t)1; }
void shaderc_compiler_release(shaderc_compiler_t c) { (void)c; }
shaderc_compile_options_t shaderc_compile_options_initialize(void) { return NULL; }
void shaderc_compile_options_release(shaderc_compile_options_t o) { (void)o; }
void shaderc_compile_options_set_target_env(shaderc_compile_options_t o, shaderc_target_env e, uint32_t v) {
    (void)o; (void)e; (void)v;
}
void shaderc_compile_options_set_optimization_level(shaderc_compile_options_t o, shaderc_optimization_level l) {
    (void)o; (void)l;
}
shaderc_compilation_result_t shaderc_compile_into_spv(shaderc_compiler_t c, const char *s, size_t n,
                                                      shaderc_shader_kind k, const char *fn, const char *ep,
                                                      const shaderc_compile_options_t o) {
    (void)c; (void)s; (void)n; (void)k; (void)fn; (void)ep; (void)o;
    return NULL;
}
shaderc_compilation_status shaderc_result_get_compilation_status(const shaderc_compilation_result_t r) {
    (void)r;
    return shaderc_compilation_status_compilation_error;
}
const char *shaderc_result_get_error_message(const shaderc_compilation_result_t r) { (void)r; return ""; }
size_t shaderc_result_get_length(const shaderc_compilation_result_t r) { (void)r; return 0; }
const char *shaderc_result_get_bytes(const shaderc_compilation_result_t r) { (void)r; return NULL; }
void shaderc_result_release(shaderc_compilation_result_t r) { (void)r; }

// ---- Maxwell synthetic instruction encoders
#define PT_BITS (7ull << 16)
#define P0_BITS (0ull << 16)
#define SCHED_OP 0x001fc00000000000ull
#define RZ_REG 255

static uint64_t enc_ld_attr(uint64_t pred, int d, uint32_t addr, int count) {
    return 0xefd8000000000000ull | pred | ((uint64_t)(count - 1) << 47) | ((uint64_t)addr << 20) |
           ((uint64_t)RZ_REG << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_st_attr(uint64_t pred, int s, uint32_t addr, int count) {
    return 0xeff0000000000000ull | pred | ((uint64_t)(count - 1) << 47) | ((uint64_t)addr << 20) |
           ((uint64_t)RZ_REG << 8) | (uint64_t)(s & 255);
}
static uint64_t enc_mov32i(uint64_t pred, int d, uint32_t imm32) {
    return 0x0100000000000000ull | pred | ((uint64_t)imm32 << 20) | (uint64_t)(d & 255);
}
static uint64_t enc_fmul32i(uint64_t pred, int d, int a, uint32_t imm32) {
    return 0x1e00000000000000ull | pred | ((uint64_t)imm32 << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_fadd_reg(uint64_t pred, int d, int a, int b, bool neg_a, bool neg_b) {
    return 0x5c58000000000000ull | pred | ((uint64_t)neg_a << 48) | ((uint64_t)neg_b << 45) |
           ((uint64_t)(b & 255) << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_fmul_reg(uint64_t pred, int d, int a, int b) {
    return 0x5c68000000000000ull | pred | ((uint64_t)(b & 255) << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_fmul_imm(uint64_t pred, int d, int a, uint32_t top20, int sc, bool neg_b, bool sat) {
    return 0x3868000000000000ull | pred | (((uint64_t)top20 >> 19) << 56) | ((uint64_t)sat << 50) |
           ((uint64_t)neg_b << 48) | ((uint64_t)(sc & 7) << 41) |
           (((uint64_t)top20 & 0x7FFFFull) << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_mov_reg(uint64_t pred, int d, int b) {
    return 0x5c98000000000000ull | pred | ((uint64_t)(b & 255) << 20) | ((uint64_t)RZ_REG << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_tmml(uint64_t pred, int d, int a, uint32_t index, bool bindless) {
    uint64_t base = bindless ? 0xdf60000000000000ull : 0xdf58000000000000ull;
    return base | pred | (bindless ? 0ull : ((uint64_t)index << 36)) |
           (0x3ull << 31) | (1ull << 29) | ((uint64_t)a << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_ffma_imm_half(uint64_t pred, int d, int a, int c_reg, bool neg_c) {
    return 0x3280000000000000ull | pred | ((uint64_t)neg_c << 49) | ((uint64_t)(c_reg & 255) << 39) |
           (0x3f000ull << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_ipa(uint64_t pred, int d, int mode, int mul, uint32_t addr) {
    return 0xe00000000000ff00ull | pred | ((uint64_t)mode << 54) | ((uint64_t)addr << 28) |
           ((uint64_t)(mul & 255) << 20) | (uint64_t)(d & 255);
}
static uint64_t enc_mufu_rcp(uint64_t pred, int d, int a) {
    return 0x5080000000000000ull | pred | (4ull << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_texs_msel(uint64_t pred, int d, int d1, int a, int b, int info, int msel, bool f32, uint32_t index) {
    return 0xd000000000000000ull | pred | ((uint64_t)f32 << 59) | ((uint64_t)info << 53) | ((uint64_t)msel << 50) |
           ((uint64_t)index << 36) | ((uint64_t)(d1 & 255) << 28) | ((uint64_t)(b & 255) << 20) |
           ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_texs(uint64_t pred, int d, int d1, int a, int b, int info, uint32_t index) {
    return enc_texs_msel(pred, d, d1, a, b, info, 0, false, index);
}
static uint64_t enc_tlds(uint64_t pred, int d, int d1, int a, int b, int info, uint32_t index) {
    return 0xd200000000000000ull | pred | ((uint64_t)info << 53) | ((uint64_t)index << 36) |
           ((uint64_t)(d1 & 255) << 28) | ((uint64_t)(b & 255) << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_tld4(uint64_t pred, int d, int a, uint32_t index) {
    return 0xc838000000000000ull | pred | ((uint64_t)index << 36) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_txq(uint64_t pred, int d, int a, int qt, uint32_t mask, uint32_t index) {
    return 0xdf48000000000000ull | pred | ((uint64_t)index << 36) | ((uint64_t)mask << 31) |
           ((uint64_t)qt << 22) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_tex(uint64_t pred, int d, int a, int b, uint32_t index, int lod_mode) {
    return 0xc038000000000000ull | pred | ((uint64_t)lod_mode << 55) | ((uint64_t)index << 36) |
           (0xFull << 31) | (1ull << 29) | ((uint64_t)(b & 255) << 20) | ((uint64_t)(a & 255) << 8) | (uint64_t)(d & 255);
}
static uint64_t enc_bra(uint64_t pred, int32_t byte_off) {
    return 0xe240000000000000ull | pred | 15ull | (((uint64_t)(uint32_t)byte_off & 0xFFFFFFull) << 20);
}
static uint64_t enc_exit(uint64_t pred) { return 0xe300000000000000ull | pred; }

typedef struct {
    uint8_t blob[4096];
    uint64_t *code;
    size_t nw;
} ProgAsm;

static void asm_init(ProgAsm *a, bool is_fs) {
    memset(a, 0, sizeof *a);
    a->code = (uint64_t *)(a->blob + 0x80);
    if (is_fs) {
        *(uint32_t *)(a->blob + 0x30 + 0x48) = 0x7u;
        for (int attr = 0; attr < 32; attr++) a->blob[0x30 + 0x18 + attr] = 0xAAu;
    }
}
static size_t asm_push(ProgAsm *a, uint64_t op) {
    if ((a->nw % 4u) == 0u) a->code[a->nw++] = SCHED_OP;
    size_t idx = a->nw;
    a->code[a->nw++] = op;
    return idx;
}
static size_t asm_finish(ProgAsm *a) {
    asm_push(a, enc_exit(PT_BITS));
    asm_push(a, enc_bra(PT_BITS, -8));
    return 0x80u + a->nw * sizeof(uint64_t);
}

static void build_vs(ProgAsm *a, bool flip_y_formula, bool use_ffma, bool pred_pos_z_only,
                     bool pred_pos_x, bool cross_blk_st, bool extra_offset) {
    asm_init(a, false);
    asm_push(a, enc_ld_attr(PT_BITS, 0, 0x80u, 4));
    asm_push(a, enc_st_attr(pred_pos_x ? P0_BITS : PT_BITS, 0, 0x70u, 1));
    asm_push(a, enc_st_attr(PT_BITS, 1, 0x74u, 1));
    asm_push(a, enc_st_attr(pred_pos_z_only ? P0_BITS : PT_BITS, 2, 0x78u, 1));
    asm_push(a, enc_st_attr(PT_BITS, 3, 0x7cu, 1));
    if (cross_blk_st) {
        asm_push(a, enc_bra(PT_BITS, 8));
        asm_push(a, enc_mov32i(PT_BITS, 20, 0u));
    }
    if (use_ffma) {
        asm_push(a, enc_fmul32i(PT_BITS, 7, 3, 0x3f000000u));
        asm_push(a, enc_ffma_imm_half(PT_BITS, 4, 0, 7, false));
        asm_push(a, enc_fmul32i(PT_BITS, 8, 1, flip_y_formula ? 0x3f000000u : 0xbf000000u));
        asm_push(a, enc_fadd_reg(PT_BITS, 5, 8, 7, false, false));
    } else {
        asm_push(a, enc_fadd_reg(PT_BITS, 8, 0, 3, false, false));
        asm_push(a, enc_fmul32i(PT_BITS, 4, 8, 0x3f000000u));
        asm_push(a, enc_fadd_reg(PT_BITS, 9, 1, 3, !flip_y_formula, false));
        asm_push(a, enc_fmul32i(PT_BITS, 5, 9, 0x3f000000u));
    }
    if (extra_offset) {
        asm_push(a, enc_mov32i(PT_BITS, 21, 0x3d000000u));
        asm_push(a, enc_fadd_reg(PT_BITS, 4, 4, 21, false, false));
    }
    asm_push(a, enc_st_attr(PT_BITS, 4, 0x80u, 1));
    asm_push(a, enc_st_attr(PT_BITS, 5, 0x84u, 1));
    asm_push(a, enc_st_attr(PT_BITS, 3, 0x8cu, 1));
}

static void build_fs(ProgAsm *a, int variant) {
    asm_init(a, true);
    if (variant == 2) a->blob[0x30 + 0x18] = 0xFFu;
    if (variant == 1) {
        asm_push(a, enc_ipa(PT_BITS, 0, 0, RZ_REG, 0x8cu));
        asm_push(a, enc_mufu_rcp(PT_BITS, 1, 0));
        asm_push(a, enc_ipa(PT_BITS, 2, 1, 1, 0x80u));
        asm_push(a, enc_ipa(PT_BITS, 3, 1, 1, 0x84u));
        asm_push(a, enc_tex(PT_BITS, 4, 2, RZ_REG, 8u, 1));
    } else if (variant == 3) {
        asm_push(a, enc_ipa(PT_BITS, 2, 2, RZ_REG, 0x80u));
        asm_push(a, enc_ipa(PT_BITS, 3, 2, RZ_REG, 0x84u));
        asm_push(a, enc_texs(PT_BITS, 4, 6, 2, 3, 1, 8u));
    } else {
        asm_push(a, enc_ipa(PT_BITS, 0, 0, RZ_REG, 0x80u));
        asm_push(a, enc_ipa(PT_BITS, 1, 0, RZ_REG, 0x84u));
        asm_push(a, enc_ipa(PT_BITS, 2, 0, RZ_REG, 0x8cu));
        asm_push(a, enc_mufu_rcp(PT_BITS, 3, 2));
        asm_push(a, enc_fmul_reg(PT_BITS, 4, 0, 3));
        asm_push(a, enc_fmul_reg(PT_BITS, 5, 1, 3));
        if (variant == 4) {
            asm_push(a, enc_mov32i(PT_BITS, 6, 0x3d000000u));
            asm_push(a, enc_fadd_reg(PT_BITS, 4, 4, 6, false, false));
        }
        if (variant == 10) {
            asm_push(a, enc_bra(PT_BITS, 8));
            asm_push(a, enc_mov32i(PT_BITS, 20, 0u));
        }
        if (variant == 5) {
            asm_push(a, enc_tlds(PT_BITS, 4, 6, 4, 5, 2, 8u));
        } else if (variant == 6) {
            asm_push(a, enc_tld4(PT_BITS, 4, 4, 8u));
        } else if (variant == 7) {
            asm_push(a, enc_mov32i(PT_BITS, 6, 0u));
            asm_push(a, enc_txq(PT_BITS, 4, 6, 1, 0xFu, 8u));
        } else if (variant == 8) {
            asm_push(a, enc_mov32i(PT_BITS, 6, 0x40000000u));
            asm_push(a, enc_tex(PT_BITS, 4, 4, 6, 8u, 3));
        } else {
            asm_push(a, enc_texs(PT_BITS, 8, 10, 4, 5, 1, 8u));
            if (variant == 9) {
                asm_push(a, enc_mov32i(PT_BITS, 6, 0x3e000000u));
                asm_push(a, enc_fadd_reg(PT_BITS, 4, 4, 6, false, false));
                asm_push(a, enc_texs(PT_BITS, 12, 14, 4, 5, 1, 8u));
            }
            asm_push(a, enc_st_attr(PT_BITS, 8, 0x00u, 3));
        }
    }
}

static void test_gating_and_modes(void) {
    assert(vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", true, NULL, false));
    assert(vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r50p0-00eac0", true, NULL, false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r48p0-01eac0", true, NULL, false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, NULL, true, NULL, false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", false, NULL, false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_MESA_TURNIP, "Mesa 25.0", true, NULL, false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_QUALCOMM_PROPRIETARY, "Qualcomm 800", true, NULL, false));

    assert(vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", true, "", false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_MESA_TURNIP, "Mesa 25.0", true, "", false));
    assert(vk_classic_roaa_want(VK_DRIVER_ID_MESA_TURNIP, "Mesa 25.0", true, "1", false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", true, "0", false));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", true, "1", true));
    assert(!vk_classic_roaa_want(VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0", true, NULL, true));

    // Must require !dyn_render, sync2, vkCreateRenderPass2, EXT_ROAA feature, and maxInputAttachments >= 1
    assert(vk_classic_roaa_can_enable(true, false, true, true, true, true, 8));
    assert(!vk_classic_roaa_can_enable(false, false, true, true, true, true, 8));
    assert(!vk_classic_roaa_can_enable(true, true, true, true, true, true, 8));
    assert(!vk_classic_roaa_can_enable(true, false, false, true, true, true, 8));
    assert(!vk_classic_roaa_can_enable(true, false, true, false, true, true, 8));
    assert(!vk_classic_roaa_can_enable(true, false, true, true, false, true, 8));
    assert(!vk_classic_roaa_can_enable(true, false, true, true, true, false, 8));
    assert(!vk_classic_roaa_can_enable(true, false, true, true, true, true, 0));

    // Classic subpass Mode 0/1/2 validation & ROAA activation predicate
    assert(vk_rp_key_valid(VK_RP_ROAA_NONE, 0));
    assert(!vk_rp_key_valid(VK_RP_ROAA_NONE, 1));
    assert(vk_rp_key_valid(VK_RP_ROAA_SINGLE, 0));
    assert(!vk_rp_key_valid(VK_RP_ROAA_SINGLE, 1));
    assert(vk_rp_key_valid(VK_RP_ROAA_SPLIT2, 0));
    assert(vk_rp_key_valid(VK_RP_ROAA_SPLIT2, 1));
    assert(!vk_rp_key_valid(VK_RP_ROAA_SPLIT2, 2));

    assert(!vk_rp_subpass_is_roaa(VK_RP_ROAA_NONE, 0));
    assert(vk_rp_subpass_is_roaa(VK_RP_ROAA_SINGLE, 0));
    assert(!vk_rp_subpass_is_roaa(VK_RP_ROAA_SPLIT2, 0));
    assert(vk_rp_subpass_is_roaa(VK_RP_ROAA_SPLIT2, 1));

    // Slot lookup and self-write bitmask
    uint8_t slots[8] = {1, 3, 6, 0};
    uint8_t atts[8] = {1, 3, 5, 0};
    assert(vk_local_read_slot_att(slots, atts, 0) == 1);
    assert(vk_local_read_slot_att(slots, atts, 2) == 3);
    assert(vk_local_read_slot_att(slots, atts, 5) == 5);
    assert(vk_local_read_slot_att(slots, atts, 1) == -1);
    assert(vk_local_read_slot_att(slots, atts, -1) == -1);
    assert(vk_local_read_slot_att(slots, atts, 64) == -1);
    assert(vk_local_read_self_write_mask(slots, atts, 0x0Au) == 0x0Au);
    assert(vk_local_read_self_write_mask(slots, atts, 0x04u) == 0x00u);
    assert(vk_local_read_self_write_mask(slots, atts, 0xFFu) == 0x2Au);
}

static void test_maxwell_analysis_and_codegen(void) {
    ProgAsm a;
    ShaderKey vk = {.glsl = 1, .flip_y = true};
    size_t sz = 0;
    ShaderInfo *si = NULL;

    build_vs(&a, true, false, false, false, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && !si->error[0] && si->screen_uv_mask == 0x1u);
    maxwell_free(si);

    build_vs(&a, true, true, true, false, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && !si->error[0] && si->screen_uv_mask == 0x1u);
    maxwell_free(si);

    ShaderKey vk_nofy = {.glsl = 1, .flip_y = false};
    build_vs(&a, false, false, false, false, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk_nofy);
    assert(si && si->msl && !si->error[0] && si->screen_uv_mask == 0x1u);
    maxwell_free(si);

    ShaderKey vk_fx = {.glsl = 1, .flip_y = true, .flip_x = true};
    build_vs(&a, true, false, false, false, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk_fx);
    assert(si && si->msl && si->screen_uv_mask == 0u);
    maxwell_free(si);

    build_vs(&a, false, false, false, false, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && si->screen_uv_mask == 0u);
    maxwell_free(si);

    build_vs(&a, true, false, false, false, false, true);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && si->screen_uv_mask == 0u);
    maxwell_free(si);

    build_vs(&a, true, false, false, true, false, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && si->screen_uv_mask == 0u);
    maxwell_free(si);

    build_vs(&a, true, false, false, false, true, false);
    sz = asm_finish(&a);
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_VERTEX, &vk);
    assert(si && si->msl && si->screen_uv_mask == 0u);
    maxwell_free(si);

    ShaderKey fk_base = {.glsl = 1, .flip_y = true};
    for (int v = 0; v <= 1; v++) {
        build_fs(&a, v);
        sz = asm_finish(&a);
        si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_base);
        assert(si && si->msl && !si->error[0] && si->ntex == 1 && si->tex[0].local_read_var == 1u);
        assert(strstr(si->msl, "uniform sampler2D t0;") != NULL);
        assert(strstr(si->msl, "subpassInput") == NULL);
        maxwell_free(si);

        ShaderKey fk_lr = fk_base;
        fk_lr.local_read_slot[0] = 1u;
        fk_lr.local_read_att[0] = 3u;
        si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_lr);
        assert(si && si->msl && !si->error[0]);
        assert(strstr(si->msl, "layout(input_attachment_index = 3, set = 1, binding = 32) uniform subpassInput t0;") != NULL);
        assert(strstr(si->msl, "subpassLoad(t0)") != NULL);
        assert(strstr(si->msl, "tsize0(") == NULL);
        maxwell_free(si);
    }

    for (int v = 2; v <= 10; v++) {
        build_fs(&a, v);
        sz = asm_finish(&a);
        si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_base);
        assert(si && si->msl && !si->error[0]);
        assert(si->ntex >= 1 && si->tex[0].local_read_var == 0u);
        maxwell_free(si);

        if (v >= 5 && v <= 8) {
            ShaderKey fk_bad = fk_base;
            fk_bad.local_read_slot[0] = 1u;
            fk_bad.local_read_att[0] = 1u;
            si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_bad);
            assert(si && si->msl == NULL && si->error[0] != 0);
            maxwell_free(si);
        }
    }

    // TMML fail-closed check
    asm_init(&a, true);
    asm_push(&a, enc_ipa(PT_BITS, 0, 0, RZ_REG, 0x80u));
    asm_push(&a, enc_ipa(PT_BITS, 1, 0, RZ_REG, 0x84u));
    asm_push(&a, enc_ipa(PT_BITS, 2, 0, RZ_REG, 0x8cu));
    asm_push(&a, enc_mufu_rcp(PT_BITS, 3, 2));
    asm_push(&a, enc_fmul_reg(PT_BITS, 4, 0, 3));
    asm_push(&a, enc_fmul_reg(PT_BITS, 5, 1, 3));
    asm_push(&a, enc_texs(PT_BITS, 8, 10, 4, 5, 1, 8u));
    asm_push(&a, enc_tmml(PT_BITS, 6, 4, 8u, false));
    asm_push(&a, enc_st_attr(PT_BITS, 8, 0x00u, 3));
    sz = asm_finish(&a);
    ShaderKey fk_tmml = fk_base;
    fk_tmml.local_read_slot[0] = 1u;
    fk_tmml.local_read_att[0] = 0u;
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_tmml);
    assert(si && si->msl == NULL && si->error[0] != 0);
    maxwell_free(si);

    // Partial TEXS write-mask kill precision
    for (int tc = 0; tc < 3; tc++) {
        asm_init(&a, true);
        asm_push(&a, enc_ipa(PT_BITS, 0, 0, RZ_REG, 0x80u));
        asm_push(&a, enc_ipa(PT_BITS, 1, 0, RZ_REG, 0x84u));
        asm_push(&a, enc_ipa(PT_BITS, 2, 0, RZ_REG, 0x8cu));
        asm_push(&a, enc_mufu_rcp(PT_BITS, 3, 2));
        asm_push(&a, enc_fmul_reg(PT_BITS, 4, 0, 3));
        asm_push(&a, enc_fmul_reg(PT_BITS, 7, 1, 3));
        asm_push(&a, enc_mov32i(PT_BITS, 20, 0u));
        asm_push(&a, enc_mov32i(PT_BITS, 21, 0u));
        if (tc == 0) asm_push(&a, enc_texs_msel(PT_BITS, 6, RZ_REG, 20, 21, 1, 1, true, 9u));
        else if (tc == 1) asm_push(&a, enc_texs_msel(PT_BITS, 0, 6, 20, 21, 1, 0, true, 9u));
        else asm_push(&a, enc_texs_msel(PT_BITS, 0, 6, 20, 21, 1, 4, true, 9u));
        asm_push(&a, enc_texs_msel(PT_BITS, 8, 10, 4, 7, 1, 4, true, 8u));
        asm_push(&a, enc_st_attr(PT_BITS, 8, 0x00u, 3));
        sz = asm_finish(&a);
        si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_base);
        assert(si && si->msl && !si->error[0] && si->ntex == 2);
        assert(si->tex[0].local_read_var == 0u);
        assert(si->tex[1].local_read_var == (tc < 2 ? 1u : 0u));
        maxwell_free(si);
    }

    // soft_linear collision fail-closed
    build_fs(&a, 0);
    sz = asm_finish(&a);
    ShaderKey fk_coll = fk_base;
    fk_coll.soft_linear = 1ull;
    fk_coll.local_read_slot[0] = 1u;
    fk_coll.local_read_att[0] = 0u;
    si = maxwell_translate_bounded(a.blob, sz, 0, STAGE_FRAGMENT, &fk_coll);
    assert(si && si->msl == NULL && si->error[0] != 0);
    maxwell_free(si);
}

static void test_reflect_and_descriptor_plan(void) {
    static const uint32_t spv[] = {
        0x07230203u, 0x00010000u, 0u, 9u, 0u,
        (4u << 16) | 71u, 3u, 34u, 1u,
        (4u << 16) | 71u, 3u, 33u, 32u,
        (4u << 16) | 71u, 7u, 34u, 1u,
        (4u << 16) | 71u, 7u, 33u, 33u,
        (2u << 16) | 19u, 8u,
        (9u << 16) | 25u, 1u, 8u, 6u, 0u, 0u, 0u, 2u, 0u,
        (4u << 16) | 32u, 2u, 0u, 1u,
        (4u << 16) | 59u, 2u, 3u, 0u,
        (9u << 16) | 25u, 4u, 8u, 1u, 0u, 0u, 0u, 1u, 0u,
        (3u << 16) | 27u, 5u, 4u,
        (4u << 16) | 32u, 6u, 0u, 5u,
        (4u << 16) | 59u, 6u, 7u, 0u,
    };
    VkBindingInfo binds[8] = {0};
    int n = vk_reflect(spv, sizeof spv / sizeof spv[0], binds, 8);
    assert(n == 2);
    assert(binds[0].set == 1 && binds[0].binding == 32 && binds[0].type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT);
    assert(binds[1].set == 1 && binds[1].binding == 33 && binds[1].type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);

#ifdef TEST_HAS_RENDER_HOTPATH
    DescriptorPlan plan;
    vk_build_descriptor_plan(binds, n, 1u, &plan);
    assert(plan.nregular == 2 && plan.ndeferred == 0);
    assert(plan.regular[0] == 0 && plan.regular[1] == 1);
#endif
}

static void test_shader_meta_v4_roundtrip(void) {
    char tmpdir[] = "/data/local/tmp/roaa_meta_XXXXXX";
    assert(mkdtemp(tmpdir) != NULL);

    ProgAsm a;
    build_vs(&a, true, false, false, false, false, false);
    size_t vs_sz = asm_finish(&a);
    ShaderKey vk1 = {.glsl = 1, .flip_y = true, .local_read_slot = {1}, .local_read_att = {2}};
    ShaderKey vk2 = {.glsl = 1, .flip_y = true};
    uint64_t vh1 = 0, vh2 = 0, vh1b = 0, vh2b = 0;
    assert(mw_stage_key(a.blob, 0x10000u, 0, STAGE_VERTEX, &vk1, 0, 0, 0, "roaa-test", &vh1, &vh2));
    assert(mw_stage_key(a.blob, 0x10000u, 0, STAGE_VERTEX, &vk2, 0, 0, 0, "roaa-test", &vh1b, &vh2b));
    assert(vh1 == vh1b && vh2 == vh2b);  // STAGE_VERTEX canonicalizes away FS-only local_read fields

    ShaderInfo *vsi = maxwell_translate_bounded(a.blob, vs_sz, 0, STAGE_VERTEX, &vk2);
    assert(vsi && vsi->screen_uv_mask == 0x1u);
    assert(mw_meta_store(tmpdir, vh1, vh2, STAGE_VERTEX, vsi, 0x123456789abcdef0ull, true, 0));
    uint64_t spvh = 0;
    bool vid = false;
    ShaderInfo *vsi2 = mw_meta_load(tmpdir, vh1, vh2, STAGE_VERTEX, &spvh, &vid, NULL);
    assert(vsi2 && spvh == 0x123456789abcdef0ull && vid && vsi2->screen_uv_mask == 0x1u);
    maxwell_free(vsi);
    maxwell_free(vsi2);

    build_fs(&a, 0);
    size_t fs_sz = asm_finish(&a);
    ShaderKey fk1 = {.glsl = 1, .flip_y = true};
    ShaderKey fk2 = {.glsl = 1, .flip_y = true, .local_read_slot = {1}, .local_read_att = {3}};
    uint64_t fh1 = 0, fh2 = 0, fh1b = 0, fh2b = 0;
    assert(mw_stage_key(a.blob, 0x10000u, 0, STAGE_FRAGMENT, &fk1, 0, 0, 0, "roaa-test", &fh1, &fh2));
    assert(mw_stage_key(a.blob, 0x10000u, 0, STAGE_FRAGMENT, &fk2, 0, 0, 0, "roaa-test", &fh1b, &fh2b));
    assert(fh1 != fh1b || fh2 != fh2b);

    ShaderInfo *fsi = maxwell_translate_bounded(a.blob, fs_sz, 0, STAGE_FRAGMENT, &fk1);
    assert(fsi && fsi->ntex == 1 && fsi->tex[0].local_read_var == 1u);
    assert(mw_meta_store(tmpdir, fh1, fh2, STAGE_FRAGMENT, fsi, 0x0fedcba987654321ull, false, 1));
    uint8_t fg = 0;
    ShaderInfo *fsi2 = mw_meta_load(tmpdir, fh1, fh2, STAGE_FRAGMENT, &spvh, NULL, &fg);
    assert(fsi2 && spvh == 0x0fedcba987654321ull && fg == 1);
    assert(fsi2->ntex == 1 && fsi2->tex[0].local_read_var == 1u);
    maxwell_free(fsi);
    maxwell_free(fsi2);

    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf \"%s\"", tmpdir);
    (void)system(cmd);
}

int main(void) {
    test_gating_and_modes();
    test_maxwell_analysis_and_codegen();
    test_reflect_and_descriptor_plan();
    test_shader_meta_v4_roundtrip();
    puts("PASS: test_classic_roaa (gating, Mode 0/1/2, Maxwell analysis/codegen, vk_reflect, descriptor plan, meta v4)");
    return 0;
}
