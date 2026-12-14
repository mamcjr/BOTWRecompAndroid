// Buffer -> texture copies into a BC texture decoded on the CPU (no BC on the GPU): vk_bc_decode_copy must stage
// exactly what vkCmdCopyBufferToImage reads for the image's own format, decoded texel for texel. Includes the
// implementation; unrelated sections are discarded at link.
#include <stdio.h>
#include "../runtime/nvn/vulkan/textures.c"

// ---- what the code under test reaches
static uint8_t staging[1 << 20];
static uint64_t staged;
VkSpan vk_transient(uint64_t size, uint64_t align) {
    (void)align;
    memset(staging, 0xEE, sizeof staging);
    staged = size;
    return (VkSpan){VK_NULL_HANDLE, 0, staging};
}
void bc1_to_astc(const uint8_t *bc1, uint8_t *astc, uint64_t n) { (void)bc1; memset(astc, 0xAB, n * 16); }
#ifdef __ANDROID__
void bc3_to_astc(const uint8_t *bc3, uint8_t *astc, uint64_t n) { (void)bc3; memset(astc, 0xCD, n * 16); }
void bc5_unorm_to_astc_la(const uint8_t *bc5, uint8_t *astc, uint64_t n) { (void)bc5; memset(astc, 0xEF, n * 16); }
WdMark vk_wd_enter(uint32_t stage, uint64_t arg) { (void)stage, (void)arg; return (WdMark){0}; }
void vk_wd_leave(WdMark m) { (void)m; }
bool vk_driver_is_panvk(void) { return false; }
#endif
VkG g_vk;
PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties;
void rt_fatal_trace(void) { abort(); }

static int failures;

// The bytes vkCmdCopyBufferToImage reads for the region exec.c copy_buffer_to_texture builds (bufferRowLength =
// wb * 4 texels, bufferImageHeight = hb * 4 rows) in the image's format: texel_bytes per texel, or 16 per ASTC 4x4 block.
static uint64_t vulkan_reads(uint32_t wb, uint32_t hb, uint32_t nz, uint32_t texel_bytes) {
    return texel_bytes ? (uint64_t)wb * 4 * hb * 4 * nz * texel_bytes : (uint64_t)wb * hb * nz * 16;
}

static void check_bc4(uint32_t wb, uint32_t hb, uint32_t nz) {
    TexBackend b = {.bc_vf = VK_FORMAT_BC4_UNORM_BLOCK};
    uint64_t n = (uint64_t)wb * hb * nz;
    uint8_t *blocks = malloc(n * 8 + 512);
    for (uint64_t i = 0; i < n; i++) {  // constant blocks, alternating per block: value 0x10 + i % 7 everywhere in it
        uint8_t v = (uint8_t)(0x10 + i % 7);
        uint8_t *k = blocks + i * 8;
        k[0] = v; k[1] = v;  // endpoints equal: every index decodes to v
        memset(k + 2, 0, 6);
    }
    memset(blocks + n * 8, 0x77, 512);  // the next bytes of the guest buffer (sentinel)
    VkSpan s = vk_bc_decode_copy(&b, blocks, (uint64_t)wb * 8, (uint64_t)wb * hb * 8, wb, hb, nz, 8);
    int bad = 0;
    if (staged != vulkan_reads(wb, hb, nz, 1)) {
        printf("  staged %llu bytes, Vulkan reads %llu\n", (unsigned long long)staged, (unsigned long long)vulkan_reads(wb, hb, nz, 1));
        bad++;
    }
    const uint8_t *o = s.ptr;
    for (uint32_t z = 0; z < nz && !bad; z++)
        for (uint32_t y = 0; y < hb * 4; y++)
            for (uint32_t x = 0; x < wb * 4; x++) {
                uint64_t blk = ((uint64_t)z * hb + y / 4) * wb + x / 4;
                uint8_t want = (uint8_t)(0x10 + blk % 7), got = o[((uint64_t)z * hb * 4 + y) * wb * 4 + x];
                if (got != want && bad++ < 4) printf("  texel (%u,%u,%u) is %#x, want %#x\n", x, y, z, got, want);
            }
    printf("%s BC4 %ux%ux%u -> R8 (%d errors)\n", bad ? "FAIL" : "ok  ", wb * 4, hb * 4, nz, bad);
    failures += bad != 0;
    free(blocks);
}

static void check_size(VkFormat bc, uint32_t bsize, uint32_t texel_bytes, const char *name) {
    TexBackend b = {.bc_vf = bc};
    static uint8_t blocks[8 * 8 * 2 * 16];
    memset(blocks, 0, sizeof blocks);
    vk_bc_decode_copy(&b, blocks, 8 * bsize, 8 * 8 * bsize, 8, 8, 2, bsize);
    bool ok = staged == vulkan_reads(8, 8, 2, texel_bytes);
    printf("%s %s 32x32x2: staged %llu, Vulkan reads %llu\n", ok ? "ok  " : "FAIL", name, (unsigned long long)staged,
           (unsigned long long)vulkan_reads(8, 8, 2, texel_bytes));
    failures += !ok;
}

int main(void) {
    // The copy as it was: the 8-byte blocks staged as they are, read by Vulkan as R8 texels.
    printf("(before the fix: %u bytes staged for a 32x32 BC4 region, %llu read by the R8 copy)\n", 8 * 8 * 8,
           (unsigned long long)vulkan_reads(8, 8, 1, 1));
    check_bc4(8, 8, 1);
    check_bc4(8, 8, 4);
    check_bc4(3, 5, 2);
    check_size(VK_FORMAT_BC5_UNORM_BLOCK, 16, 2, "BC5 -> RG8");
    check_size(VK_FORMAT_BC3_UNORM_BLOCK, 16, 4, "BC3 -> RGBA8");
    check_size(VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, 8, "BC6H -> RGBA16F");
    if (failures) { printf("test_bc_copy: %d case(s) failed\n", failures); return 1; }
    printf("test_bc_copy: all passed\n");
    return 0;
}
