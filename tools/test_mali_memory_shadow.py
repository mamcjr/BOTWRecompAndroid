#!/usr/bin/env python3
"""Exercise Mali's transient retirement, shadow and texture policies on the host."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime/settings.h"
#define __ANDROID__ 1
#define LOG(...) ((void)(0 && printf(__VA_ARGS__)))
#define CHUNK_SIZE (64ull << 20)
#define RING_KEEP 4
typedef int VkBuffer;
typedef int VmaAllocation;
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
static struct { int vma; } g_vk;
static uint32_t g_exec_s;
static uint64_t finished, stat_upload_bytes;
static bool native_mali;
static bool mali_transient_trim = true;
static unsigned destroyed, recycled_before_destruction;
static uint64_t vk_completed_seq(void) { return finished; }
static uint64_t vk_pending_seq(void) { return finished + 1; }
static uint64_t renderer_present_count(void) { return 400; }
static bool vk_driver_is_mali(void) { return native_mali; }
static void gcopy_retire(uint64_t done) {
    assert(done == finished);
    recycled_before_destruction++;
}
static void vmaDestroyBuffer(int allocator, VkBuffer buffer, VmaAllocation mem) {
    (void)allocator; (void)mem;
    assert(recycled_before_destruction > 0);
    assert(!(destroyed & (1u << buffer)));
    destroyed |= 1u << buffer;
}
'''

MOCKS = r'''
static Chunk slots[8];
static int new_chunk(uint64_t size) {
    (void)size;
    assert(0 && "expected reuse");
    return 0;
}
typedef struct { uint32_t target, format, width, height, depth, levels, samples; } NvnTexture;
typedef struct { uint16_t min_layer, num_layers, format; uint8_t setmask, base_level; } NvnTextureView;
typedef struct { NvnTexture *depth; NvnTextureView dview; uint8_t has_dview; int ncolor; } RtState;
'''

TEST = r'''
static void test_ring(void) {
    static uint8_t scratch[4096];
    chunks = slots;
    for (int i = 0; i < 6; i++) {
        slots[i] = (Chunk){.buf = i, .size = CHUNK_SIZE, .seq = 4, .used_s = 10, .ptr = scratch};
    }
    nchunks = 6;
    active = 0;
    slots[0].size *= 3;
    slots[1].seq = 7;       // in flight, even though old
    slots[2].used_s = 18;   // recently used
    slots[3].size *= 2;
    slots[5].size *= 2;
    finished = 6;
    g_exec_s = 21;
    ring_retire();
    assert(destroyed == ((1u << 0) | (1u << 3) | (1u << 4) | (1u << 5)));
    assert(nchunks == 2 && active == -1 && recycled_before_destruction == 1);

    // Reused at a fresh timestamp, with a new pending sequence.
    VkSpan reuse = vk_transient(16, 16);
    assert(reuse.buf == 2 && chunks[active].used_s == 21 && chunks[active].seq == 7);
    g_exec_s = 22;
    reuse = vk_transient(16, 16);
    assert(reuse.buf == 2 && reuse.off == 16 && chunks[active].used_s == 22);
    finished = 7;
    g_exec_s = 33;
    ring_retire();
    assert(nchunks == 2 && recycled_before_destruction == 2);  // keep two regular buffers

    // Prefer a regular chunk over the first free oversized chunk.
    slots[0] = (Chunk){.buf = 6, .size = 2 * CHUNK_SIZE, .seq = 7, .ptr = scratch};
    slots[1] = (Chunk){.buf = 7, .size = CHUNK_SIZE, .seq = 7, .ptr = scratch};
    active = -1;
    assert(vk_transient(16, 16).buf == 7);
    active = -1;
    mali_transient_trim = false;
    assert(vk_transient(16, 16).buf == 6);
}

static void test_sun(void) {
    NvnTexture depth = {.target = 4, .format = 0x32, .width = 896, .height = 896,
                        .depth = 3, .levels = 1, .samples = 1};
    RtState pass = {.depth = &depth, .has_dview = 1, .dview = {.setmask = 3, .min_layer = 2, .num_layers = 1}};
    assert(mali_far_sun_cascade(&pass));
    pass.dview.min_layer = 1;
    assert(!mali_far_sun_cascade(&pass));
    pass.dview.min_layer = 2;
    pass.dview.setmask &= ~2;
    assert(!mali_far_sun_cascade(&pass));
    pass.dview.setmask |= 2;
    pass.dview.base_level = 1;
    assert(!mali_far_sun_cascade(&pass));
    pass.dview.base_level = 0;
    pass.ncolor = 1;
    assert(!mali_far_sun_cascade(&pass));
    pass.ncolor = 0;
    depth.samples = 4;
    assert(!mali_far_sun_cascade(&pass));
    depth.samples = 1;
    depth.width = 1024;
    assert(!mali_far_sun_cascade(&pass));
    depth.width = 896;
    depth.target = 2;
    assert(!mali_far_sun_cascade(&pass));
}

int main(int argc, char **argv) {
    assert(argc == 3);
    native_mali = atoi(argv[1]) != 0;
    bool mips = atoi(argv[2]) != 0;
    assert(mali_low_scale_mips(1, 0x41, RES_Q50) == mips);
    assert(mali_low_scale_mips(1, 0x4E, RES_Q25) == mips);
    assert(!mali_low_scale_mips(1, 0x41, RES_Q75));
    assert(!mali_low_scale_mips(1, 0x41, RES_DYNAMIC));
    assert(!mali_low_scale_mips(1, 0x49, RES_Q50));
    assert(!mali_low_scale_mips(1, 0x4B, RES_Q50));
    assert(!mali_low_scale_mips(1, 0x4F, RES_Q50));
    assert(!mali_low_scale_mips(4, 0x41, RES_Q50));
    test_ring();
    test_sun();
    return 0;
}
'''


def main():
    vulkan = (ROOT / "runtime/nvn/vulkan/exec.c").read_text()
    chunks = vulkan[vulkan.index("typedef struct {", vulkan.index("#define RING_KEEP")):vulkan.index("static int new_chunk")]
    retire = vulkan[vulkan.index("static void ring_remove"):vulkan.index("// GPU -> CPU copies:")]
    shadow = vulkan[vulkan.index("static bool mali_far_sun_cascade"):vulkan.index("#endif", vulkan.index("static bool mali_far_sun_cascade"))]
    textures = (ROOT / "runtime/nvn/vulkan/textures.c").read_text()
    mips = textures[textures.index("static bool mali_low_scale_mips"):textures.index("static void create_image")]
    mips = mips[:mips.rindex("#endif")]
    compat = (ROOT / "runtime/nvn/vulkan/device_compat.h").read_text()
    parse = compat[compat.index("static inline bool vk_compat_is_digit"):compat.index("static inline int vk_arm_driver_major")]
    parse = parse[:parse.index("static inline bool vk_compat_is_alnum")]
    parse += compat[compat.index("static inline const char *vk_compat_skip_ws"):compat.index("static inline bool vk_dyn_render_auto_default")]
    with tempfile.TemporaryDirectory() as tmp:
        source, program = Path(tmp) / "test.c", Path(tmp) / "test"
        source.write_text(PRELUDE + chunks + MOCKS + retire + shadow + parse + mips + TEST)
        compiler = shlex.split(os.environ.get("CC", "cc"))
        for experimental in (False, True):
            flags = ["-DBOTW_MALI_EXPERIMENTAL"] if experimental else []
            subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", *flags, "-I", str(ROOT),
                            str(source), "-o", str(program)], check=True)
            env = os.environ.copy()
            env.pop("LARECOMP_MALI_LOW_SCALE_MIPS", None)
            subprocess.run([str(program), "1", str(int(experimental))], check=True, env=env)
            for override, mali, expected in (("0", "1", "0"), ("1", "1", "1"), ("1", "0", "0")):
                env["LARECOMP_MALI_LOW_SCALE_MIPS"] = override
                subprocess.run([str(program), mali, expected], check=True, env=env)
    print("Mali transient retirement, far sun-cascade matching and low-scale mip policy passed.")


if __name__ == "__main__":
    main()
