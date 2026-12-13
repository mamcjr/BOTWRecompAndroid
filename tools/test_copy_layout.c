// Texture -> buffer readback layout (runtime/nvn/vulkan/copy_layout.h): the guest gets the region's bytes at its
// row / image strides, and no byte outside the region changes.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/nvn/vulkan/copy_layout.h"

static int failures;

// What vkCmdCopyImageToBuffer writes for bufferRowLength = row / bpb texels, bufferImageHeight = slice / row rows.
static void gpu_write(uint8_t *staging, ReadbackLayout l, uint64_t row_bytes, uint32_t rows, uint32_t nz) {
    uint64_t slice = l.slice / l.row * l.row;
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < rows; y++) {
            uint64_t off = z * slice + y * l.row;
            if (off + row_bytes > l.size) { printf("  staging overflow at %llu\n", (unsigned long long)off); failures++; return; }
            for (uint64_t x = 0; x < row_bytes; x++) staging[off + x] = (uint8_t)(1 + z * 64 + y * 16 + x);
        }
}

static void check(const char *name, uint64_t row_bytes, uint32_t rows, uint32_t nz, uint64_t guest_row, uint64_t guest_slice) {
    enum { DST = 1024, CANARY = 0xA5 };
    uint8_t dst[DST], *staging;
    memset(dst, CANARY, sizeof dst);
    ReadbackLayout l = readback_layout(row_bytes, rows, nz, guest_row, guest_slice);
    staging = calloc(1, l.size + 64);
    int bad = 0;
    gpu_write(staging, l, row_bytes, rows, nz);
    readback_to_guest(dst, staging, l, row_bytes, rows, nz, guest_row, guest_slice);
    for (uint64_t i = 0; i < DST; i++) {
        uint64_t z = i / guest_slice, in_slice = i % guest_slice, y = in_slice / guest_row, x = in_slice % guest_row;
        bool inside = z < nz && y < rows && x < row_bytes && in_slice < (uint64_t)rows * guest_row;
        uint8_t want = inside ? (uint8_t)(1 + z * 64 + y * 16 + x) : CANARY;
        if (dst[i] != want) {
            if (bad++ < 4) printf("  %s: byte %llu is %#x, want %#x\n", name, (unsigned long long)i, dst[i], want);
        }
    }
    printf("%s %s (%d wrong bytes)\n", bad ? "FAIL" : "ok  ", name, bad);
    failures += bad != 0;
    free(staging);
}

// A copy between two images of `n` slices (3D) or layers (arrays), each one constant; the region's z / depth as the
// guest gives it. want: the destination's slices afterwards.
static void check_slices(const char *name, int s3, uint32_t sly, int32_t sz, int d3, uint32_t dly, int32_t dz, int32_t depth,
                         uint32_t n, const int *want) {
    int src[8], dst[8];
    for (uint32_t k = 0; k < n; k++) src[k] = 10 + (int)k, dst[k] = 20 + (int)k;
    uint32_t ns = copy_slice_count(sz, depth, s3 ? n : n - sly), nd = copy_slice_count(dz, depth, d3 ? n : n - dly);
    uint32_t nz = ns < nd ? ns : nd;
    for (uint32_t i = 0; i < nz; i++) {
        CopySlice a = copy_slice(s3, sly, sz, i), b = copy_slice(d3, dly, dz, i);
        dst[d3 ? (uint32_t)b.z : b.layer] = src[s3 ? (uint32_t)a.z : a.layer];
    }
    int bad = 0;
    for (uint32_t k = 0; k < n; k++) bad += dst[k] != want[k];
    printf("%s %s: %d %d %d %d\n", bad ? "FAIL" : "ok  ", name, dst[0], dst[1], dst[2], dst[3]);
    failures += bad != 0;
}

int main(void) {
    check("RGBA8 2x2, row pitch 64", 8, 2, 1, 64, 128);
    check("RGBA8 2x2, row pitch 64, image stride 200, one slice", 8, 2, 1, 64, 200);
    check("RGBA8 2x2x3, row pitch 64, image stride 200", 8, 2, 3, 64, 200);
    check("RGBA8 2x2x2, packed", 8, 2, 2, 8, 16);
    check("BC4 32x32 (8 block rows of 64 bytes), packed", 64, 8, 1, 64, 512);
    check_slices("3D 4x4x4, z 2 -> z 1, depth 2", 1, 0, 2, 1, 0, 1, 2, 4, (const int[]){20, 12, 13, 23});
    check_slices("2D array, view layer 1, z 1 -> z 0, depth 2", 0, 1, 1, 0, 1, 0, 2, 4, (const int[]){20, 12, 13, 23});
    check_slices("3D, depth 3 from z 2: clamped to 2", 1, 0, 2, 1, 0, 0, 3, 4, (const int[]){12, 13, 22, 23});
    check_slices("3D -> 2D array, z 0, depth 4", 1, 0, 0, 0, 0, 0, 4, 4, (const int[]){10, 11, 12, 13});
    check_slices("depth 0: one slice", 1, 0, 3, 1, 0, 3, 0, 4, (const int[]){20, 21, 22, 13});
    if (copy_slice_count(-1, 2, 4) != 0 || copy_slice_count(4, 2, 4) != 0 || copy_slice_count(0, -1, 4) != 0) {
        printf("FAIL copy_slice_count negative/OOB guard\n");
        failures++;
    } else {
        printf("ok   copy_slice_count negative/OOB guard\n");
    }
    if (failures) { printf("test_copy_layout: %d case(s) failed\n", failures); return 1; }
    printf("test_copy_layout: all passed\n");
    return 0;
}
