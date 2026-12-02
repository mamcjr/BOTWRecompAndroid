#!/usr/bin/env python3
"""Check the format policy and production upload recording with mocked Vulkan commands."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BACKEND = ROOT / "runtime/nvn/vulkan"
VULKAN_HEADERS = ROOT / "android/deps/out/include"

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#define LOG(...) ((void)(0 && printf(__VA_ARGS__)))
enum { BC = 0, RGBA = 1, ASTC = 2 };
static const VkDeviceSize offsets[] = {0, 65536, 327680};
static const VkBuffer scratch;
static const VkPipeline s3tc = (VkPipeline)1, bc7 = (VkPipeline)2, encoder = (VkPipeline)3;
static const VkPipelineLayout layout;
static const VkDescriptorSet sets[2];
static const uint8_t *source;
static VkPipeline expected_decoder, bound;
static uint32_t wb_expected, width_expected, height_expected, next_y;
static uint32_t update, dispatch, barriers, copies, rows_current;

static VKAPI_ATTR void VKAPI_CALL buffer_barrier(VkCommandBuffer cb, VkDeviceSize offset, VkDeviceSize size,
    VkPipelineStageFlags2 src, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access) {
    (void)cb;
    if (barriers % 4 == 0) assert(offset == 0 && size == VK_WHOLE_SIZE && (src & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT));
    if (barriers % 4 == 1) assert(offset == 0 && src_access == VK_ACCESS_2_TRANSFER_WRITE_BIT && dst_access == VK_ACCESS_2_SHADER_READ_BIT);
    if (barriers % 4 == 2) assert(offset == offsets[RGBA] && size == rows_current * wb_expected * 64 &&
                                  dst == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT && dst_access == VK_ACCESS_2_SHADER_READ_BIT);
    if (barriers % 4 == 3) assert(offset == offsets[ASTC] && size == rows_current * wb_expected * 16 &&
                                  src_access == VK_ACCESS_2_SHADER_WRITE_BIT && dst_access == VK_ACCESS_2_TRANSFER_READ_BIT);
    barriers++;
}
VKAPI_ATTR void VKAPI_CALL vkCmdUpdateBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize offset, VkDeviceSize size, const void *data) {
    (void)cb;
    assert(dst == scratch && offset == 0 && size <= 65536 && size % (wb_expected * 16) == 0);
    assert(data == source + (size_t)next_y / 4 * wb_expected * 16);
    rows_current = size / (wb_expected * 16);
    update++;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bind, VkPipeline p) {
    (void)cb;
    assert(bind == VK_PIPELINE_BIND_POINT_COMPUTE);
    bound = p;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint b, VkPipelineLayout l,
    uint32_t first, uint32_t n, const VkDescriptorSet *set, uint32_t dyn_count, const uint32_t *dyn_offsets) {
    (void)cb; (void)b; (void)l; (void)dyn_offsets;
    assert(first == 0 && n == 1 && dyn_count == 0 && set == &sets[bound == encoder]);
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags stage,
    uint32_t off, uint32_t size, const void *data) {
    (void)cb; (void)l;
    const uint32_t *words = data;
    assert(!off && stage == VK_SHADER_STAGE_COMPUTE_BIT);
    if (bound == encoder) assert(size == 12 && words[0] == wb_expected*4 && words[1] == rows_current*4 && words[2] == 0);
    else assert(size == 36 && words[1] == wb_expected*4 && words[2] == rows_current*4 && words[3] == 1);
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    (void)cb;
    const uint32_t divisor = dispatch % 2 ? 8 : 2;
    assert(bound == (dispatch % 2 ? encoder : expected_decoder));
    assert(x == (wb_expected + divisor - 1) / divisor && y == (rows_current + divisor - 1) / divisor && z == 1);
    dispatch++;
}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage image, VkImageLayout l,
    uint32_t n, const VkBufferImageCopy *r) {
    (void)cb; (void)src; (void)image;
    assert(l == VK_IMAGE_LAYOUT_GENERAL && n == 1 && r->bufferOffset == offsets[ASTC]);
    assert(r->bufferRowLength == wb_expected * 4 && r->bufferImageHeight == 0);
    assert(r->imageSubresource.baseArrayLayer == 4 && r->imageSubresource.mipLevel == 3);
    assert(!r->imageOffset.x && r->imageOffset.y == (int32_t)next_y && !r->imageOffset.z);
    assert(r->imageExtent.width == width_expected && r->imageExtent.height &&
           r->imageExtent.height <= rows_current * 4 && next_y + r->imageExtent.height <= height_expected);
    next_y += r->imageExtent.height;
    copies++;
}
'''

TEST = r'''
static void check(VkFormat bc, VkPipeline pipeline, uint32_t w, uint32_t h, uint32_t batches) {
    static uint8_t blocks[4096 * 3 * 16];
    width_expected = w;
    height_expected = h;
    wb_expected = (w + 3) / 4;
    source = blocks;
    expected_decoder = pipeline;
    update = dispatch = barriers = copies = next_y = 0;
    VkBufferImageCopy region = {.bufferRowLength = wb_expected * 4, .imageExtent = {w, h, 1},
                                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 3, 4, 1}};
    vk_bc_astc_v3_upload(VK_NULL_HANDLE, VK_NULL_HANDLE, bc, blocks, region);
    assert(next_y == h && copies == batches && update == batches && dispatch == 2 * batches && barriers == 4 * batches);
}

int main(void) {
    assert(vk_bc_astc_v3_is_format(VK_FORMAT_ASTC_4x4_UNORM_BLOCK));
    assert(vk_bc_astc_v3_is_format(VK_FORMAT_ASTC_4x4_SRGB_BLOCK));
    assert(!vk_bc_astc_v3_is_format(VK_FORMAT_R8G8B8A8_UNORM));
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC2_UNORM_BLOCK) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC3_SRGB_BLOCK) == VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC7_SRGB_BLOCK) == VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC1_RGBA_UNORM_BLOCK) == VK_FORMAT_UNDEFINED);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC4_SNORM_BLOCK) == VK_FORMAT_UNDEFINED);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC5_UNORM_BLOCK) == VK_FORMAT_UNDEFINED);
    assert(vk_bc_astc_v3_color_format(VK_FORMAT_BC6H_UFLOAT_BLOCK) == VK_FORMAT_UNDEFINED);
    check(VK_FORMAT_BC2_UNORM_BLOCK, s3tc, 1, 1, 1);
    check(VK_FORMAT_BC3_SRGB_BLOCK, s3tc, 1023, 67, 2);
    check(VK_FORMAT_BC7_UNORM_BLOCK, bc7, 16383, 9, 3);
    return 0;
}
'''


def main():
    header = (BACKEND / "bc_astc_v3.h").read_text()
    backend = (BACKEND / "bc_astc_v3.c").read_text()
    format_policy = header[header.index("#define BC_ASTC_BATCH_BLOCKS"):header.index("void vk_bc_astc_v3_init")]
    upload = backend[backend.index("void vk_bc_astc_v3_upload"):backend.rindex("#endif")]
    compiler = shlex.split(os.environ.get("CC", "cc"))
    with tempfile.TemporaryDirectory() as temp:
        source, executable = Path(temp) / "test.c", Path(temp) / "test"
        source.write_text(PRELUDE + format_policy + upload + TEST)
        subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{VULKAN_HEADERS}",
                        str(source), "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)
    print("BCn format and upload batches, barriers, odd mips and layer copies passed.")


if __name__ == "__main__":
    main()
