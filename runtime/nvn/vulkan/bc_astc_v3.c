// Direct upload path for the BC decoders and ASTC 4x4 encoder from Leegao's bcn_layer shader-v3 (MIT).
#ifdef __ANDROID__
#include "bc_astc_v3.h"
#include "bc_astc_spirv.inc"
#include "device_compat.h"

#include <stdlib.h>

enum { BC = 0, RGBA = 1, ASTC = 2 };
static const uint32_t batch_bytes[] = {BC_ASTC_BATCH_BLOCKS * 16, BC_ASTC_BATCH_BLOCKS * 64, BC_ASTC_BATCH_BLOCKS * 16};
static VkDeviceSize offsets[3];
static VkBuffer scratch;
static VmaAllocation scratch_memory;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool set_pool;
static VkDescriptorSet sets[2];  // decode: RGBA out, BC in. Encode: RGBA in, ASTC out.
static VkPipelineLayout layout;
static VkPipeline s3tc, bc7, encoder;
static bool ready;

static VkResult make_pipeline(const uint32_t *words, size_t size, VkPipeline *out) {
    VkShaderModule module;
    VkShaderModuleCreateInfo shader = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = size, .pCode = words};
    VkResult r = vkCreateShaderModule(g_vk.dev, &shader, NULL, &module);
    if (r != VK_SUCCESS) return r;
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main"},
        .layout = layout};
    r = vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &info, NULL, out);
    vkDestroyShaderModule(g_vk.dev, module, NULL);
    return r;
}

static VkResult prepare(void) {
    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 2, .pBindings = bindings};
    VkResult r = vkCreateDescriptorSetLayout(g_vk.dev, &set, NULL, &set_layout);
    if (r != VK_SUCCESS) return r;

    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 9 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pipeline = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    r = vkCreatePipelineLayout(g_vk.dev, &pipeline, NULL, &layout);
    if (r != VK_SUCCESS) return r;

    r = make_pipeline(bc_astc_s3tc_spv, sizeof bc_astc_s3tc_spv, &s3tc);
    if (r != VK_SUCCESS) return r;
    r = make_pipeline(bc_astc_bc7_spv, sizeof bc_astc_bc7_spv, &bc7);
    if (r != VK_SUCCESS) return r;
    r = make_pipeline(bc_astc_astc_encoder_spv, sizeof bc_astc_astc_encoder_spv, &encoder);
    if (r != VK_SUCCESS) return r;

    VkDeviceSize mask = g_vk.props.limits.minStorageBufferOffsetAlignment - 1;
    offsets[RGBA] = (batch_bytes[BC] + mask) & ~mask;
    offsets[ASTC] = (offsets[RGBA] + batch_bytes[RGBA] + mask) & ~mask;
    VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = offsets[ASTC] + batch_bytes[ASTC], .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo allocate = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    r = vmaCreateBuffer(g_vk.vma, &buffer, &allocate, &scratch, &scratch_memory, NULL);
    if (r != VK_SUCCESS) return r;

    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
    VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &pool_size};
    r = vkCreateDescriptorPool(g_vk.dev, &pool, NULL, &set_pool);
    if (r != VK_SUCCESS) return r;

    VkDescriptorSetLayout layouts[] = {set_layout, set_layout};
    VkDescriptorSetAllocateInfo alloc_sets = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = set_pool, .descriptorSetCount = 2, .pSetLayouts = layouts};
    r = vkAllocateDescriptorSets(g_vk.dev, &alloc_sets, sets);
    if (r != VK_SUCCESS) return r;

    VkDescriptorBufferInfo regions[] = {
        {scratch, offsets[BC], batch_bytes[BC]}, {scratch, offsets[RGBA], batch_bytes[RGBA]},
        {scratch, offsets[ASTC], batch_bytes[ASTC]},
    };
    VkWriteDescriptorSet writes[] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0], .dstBinding = 0,
         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &regions[RGBA]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0], .dstBinding = 1,
         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &regions[BC]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[1], .dstBinding = 0,
         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &regions[RGBA]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[1], .dstBinding = 1,
         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &regions[ASTC]},
    };
    vkUpdateDescriptorSets(g_vk.dev, 4, writes, 0, NULL);
    return VK_SUCCESS;
}

static bool needs_transcode(void) {
    if (getenv("LARECOMP_NO_BC")) return true;
    const VkFormat source_formats[] = {VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK,
        VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK};
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    for (unsigned i = 0; i < sizeof source_formats / sizeof *source_formats; i++) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, source_formats[i], &props);
        if ((props.optimalTilingFeatures & need) != need) return true;
    }
    return false;
}

void vk_bc_astc_v3_init(void) {
    bool on = false;
#ifdef BOTW_MALI_EXPERIMENTAL
    on = true;
#endif
    vk_compat_parse_env_bool(getenv("LARECOMP_BCN_ASTC_V3"), &on);
    if (!on || !needs_transcode()) return;
    if (!g_vk.bc_astc_v3_features || g_vk.props.limits.maxStorageBufferRange < batch_bytes[RGBA]) {
        LOG("[bcn-astc-v3] CPU fallback: need ASTC LDR, Vulkan 1.2, shaderFloat16, shaderInt8 and a 256 KiB storage range\n");
        return;
    }
    VkResult r = prepare();
    ready = r == VK_SUCCESS;
    if (ready) {
        LOG("[bcn-astc-v3] enabled for sampled BC2/BC3/BC7 textures on GPUs without their native formats\n");
        return;
    }

    if (set_pool) vkDestroyDescriptorPool(g_vk.dev, set_pool, NULL);
    if (scratch) vmaDestroyBuffer(g_vk.vma, scratch, scratch_memory);
    if (encoder) vkDestroyPipeline(g_vk.dev, encoder, NULL);
    if (bc7) vkDestroyPipeline(g_vk.dev, bc7, NULL);
    if (s3tc) vkDestroyPipeline(g_vk.dev, s3tc, NULL);
    if (layout) vkDestroyPipelineLayout(g_vk.dev, layout, NULL);
    if (set_layout) vkDestroyDescriptorSetLayout(g_vk.dev, set_layout, NULL);
    LOG("[bcn-astc-v3] CPU fallback: Vulkan initialization failed (%d)\n", r);
}

