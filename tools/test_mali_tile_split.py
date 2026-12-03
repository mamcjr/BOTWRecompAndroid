#!/usr/bin/env python3
"""Run the production pass-split function against a simulated render thread."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
EXEC = ROOT / "runtime/nvn/vulkan/exec.c"
COMPAT = ROOT / "runtime/nvn/vulkan/device_compat.h"

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define __ANDROID__ 1
#define LOG(...) ((void)(0 && printf(__VA_ARGS__)))
#define AB(what) ab
static long pass_split_us;
static struct { bool dyn_render; } g_vk;
static bool mali_tile_split, mali_tile_stats;
static bool mali_mrt_pass, mali_pass_feedback;
static struct { unsigned timed_splits, mrt_splits, deferrals; } mali_tiles;
static bool in_pass = true, chunks_off, async_on = true, mali = true, qualcomm;
static int ab, submits;
static uint64_t last_submit_ns = 1, now_ns;
static bool vk_async_on(void) { return async_on; }
static bool vk_driver_is_mali(void) { return mali; }
static bool vk_driver_is_qualcomm(void) { return qualcomm; }
static bool no_chunks_now(void) { return chunks_off; }
static uint64_t SDL_GetTicksNS(void) { return now_ns; }
#define VK_NULL_HANDLE 0
enum { VK_PASS_END_TIMED_SPLIT = 1 };
static void submit_pending(int wait, int signal, int reason) {
    assert(!wait && !signal && reason == VK_PASS_END_TIMED_SPLIT);
    submits++;
}
'''

TEST = r'''
static void check(uint64_t elapsed, int expected_submits, unsigned expected_deferrals) {
    now_ns = last_submit_ns + elapsed;
    submits = 0;
    mali_tiles.deferrals = 0;
    for (int i = 0; i < 32; i++) split_long_pass();
    assert(submits == expected_submits);
    assert(mali_tiles.deferrals == expected_deferrals);
}

int main(void) {
    init_policy();
#ifdef BOTW_MALI_EXPERIMENTAL
    assert(mali_tile_stats && mali_tile_split);
#else
    assert(!mali_tile_stats && !mali_tile_split);
#endif
    assert(pass_split_us == 3000);
    assert(setenv("LARECOMP_MALI_TILE_SPLIT", "1", 1) == 0);
    init_policy();
    assert(mali_tile_stats && mali_tile_split);
    mali_mrt_pass = true;
    check(3000000, 0, 0);
    check(3000001, 0, 1);
    check(5999999, 0, 1);
    check(6000000, 1, 0);
    assert(mali_tiles.timed_splits == 1 && mali_tiles.mrt_splits == 1);

    mali_pass_feedback = true;
    check(3100000, 1, 0);
    mali_pass_feedback = false;
    mali_mrt_pass = false;
    check(3100000, 1, 0);
    mali_mrt_pass = true;

    chunks_off = true;
    check(6100000, 0, 0);
    chunks_off = false;
    async_on = false;
    check(6100000, 0, 0);
    async_on = true;
    ab = 1;
    check(6100000, 0, 0);
    ab = 0;
    in_pass = false;
    check(6100000, 0, 0);
    in_pass = true;

    assert(setenv("LARECOMP_MALI_TILE_SPLIT", "0", 1) == 0);
    init_policy();
    assert(mali_tile_stats && !mali_tile_split);
    check(3100000, 1, 0);
    assert(setenv("LARECOMP_MALI_TILE_SPLIT", "1", 1) == 0);
    assert(setenv("LARECOMP_VK_SPLIT_US", "4000", 1) == 0);
    init_policy();
    assert(!mali_tile_split && pass_split_us == 4000);
    check(3100000, 0, 0);
    check(4100000, 1, 0);
    assert(unsetenv("LARECOMP_VK_SPLIT_US") == 0);

    mali_tile_stats = mali_tile_split = false;
    mali = false;
    qualcomm = true;
    init_policy();
    assert(!mali_tile_stats && !mali_tile_split && pass_split_us == 0);
    check(6100000, 0, 0);
    return 0;
}
'''


def main():
    src = EXEC.read_text()
    compat = COMPAT.read_text()
    parser = compat[compat.index("static inline bool vk_compat_is_digit"):compat.index("static inline bool vk_dyn_render_auto_default")]
    policy = src[src.index('    const char *split_us = getenv("LARECOMP_VK_SPLIT_US");'):src.index("    gcopy_mode = !g_vk.host_import")]
    splitter = src[src.index("static void split_long_pass(void) {"):src.index("static void exec_list(uint64_t handle, int depth) {")]
    compiler = shlex.split(os.getenv("CC", "cc"))
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "test.c"
        binary = Path(tmp) / "test"
        source.write_text(PRELUDE + parser + "\nstatic void init_policy(void) {\n" + policy + "}\n" + splitter + TEST)
        env = {key: value for key, value in os.environ.items() if not key.startswith("LARECOMP_")}
        for flags in ([], ["-DBOTW_MALI_EXPERIMENTAL"]):
            subprocess.run([*compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                            *flags, str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], env=env, check=True)
    print("Mali submission policy passed in normal and experimental builds.")


if __name__ == "__main__":
    main()
