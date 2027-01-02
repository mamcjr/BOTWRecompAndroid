// Buffer -> texture copies into a BC texture decoded on the CPU (no BC on the GPU): vk_bc_decode_copy must stage
// exactly what vkCmdCopyBufferToImage reads for the image's own format, decoded texel for texel or transcoded block
// for block. Includes the implementation; unrelated sections are discarded at link.
#ifndef __ANDROID__
#error "test_bc_copy.c tests Android-only vk_bc_decode_copy"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/vulkan/textures.c"

// ---- what the code under test reaches
static uint8_t staging[1 << 20];
static uint64_t staged;
VkSpan vk_transient(uint64_t size, uint64_t align) {
    (void)align;
    if (size > sizeof staging) abort();
    memset(staging, 0xEE, sizeof staging);
    staged = size;
    return (VkSpan){VK_NULL_HANDLE, 0, staging};
}
static void fill_stub_blocks(const uint8_t *src, uint32_t src_stride, uint8_t *dst, uint32_t dst_stride, uint64_t n,
                             uint8_t tag) {
    for (uint64_t i = 0; i < n; i++) memset(dst + i * dst_stride, (uint8_t)(src[i * src_stride] ^ tag), dst_stride);
}
void bc1_to_astc(const uint8_t *bc1, uint8_t *astc, uint64_t n) { fill_stub_blocks(bc1, 8, astc, 16, n, 0xAB); }
void bc3_to_astc(const uint8_t *bc3, uint8_t *astc, uint64_t n) { fill_stub_blocks(bc3, 16, astc, 16, n, 0xCD); }
void bc5_unorm_to_astc_la(const uint8_t *bc5, uint8_t *astc, uint64_t n) { fill_stub_blocks(bc5, 16, astc, 16, n, 0xEF); }
void bc4_to_eac(const uint8_t *bc4, uint8_t *eac, uint64_t n, int is_signed) {
    fill_stub_blocks(bc4, 8, eac, 8, n, is_signed ? 0x45 : 0x44);
}
void bc5_to_eac(const uint8_t *bc5, uint8_t *eac, uint64_t n, int is_signed) {
    fill_stub_blocks(bc5, 16, eac, 16, n, is_signed ? 0x55 : 0x54);
}
void bc_eac_warmup_start(void) {}
bool vk_driver_is_panvk(void) { return false; }
WdMark vk_wd_enter(uint32_t stage, uint64_t arg) { (void)stage, (void)arg; return (WdMark){0}; }
void vk_wd_leave(WdMark m) { (void)m; }
VkG g_vk;
static void fake_format_props(VkPhysicalDevice phys, VkFormat fmt, VkFormatProperties *p) {
    (void)phys;
    (void)fmt;
    memset(p, 0, sizeof *p);
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
}
PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = fake_format_props;
void rt_fatal_trace(void) { abort(); }

static int failures;

// Bytes vkCmdCopyBufferToImage reads for the region exec.c copy_buffer_to_texture builds (bufferRowLength =
// wb * 4 texels, bufferImageHeight = hb * 4 rows) in the image's format: texel_bytes per texel, or block_bytes per 4x4 block.
static uint64_t vulkan_reads(uint32_t wb, uint32_t hb, uint32_t nz, uint32_t texel_bytes, uint32_t block_bytes) {
    return texel_bytes ? (uint64_t)wb * 4 * hb * 4 * nz * texel_bytes : (uint64_t)wb * hb * nz * block_bytes;
}

