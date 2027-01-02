#!/usr/bin/env python3
"""Exercise the production tile-split policy with a simulated render clock."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
EXEC = ROOT / "runtime/nvn/vulkan/exec.c"
COMPAT = ROOT / "runtime/nvn/vulkan/device_compat.h"
RPOPT = ROOT / "runtime/nvn/vulkan/mali_rp_opt.h"

PRELUDE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define __ANDROID__ 1
#define LOG(...) ((void)(0 && printf(__VA_ARGS__)))
#define AB(what) ab
static struct { bool dyn_render; bool mali_rp_merge_opt; } g_vk;
static uint32_t g_mali_pass_draws;
static bool mali_tile_stats, mali_tile_split;
static bool mali_mrt_pass, mali_pass_feedback;
static struct { _Atomic unsigned timed_splits, mrt_splits, deferrals; } mali_tiles;
static bool in_pass = true, chunks_off, async_on = true;
static bool mali, qualcomm;
static int ab, submits;
static uint64_t last_submit_ns = 1, now_ns;
static bool vk_async_on(void) { return async_on; }
static bool vk_driver_is_mali(void) { return mali; }
static bool vk_driver_is_qualcomm(void) { return qualcomm; }
static bool no_chunks_now(void) { return chunks_off; }
static uint64_t SDL_GetTicksNS(void) { return now_ns; }
static void renderer_submit(void) { submits++; }
enum GpSplit { GP_LONG_PASS };
static void submit_profiled_split(enum GpSplit reason) { (void)reason; renderer_submit(); }
"""

TEST = r"""
static void check(uint64_t elapsed, int expected_submits, unsigned expected_deferrals) {
    now_ns = last_submit_ns + elapsed;
    submits = 0;
    mali_tiles.deferrals = 0;
    for (int i = 0; i < 32; i++) split_long_pass();
    assert(submits == expected_submits);
    assert(mali_tiles.deferrals == expected_deferrals);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *scenario = argv[1];
    qualcomm = strcmp(scenario, "qualcomm") == 0;
    mali = !qualcomm;
    async_on = strcmp(scenario, "sync") != 0;
    init_mali_tile_split();
    mali_mrt_pass = true;

    if (!strcmp(scenario, "defer")) {
        assert(mali_tile_stats && mali_tile_split);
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
        last_submit_ns = 0;
        check(6100000, 0, 0);
    } else if (!strcmp(scenario, "explicit")) {
        assert(mali_tile_stats && !mali_tile_split);
        check(3100000, 0, 0);
        check(4000001, 1, 0);
    } else if (qualcomm || !async_on) {
        assert(mali_tile_stats == !qualcomm);
        assert(!mali_tile_split);
        check(6100000, 0, 0);
    } else {
        assert(mali_tile_stats == (!strcmp(scenario, "baseline")));
        assert(!mali_tile_split);
        check(3100000, 1, 0);
        assert(mali_tiles.timed_splits == (unsigned)mali_tile_stats);
    }
    return 0;
}
"""


def main():
    src = EXEC.read_text()
    compat = COMPAT.read_text()
    parser = compat[compat.index("static inline const char *vk_compat_skip_ws"):compat.index("static inline bool vk_dyn_render_auto_default")]
    digit = compat.index("static inline bool vk_compat_is_digit")
    parser = compat[digit:compat.index("\n", digit)] + "\n" + parser
    rpopt = RPOPT.read_text()
    max_draws = rpopt[rpopt.index("#define MALI_RP_MAX_DRAWS_PER_PASS"):rpopt.index("\n", rpopt.index("#define MALI_RP_MAX_DRAWS_PER_PASS"))] + "\n"
    should_split_at = rpopt.index("static inline bool vk_mali_should_split_pass")
    should_split = rpopt[should_split_at:rpopt.index("\n}\n", should_split_at) + 3]
    policy_at = src.index("static void init_mali_tile_split(void)")
    policy = src[policy_at:src.index("\n}\n", policy_at) + 3]
    splitter = src[src.index("static void split_long_pass(void) {"):src.index("static void exec_list(uint64_t handle, int depth) {")]
    compiler = shlex.split(os.getenv("CC", "cc"))
    scenarios = {
        "unset": {},
        "invalid": {"LARECOMP_MALI_TILE_SPLIT": "invalid"},
        "baseline": {"LARECOMP_MALI_TILE_SPLIT": "0"},
        "defer": {"LARECOMP_MALI_TILE_SPLIT": "1"},
        "explicit": {"LARECOMP_MALI_TILE_SPLIT": "1", "LARECOMP_VK_SPLIT_US": "4000"},
        "qualcomm": {"LARECOMP_MALI_TILE_SPLIT": "1"},
        "sync": {"LARECOMP_MALI_TILE_SPLIT": "1"},
    }
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "test.c"
        binary = Path(tmp) / "test"
        source.write_text(PRELUDE + parser + max_draws + should_split + policy + splitter + TEST)
        env = {key: value for key, value in os.environ.items() if not key.startswith("LARECOMP_")}
        subprocess.run(
            [*compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(binary)],
            check=True,
        )
        for scenario, options in scenarios.items():
            subprocess.run([str(binary), scenario], env=env | options, check=True)
    print(f"Mali tile split passed in {len(scenarios)} simulated configurations.")


if __name__ == "__main__":
    main()
