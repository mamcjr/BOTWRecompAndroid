// Portable IEEE Castagnoli CRC32C (0x82F63B78) for disk-persisted cache packs and manifests.
// Uses ARM64 hardware CRC32C intrinsics when compiled with __ARM_FEATURE_CRC32 and a
// bit-identical scalar table fallback elsewhere so on-disk checksums stay portable.
#ifndef VK_PACK_CRC32C_H
#define VK_PACK_CRC32C_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(__ARM_FEATURE_CRC32) && !defined(LARECOMP_FORCE_SCALAR_CRC32C)
#include <arm_acle.h>
#define VK_PACK_CRC32C_HW 1
#else
#define VK_PACK_CRC32C_HW 0
#endif

static inline uint32_t vk_pack_crc32c_scalar_update(uint32_t crc, const void *data, size_t len) {
    static uint32_t tbl[256];
    static _Atomic int ready = 0;
    if (!atomic_load_explicit(&ready, memory_order_acquire)) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            tbl[i] = c;
        }
        atomic_store_explicit(&ready, 1, memory_order_release);
    }
    const uint8_t *p = (const uint8_t *)data;
    while (len--) crc = tbl[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return crc;
}

static inline uint32_t vk_pack_crc32c_update(uint32_t crc, const void *data, size_t len) {
#if VK_PACK_CRC32C_HW
    const uint8_t *p = (const uint8_t *)data;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        crc = __crc32cd(crc, w);
        p += 8;
        len -= 8;
    }
    if (len >= 4) {
        uint32_t w;
        memcpy(&w, p, 4);
        crc = __crc32cw(crc, w);
        p += 4;
        len -= 4;
    }
    if (len >= 2) {
        uint16_t w;
        memcpy(&w, p, 2);
        crc = __crc32ch(crc, w);
        p += 2;
        len -= 2;
    }
    if (len) crc = __crc32cb(crc, *p);
    return crc;
#else
    return vk_pack_crc32c_scalar_update(crc, data, len);
#endif
}

static inline uint32_t vk_pack_crc32c(const void *data, size_t len) {
    return ~vk_pack_crc32c_update(~0u, data, len);
}

static inline uint32_t vk_pack_crc32c_scalar(const void *data, size_t len) {
    return ~vk_pack_crc32c_scalar_update(~0u, data, len);
}

#endif