// Non-flat BC4 block test: endpoints differ (e0 > e1) and pixel (px, py) selects index 0 on even columns and 1 on odd
// columns so both inter-block slice/row strides and intra-block 4x4 pitch/texel ordering are validated.
static void check_bc4(uint32_t wb, uint32_t hb, uint32_t nz, uint64_t row_pad, uint64_t img_pad, bool is_signed) {
    TexBackend b = {
        .bc_vf = is_signed ? VK_FORMAT_BC4_SNORM_BLOCK : VK_FORMAT_BC4_UNORM_BLOCK,
        .format = is_signed ? VK_FORMAT_R8_SNORM : VK_FORMAT_R8_UNORM,
    };
    uint64_t row = (uint64_t)wb * 8 + row_pad;
    uint64_t img = (uint64_t)hb * row + img_pad;
    uint8_t *blocks = malloc((size_t)(img * nz + 512));
    if (!blocks) abort();
    memset(blocks, 0x77, (size_t)(img * nz + 512));  // padding/sentinel bytes must never leak into decoded output
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++)
            for (uint32_t x = 0; x < wb; x++) {
                uint64_t blk = ((uint64_t)z * hb + y) * wb + x;
                uint8_t *k = blocks + (uint64_t)z * img + (uint64_t)y * row + (uint64_t)x * 8;
                if (is_signed) {
                    int8_t e0 = (int8_t)(40 + (blk % 5) * 10);
                    int8_t e1 = (int8_t)(-50 + (blk % 5) * 5);
                    k[0] = (uint8_t)e0;
                    k[1] = (uint8_t)e1;
                } else {
                    k[0] = (uint8_t)(0x80 + (blk % 7) * 8);
                    k[1] = (uint8_t)(0x10 + (blk % 7) * 4);
                }
                // 16 3-bit indices: index 0 for even px, index 1 for odd px -> pattern 0,1,0,1 per row.
                uint64_t idx = 0;
                for (int i = 0; i < 16; i++) idx |= ((uint64_t)(i & 1)) << (i * 3);
                for (int i = 0; i < 6; i++) k[2 + i] = (uint8_t)(idx >> (i * 8));
            }
    VkSpan s = vk_bc_decode_copy(&b, blocks, row, img, wb, hb, nz, 8);
    int bad = 0;
    uint64_t want_bytes = vulkan_reads(wb, hb, nz, 1, 0);
    if (staged != want_bytes) {
        printf("  staged %llu bytes, Vulkan reads %llu\n", (unsigned long long)staged, (unsigned long long)want_bytes);
        bad++;
    }
    const uint8_t *o = s.ptr;
    for (uint32_t z = 0; z < nz && !bad; z++)
        for (uint32_t y = 0; y < hb * 4; y++)
            for (uint32_t x = 0; x < wb * 4; x++) {
                uint64_t blk = ((uint64_t)z * hb + y / 4) * wb + x / 4;
                uint8_t want;
                if (is_signed) {
                    int8_t e0 = (int8_t)(40 + (blk % 5) * 10);
                    int8_t e1 = (int8_t)(-50 + (blk % 5) * 5);
                    want = (uint8_t)((x & 1) ? e1 : e0);
                } else {
                    want = (x & 1) ? (uint8_t)(0x10 + (blk % 7) * 4) : (uint8_t)(0x80 + (blk % 7) * 8);
                }
                uint8_t got = o[((uint64_t)z * hb * 4 + y) * wb * 4 + x];
                if (got != want && bad++ < 4) printf("  texel (%u,%u,%u) is %#x, want %#x\n", x, y, z, got, want);
            }
    if (want_bytes < sizeof staging && staging[want_bytes] != 0xEE) {
        printf("  overran staging guard byte at %llu: %#x\n", (unsigned long long)want_bytes, staging[want_bytes]);
        bad++;
    }
    printf("%s BC4%s %ux%ux%u (pad %llu/%llu) -> R8 (%d errors)\n", bad ? "FAIL" : "ok  ", is_signed ? "_SNORM" : "",
           wb * 4, hb * 4, nz, (unsigned long long)row_pad, (unsigned long long)img_pad, bad);
    failures += bad != 0;
    free(blocks);
}

