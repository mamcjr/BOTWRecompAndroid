// CPU fallback regression tests link textures.c without the experimental GPU path.
#ifdef __ANDROID__
VkFormat vk_bc_astc_v3_format(VkFormat bc, const VkImageCreateInfo *image) {
    (void)bc; (void)image;
    return VK_FORMAT_UNDEFINED;
}

void vk_bc_astc_v3_upload(VkCommandBuffer cb, VkImage image, VkFormat bc, const uint8_t *blocks,
                          VkBufferImageCopy region) {
    (void)cb; (void)image; (void)bc; (void)blocks; (void)region;
    abort();
}
#endif
