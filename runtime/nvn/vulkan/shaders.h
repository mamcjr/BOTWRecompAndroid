// Shader compilation and reflection for the Vulkan backend (shaders.c).
#pragma once
#include <stddef.h>

#include "vk.h"

#ifndef VK_BINDING_INFO_DEFINED
#define VK_BINDING_INFO_DEFINED
typedef struct { uint32_t set, binding; VkDescriptorType type; } VkBindingInfo;
#endif

void vk_shaders_init(void);
void vk_shader_cache_ensure_dirs(void);
uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords);  // malloc'd, NULL on error
uint32_t *vk_glsl_to_spirv_ex(const char *src, int stage, const char *name, size_t *nwords, uint64_t *out_hash);
/* Dedicated per-worker shaderc compiler + options for multi-core startup precompilation. */
void *vk_shaderc_worker_create(void **out_opts);
void vk_shaderc_worker_destroy(void *comp, void *opts);
uint32_t *vk_glsl_to_spirv_worker(void *comp, void *opts, const char *src, int stage, const char *name,
                                  size_t *nwords, uint64_t *out_hash);
uint32_t *vk_spirv_load_cached(uint64_t h, size_t *nwords);
bool vk_spirv_has_cached(uint64_t h);
VkShaderModule vk_module(const uint32_t *spv, size_t nwords);
// Descriptor bindings declared by a SPIR-V module.
int vk_reflect(const uint32_t *spv, size_t nwords, VkBindingInfo *out, int max);
VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages);