// Verify uncompressed CPU decode for BC1/BC2/BC3/BC5/BC6H/BC7 against direct bc_decode_rows reference output,
// including multi-slice padding and the g_bc_pool parallel decode path (wb=32, hb=16 -> 512 blocks).
static void check_decoded(VkFormat bc, VkFormat dst_fmt, uint32_t wb, uint32_t hb, uint32_t nz, uint32_t bsize,
                          uint32_t bpp, uint64_t row_pad, uint64_t img_pad, const char *name) {
    TexBackend b = {.bc_vf = bc, .format = dst_fmt, .bc_astc_mode = VK_BC_ASTC_NONE};
    uint64_t row = (uint64_t)wb * bsize + row_pad;
    uint64_t img = (uint64_t)hb * row + img_pad;
    uint64_t slice_in = (uint64_t)wb * hb * bsize;
    uint64_t slice_out = (uint64_t)wb * 4 * hb * 4 * bpp;
    uint8_t *src = malloc((size_t)(img * nz + 64));
    uint8_t *tight = malloc((size_t)slice_in);
    uint8_t *ref = malloc((size_t)slice_out);
    if (!src || !tight || !ref) abort();
    memset(src, 0x5A, (size_t)(img * nz + 64));
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++)
            for (uint32_t x = 0; x < wb * bsize; x++)
                src[(uint64_t)z * img + (uint64_t)y * row + x] = (uint8_t)((z * 31 + y * 13 + x * 7 + 3) & 0xFF);
    VkSpan s = vk_bc_decode_copy(&b, src, row, img, wb, hb, nz, bsize);
    uint64_t want = vulkan_reads(wb, hb, nz, bpp, 0);
    int bad = (staged != want) ? 1 : 0;
    for (uint32_t z = 0; z < nz && !bad; z++) {
        for (uint32_t y = 0; y < hb; y++)
            memcpy(tight + (uint64_t)y * wb * bsize, src + (uint64_t)z * img + (uint64_t)y * row, (size_t)wb * bsize);
        bc_decode_rows(bc, tight, wb, 0, hb, bsize, ref, bpp);
        if (memcmp((const uint8_t *)s.ptr + (uint64_t)z * slice_out, ref, (size_t)slice_out) != 0) bad++;
    }
    if (want < sizeof staging && staging[want] != 0xEE) bad++;
    printf("%s %s %ux%ux%u: staged %llu, Vulkan reads %llu (%d errors)\n", bad ? "FAIL" : "ok  ", name, wb * 4, hb * 4,
           nz, (unsigned long long)staged, (unsigned long long)want, bad);
    failures += bad != 0;
    free(src);
    free(tight);
    free(ref);
}

// Verify compressed block-to-block transcode paths (EAC & ASTC 4x4): exact block byte counts, per-block stub dispatch
// tag + source byte echo across non-contiguous row/slice strides, and untouched trailing 0xEE guard.
static void check_transcode(VkFormat bc, VkFormat dst_fmt, uint8_t astc_mode, uint32_t bsize, uint32_t block_bytes,
                            uint8_t expect_tag, const char *name) {
    uint32_t wb = 6, hb = 5, nz = 2;
    uint64_t row = (uint64_t)wb * bsize + 16, img = (uint64_t)hb * row + 48;
    uint8_t *src = malloc((size_t)(img * nz + 64));
    if (!src) abort();
    memset(src, 0x99, (size_t)(img * nz + 64));
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++)
            for (uint32_t x = 0; x < wb; x++) {
                uint8_t id = (uint8_t)(z * 64 + y * 8 + x + 1);
                memset(src + (uint64_t)z * img + (uint64_t)y * row + (uint64_t)x * bsize, id, bsize);
            }
    TexBackend b = {.bc_vf = bc, .format = dst_fmt, .bc_astc_mode = astc_mode};
    VkSpan s = vk_bc_decode_copy(&b, src, row, img, wb, hb, nz, bsize);
    uint64_t want = vulkan_reads(wb, hb, nz, 0, block_bytes);
    int bad = (staged != want) ? 1 : 0;
    const uint8_t *o = s.ptr;
    for (uint32_t z = 0; z < nz && !bad; z++)
        for (uint32_t y = 0; y < hb && !bad; y++)
            for (uint32_t x = 0; x < wb && !bad; x++) {
                uint8_t id = (uint8_t)(z * 64 + y * 8 + x + 1);
                uint8_t expect = (uint8_t)(id ^ expect_tag);
                uint64_t off = (((uint64_t)z * hb + y) * wb + x) * block_bytes;
                for (uint32_t k = 0; k < block_bytes; k++) {
                    if (o[off + k] != expect) { bad++; break; }
                }
            }
    if (want < sizeof staging && staging[want] != 0xEE) bad++;
    printf("%s %s %ux%ux%u: staged %llu, Vulkan reads %llu (%d errors)\n", bad ? "FAIL" : "ok  ", name, wb * 4, hb * 4,
           nz, (unsigned long long)staged, (unsigned long long)want, bad);
    failures += bad != 0;
    free(src);
}

