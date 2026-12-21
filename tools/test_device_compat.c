// Host-side regression checks for the Vulkan compatibility decisions used by Android startup.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "device_compat.h"

static void put32(uint8_t *p, uint32_t v) {
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);
}

int main(void) {
    VkPhysicalDeviceProperties gpu = {0};
    gpu.vendorID = 0x5143; gpu.deviceID = 0x710;
    for (unsigned i=0;i<VK_UUID_SIZE;i++) gpu.pipelineCacheUUID[i]=(uint8_t)(i*7+3);
    uint8_t cache[64] = {0};
    put32(cache,32); put32(cache+4,VK_PIPELINE_CACHE_HEADER_VERSION_ONE);
    put32(cache+8,gpu.vendorID); put32(cache+12,gpu.deviceID);
    memcpy(cache+16,gpu.pipelineCacheUUID,VK_UUID_SIZE);
    assert(vk_backend_cache_compatible(cache,sizeof cache,&gpu));
    assert(vk_backend_cache_compatible(cache,32,&gpu));
    assert(vk_backend_cache_compatible(cache,VK_BACKEND_PIPELINE_CACHE_MAX,&gpu));
    assert(!vk_backend_cache_compatible(NULL,sizeof cache,&gpu));
    assert(!vk_backend_cache_compatible(cache,sizeof cache,NULL));
    assert(!vk_backend_cache_compatible(cache,31,&gpu));
    assert(!vk_backend_cache_compatible(cache,VK_BACKEND_PIPELINE_CACHE_MAX+1u,&gpu));
    put32(cache,31); assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); put32(cache,32);
    put32(cache+4,0); assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); put32(cache+4,VK_PIPELINE_CACHE_HEADER_VERSION_ONE);
    cache[12]^=1; assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); cache[12]^=1;
    cache[8]^=1; assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); cache[8]^=1;
    cache[16]^=1; assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); cache[16]^=1;
    cache[31]^=1; assert(!vk_backend_cache_compatible(cache,sizeof cache,&gpu)); cache[31]^=1;

    assert(vk_backend_composite_alpha(VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR|VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)==VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
    assert(vk_backend_composite_alpha(VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)==VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
    assert(vk_backend_composite_alpha(VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR)==VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
    assert(vk_backend_composite_alpha(VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR)==VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR);
    assert(vk_backend_composite_alpha(0)==0);

    assert(vk_backend_swapchain_usage(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)==VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    assert(vk_backend_swapchain_usage(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT)==(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
    assert(vk_backend_swapchain_usage(VK_IMAGE_USAGE_TRANSFER_SRC_BIT)==0);

    VkQueueFamilyProperties q={.queueFlags=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT,.queueCount=1};
    assert(vk_backend_queue_supported(&q,VK_SUCCESS,VK_TRUE));
    assert(!vk_backend_queue_supported(NULL,VK_SUCCESS,VK_TRUE));
    assert(!vk_backend_queue_supported(&q,VK_ERROR_SURFACE_LOST_KHR,VK_TRUE));
    assert(!vk_backend_queue_supported(&q,VK_SUCCESS,VK_FALSE));
    q.queueCount=0; assert(!vk_backend_queue_supported(&q,VK_SUCCESS,VK_TRUE));
    q.queueCount=1; q.queueFlags=VK_QUEUE_GRAPHICS_BIT; assert(!vk_backend_queue_supported(&q,VK_SUCCESS,VK_TRUE));

    VkPhysicalDeviceCustomBorderColorFeaturesEXT border={0};
    assert(!vk_backend_border_supported(NULL));
    assert(!vk_backend_border_supported(&border));
    border.customBorderColors=VK_TRUE; assert(!vk_backend_border_supported(&border));
    border.customBorderColorWithoutFormat=VK_TRUE; assert(vk_backend_border_supported(&border));

    VkPhysicalDeviceVulkan11Features v11={0};
    VkPhysicalDeviceVulkan12Features v12={.timelineSemaphore=VK_TRUE,.samplerMirrorClampToEdge=VK_TRUE};
    VkPhysicalDeviceVulkan13Features v13={.maintenance4=VK_TRUE};
    assert(vk_missing_backend_feature(&v11,&v12,&v13)==NULL);
    assert(!strcmp(vk_missing_backend_feature(&v11,NULL,&v13),"feature query unavailable"));
    assert(!strcmp(vk_missing_backend_feature(&v11,&v12,NULL),"feature query unavailable"));
    v12.timelineSemaphore=VK_FALSE; assert(!strcmp(vk_missing_backend_feature(&v11,&v12,&v13),"timelineSemaphore"));
    v12.timelineSemaphore=VK_TRUE; v12.samplerMirrorClampToEdge=VK_FALSE;
    assert(!strcmp(vk_missing_backend_feature(&v11,&v12,&v13),"samplerMirrorClampToEdge"));
    v12.samplerMirrorClampToEdge=VK_TRUE; v13.maintenance4=VK_FALSE;
    assert(!strcmp(vk_missing_backend_feature(&v11,&v12,&v13),"maintenance4"));

    bool value=true;
    assert(vk_compat_parse_env_bool("  +0  ",&value) && !value);
    assert(vk_compat_parse_env_bool("-2",&value) && value);
    assert(!vk_compat_parse_env_bool("1x",&value));
    assert(!vk_compat_parse_env_bool("",&value));
    assert(!vk_compat_parse_env_bool(NULL,&value));
    assert(vk_arm_driver_major("v1.r49p1-01rel0")==49);
    assert(vk_arm_driver_major("r38p1")==38);
    assert(vk_arm_driver_major("driver49p1")==-1);
    assert(vk_arm_driver_major(NULL)==-1);
    assert(vk_backend_adreno_number("Adreno (TM) 710")==710);
    assert(vk_backend_adreno_number("Adreno830v2")==830);
    assert(vk_backend_adreno_number("Qualcomm Adreno 710")==710);
    assert(vk_backend_adreno_number("Adreno GPU 710 driver v5.2")==0);
    assert(vk_backend_adreno_number("Adreno (TM) driver v7.1")==0);
    assert(vk_backend_adreno_number("Adreno 999999999999999999999999")==INT_MAX);
    assert(vk_backend_adreno_number("Mali-G610")==0);
    assert(vk_backend_turnip_heap_ram_guard("Adreno (TM) 710",7500));
    assert(vk_backend_turnip_heap_ram_guard("Adreno 640",7400));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno (TM) 710",10000));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno (TM) 830",7500));
    assert(!vk_backend_turnip_heap_ram_guard("Mali-G610",7400));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno 710",0));
    // Guard boundaries: Adreno 6xx/7xx only, and Android's reported RAM must be below 9 GiB.
    assert(!vk_backend_turnip_heap_ram_guard("Adreno 599",8192));
    assert(vk_backend_turnip_heap_ram_guard("Adreno 600",8192));
    assert(vk_backend_turnip_heap_ram_guard("Adreno 799",8192));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno 800",8192));
    assert(vk_backend_turnip_heap_ram_guard("Adreno 710",9215));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno 710",9216));
    assert(!vk_backend_turnip_heap_ram_guard("Adreno 710",-1));

    const char *why=NULL;
    assert(!vk_dyn_render_want(true,VK_DRIVER_ID_ARM_PROPRIETARY,"v1.r49p1",true,NULL,-1,&why));
    assert(!strcmp(why,"Mali r49+ default"));
    assert(vk_dyn_render_want(true,VK_DRIVER_ID_ARM_PROPRIETARY,"v1.r48p1",true,NULL,-1,&why));
    assert(vk_dyn_render_want(true,VK_DRIVER_ID_ARM_PROPRIETARY,"v1.r49p1",true,"0",-1,&why));
    assert(!vk_dyn_render_want(true,VK_DRIVER_ID_ARM_PROPRIETARY,"v1.r48p1",true,"1",-1,&why));
    assert(!vk_dyn_render_want(false,0,NULL,false,NULL,1,&why));

    puts("Vulkan compatibility checks PASS");
    return 0;
}