VkFormat vk_bc_astc_v3_format(VkFormat bc, const VkImageCreateInfo *image) {
    VkFormat f = vk_bc_astc_v3_color_format(bc);
    if (!ready || !f || image->imageType != VK_IMAGE_TYPE_2D ||
        image->samples != VK_SAMPLE_COUNT_1_BIT || image->extent.width > 4 * BC_ASTC_BATCH_BLOCKS)
        return VK_FORMAT_UNDEFINED;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &props);
    if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        return VK_FORMAT_UNDEFINED;
    VkImageFormatProperties supported;
    VkResult r = vkGetPhysicalDeviceImageFormatProperties(g_vk.phys, f, image->imageType, image->tiling,
            image->usage & ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, image->flags, &supported);
    if (r != VK_SUCCESS || supported.maxExtent.width < image->extent.width ||
        supported.maxExtent.height < image->extent.height || supported.maxMipLevels < image->mipLevels ||
        supported.maxArrayLayers < image->arrayLayers || !(supported.sampleCounts & image->samples))
        return VK_FORMAT_UNDEFINED;
    return f;
}

static void buffer_barrier(VkCommandBuffer cb, VkDeviceSize offset, VkDeviceSize size,
                           VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                           VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkBufferMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = src_stage, .srcAccessMask = src_access, .dstStageMask = dst_stage, .dstAccessMask = dst_access,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = scratch, .offset = offset, .size = size};
    VkDependencyInfo dependency = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                   .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &dependency);
}

void vk_bc_astc_v3_upload(VkCommandBuffer cb, VkImage image, VkFormat bc, const uint8_t *blocks,
                          VkBufferImageCopy region) {
    const uint32_t width = region.imageExtent.width, height = region.imageExtent.height;
    const uint32_t wb = region.bufferRowLength / 4, hb = (height + 3) / 4;
    const uint32_t rows_per_batch = BC_ASTC_BATCH_BLOCKS / wb;
    const VkPipelineStageFlags2 compute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    const VkPipelineStageFlags2 transfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    const VkPipeline pipeline = bc == VK_FORMAT_BC7_UNORM_BLOCK || bc == VK_FORMAT_BC7_SRGB_BLOCK ? bc7 : s3tc;
    static unsigned logged;
    if (logged < 6) {
        logged++;
        LOG("[bcn-astc-v3] upload format=%d extent=%ux%u mip=%u layer=%u batches=%u\n", bc, width, height,
            region.imageSubresource.mipLevel, region.imageSubresource.baseArrayLayer, (hb + rows_per_batch - 1) / rows_per_batch);
    }
    for (uint32_t y = 0; y < hb; y += rows_per_batch) {
        const uint32_t rows = rows_per_batch < hb - y ? rows_per_batch : hb - y;
        const uint32_t n = wb * rows;
        // The same device-local scratch is reused in queue execution order, across both command buffers.
        buffer_barrier(cb, 0, VK_WHOLE_SIZE, compute | transfer,
                       VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       compute | transfer, VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdUpdateBuffer(cb, scratch, offsets[BC], n * 16, blocks + (size_t)y * wb * 16);
        buffer_barrier(cb, offsets[BC], n * 16, transfer, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       compute, VK_ACCESS_2_SHADER_READ_BIT);

        const uint32_t decode[9] = {bc, wb * 4, rows * 4, 1, 0, 0, 0, 0, 0};
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &sets[0], 0, NULL);
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof decode, decode);
        vkCmdDispatch(cb, (wb + 1) / 2, (rows + 1) / 2, 1);

        buffer_barrier(cb, offsets[RGBA], n * 64, compute, VK_ACCESS_2_SHADER_WRITE_BIT,
                       compute, VK_ACCESS_2_SHADER_READ_BIT);
        const uint32_t encode[3] = {wb * 4, rows * 4, 0};  // padded extent for the shader's 4x4 blocks
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, encoder);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &sets[1], 0, NULL);
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof encode, encode);
        vkCmdDispatch(cb, (wb + 7) / 8, (rows + 7) / 8, 1);

        buffer_barrier(cb, offsets[ASTC], n * 16, compute, VK_ACCESS_2_SHADER_WRITE_BIT,
                       transfer, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy dst = region;
        dst.bufferOffset = offsets[ASTC];
        dst.bufferImageHeight = 0;
        dst.imageOffset.y += y * 4;
        dst.imageExtent.height = rows * 4 < height - y * 4 ? rows * 4 : height - y * 4;
        vkCmdCopyBufferToImage(cb, scratch, image, VK_IMAGE_LAYOUT_GENERAL, 1, &dst);
    }
}
#endif
