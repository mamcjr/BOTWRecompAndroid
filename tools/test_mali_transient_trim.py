#!/usr/bin/env python3
"""Exercise Mali transient-ring retirement with a mocked Vulkan allocator."""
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
#define __ANDROID__ 1
#define LOG(...) printf(__VA_ARGS__)
#define CHUNK_SIZE (64ull << 20)
#define RING_KEEP 4
typedef int VkBuffer;
typedef int VmaAllocation;
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
static struct { int vma; } g_vk;
static uint32_t g_exec_s;
static uint64_t finished, stat_upload_bytes;
static unsigned destroyed, recycled_before_destruction;
static uint64_t vk_completed_seq(void) { return finished; }
static uint64_t vk_pending_seq(void) { return finished + 1; }
static uint64_t renderer_present_count(void) { return 400; }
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
'''

TEST = r'''
static uint64_t ring_mib(void) {
    uint64_t bytes = 0;
    for (int i = 0; i < nchunks; i++) bytes += chunks[i].size;
    return bytes >> 20;
}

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
    mali_transient_trim = false;
    ring_retire();
    assert(nchunks == 6 && ring_mib() == 640 && !destroyed);
    printf("Baseline, same completed sequence and age: %llu MiB retained\n", (unsigned long long)ring_mib());
    mali_transient_trim = true;
    g_exec_s = 19;
    ring_retire();
    assert(nchunks == 6 && !destroyed);
    g_exec_s = 21;
    ring_retire();
    assert(ring_mib() == 128);
    printf("Opt-in, same completed sequence and age: %llu MiB retained\n", (unsigned long long)ring_mib());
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
    g_exec_s = 50;
    ring_retire();
    assert(nchunks == 2);
}


int main(void) {
    test_ring();
    return 0;
}
'''


def main():
    src = (ROOT / "runtime/nvn/vulkan/exec.c").read_text()
    declarations = src[src.index("#ifdef __ANDROID__", src.index("#define RING_KEEP")):
                       src.index("static int new_chunk(uint64_t size)")]
    operations = src[src.index("static void ring_remove(int i)"):src.index("// GPU -> CPU copies:")]
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "test.c"
        binary = Path(tmp) / "test"
        source.write_text(PRELUDE + declarations + MOCKS + operations + TEST)
        command = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run([*command, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
