// Texture -> buffer readbacks: the staging layout handed to vkCmdCopyImageToBuffer and the CPU copy into the guest
// buffer. Pure (no Vulkan) so tools/test_copy_layout.c checks it on the device.
#pragma once
#include <stdint.h>
#include <string.h>

// The region is nz slices of `rows` block rows, `row_bytes` each; the guest addresses row y of slice z at
// z * guest_slice + y * guest_row. The staging copy is packed: the guest strides only place the rows, and the bytes
// between and after them belong to the guest (other data, or past the end of its buffer).
typedef struct { uint64_t row, slice, size; } ReadbackLayout;

static inline ReadbackLayout readback_layout(uint64_t row_bytes, uint32_t rows, uint32_t nz, uint64_t guest_row, uint64_t guest_slice) {
    (void)guest_row; (void)guest_slice;
    return (ReadbackLayout){row_bytes, row_bytes * rows, row_bytes * rows * nz};
}

static inline void readback_to_guest(uint8_t *dst, const uint8_t *staging, ReadbackLayout l, uint64_t row_bytes, uint32_t rows,
                                     uint32_t nz, uint64_t guest_row, uint64_t guest_slice) {
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < rows; y++)
            memcpy(dst + z * guest_slice + y * guest_row, staging + z * l.slice + y * l.row, row_bytes);
}

// Texture -> texture copies: the region's z / depth (NVN's zoffset / depth; depth 0: one) name slices of a 3D image or
// layers of an array, after the view's first layer. copy_slice_count: how many of them the side with `avail` (the
// level's depth, or the layers after the view's first) holds from z0 on; copy_slice: where the i-th one is.
typedef struct { uint32_t layer; int32_t z; } CopySlice;

static inline uint32_t copy_slice_count(int32_t z0, int32_t depth, uint32_t avail) {
    if (depth < 0) return 0;
    uint32_t n = depth > 0 ? (uint32_t)depth : 1;
    if (z0 < 0 || (uint32_t)z0 >= avail) return 0;
    return n < avail - (uint32_t)z0 ? n : avail - (uint32_t)z0;
}

static inline CopySlice copy_slice(int is3d, uint32_t base_layer, int32_t z0, uint32_t i) {
    return is3d ? (CopySlice){base_layer, z0 + (int32_t)i} : (CopySlice){base_layer + (uint32_t)z0 + i, 0};
}