static void check_guards(void) {
    TexBackend b = {.bc_vf = VK_FORMAT_BC4_UNORM_BLOCK, .format = VK_FORMAT_R8_UNORM};
    static uint8_t dummy[16];
    bool ok = vk_bc_decode_copy(&b, dummy, 8, 8, 0, 4, 1, 8).ptr == NULL &&
              vk_bc_decode_copy(&b, dummy, 8, 8, 4, 0, 1, 8).ptr == NULL &&
              vk_bc_decode_copy(&b, dummy, 8, 8, 4, 4, 0, 8).ptr == NULL &&
              vk_bc_decode_copy(&b, dummy, 8, 8, 4, 4, 1, 0).ptr == NULL &&
              vk_bc_decode_copy(NULL, dummy, 8, 8, 4, 4, 1, 8).ptr == NULL &&
              vk_bc_decode_copy(&b, NULL, 8, 8, 4, 4, 1, 8).ptr == NULL;
    printf("%s zero/null guards\n", ok ? "ok  " : "FAIL");
    failures += !ok;
}

int main(void) {
    // The copy as it was: the 8-byte blocks staged as they are, read by Vulkan as R8 texels.
    printf("(before the fix: %u bytes staged for a 32x32 BC4 region, %llu read by the R8 copy)\n", 8 * 8 * 8,
           (unsigned long long)vulkan_reads(8, 8, 1, 1, 0));
    check_guards();
    check_bc4(8, 8, 1, 0, 0, false);
    check_bc4(8, 8, 4, 0, 0, false);
    check_bc4(3, 5, 2, 0, 0, false);
    check_bc4(4, 3, 2, 24, 64, false);  // non-contiguous row and slice strides
    check_bc4(4, 3, 2, 16, 32, true);   // BC4_SNORM -> R8_SNORM
    check_decoded(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM, 4, 3, 2, 8, 4, 16, 32, "BC1 -> RGBA8");
    check_decoded(VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM, 4, 3, 2, 16, 4, 0, 0, "BC2 -> RGBA8");
    check_decoded(VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_R8G8B8A8_SRGB, 4, 3, 2, 16, 4, 16, 32, "BC3_SRGB -> RGBA8_SRGB");
    check_decoded(VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_R8G8_UNORM, 4, 3, 2, 16, 2, 16, 32, "BC5 -> RG8");
    check_decoded(VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_R8G8_SNORM, 4, 3, 2, 16, 2, 0, 0, "BC5_SNORM -> RG8_SNORM");
    check_decoded(VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_R16G16B16A16_SFLOAT, 4, 3, 2, 16, 8, 16, 32, "BC6H_UFLOAT -> RGBA16F");
    check_decoded(VK_FORMAT_BC6H_SFLOAT_BLOCK, VK_FORMAT_R16G16B16A16_SFLOAT, 4, 3, 2, 16, 8, 0, 0, "BC6H_SFLOAT -> RGBA16F");
    // 32x16 blocks = 512 BC7 blocks -> exercises the parallel g_bc_pool decode path.
    check_decoded(VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM, 32, 16, 1, 16, 4, 0, 0, "BC7 parallel -> RGBA8");
    check_transcode(VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_EAC_R11_UNORM_BLOCK, VK_BC_ASTC_NONE, 8, 8, 0x44, "BC4 -> EAC_R11");
    check_transcode(VK_FORMAT_BC4_SNORM_BLOCK, VK_FORMAT_EAC_R11_SNORM_BLOCK, VK_BC_ASTC_NONE, 8, 8, 0x45, "BC4_SNORM -> EAC_R11_SNORM");
    check_transcode(VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_UNORM_BLOCK, VK_BC_ASTC_NONE, 16, 16, 0x54, "BC5 -> EAC_R11G11");
    check_transcode(VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK, VK_BC_ASTC_NONE, 16, 16, 0x55, "BC5_SNORM -> EAC_R11G11_SNORM");
    check_transcode(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_BC_ASTC_RGBA, 8, 16, 0xAB, "BC1 -> ASTC4x4");
    check_transcode(VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_BC_ASTC_RGBA, 16, 16, 0xCD, "BC3 -> ASTC4x4");
    check_transcode(VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_BC_ASTC_LA, 16, 16, 0xEF, "BC5 -> ASTC4x4 LA");
    vk_bc_pool_destroy(&g_bc_pool);
    if (failures) { printf("test_bc_copy: %d case(s) failed\n", failures); return 1; }
    printf("test_bc_copy: all passed\n");
    return 0;
}
