#!/usr/bin/env python3
"""Static regression checks for Vulkan submission-sequence fence lifecycle."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static bool seq_thread_on(void)")
end = source.index("static void seq_submitted(", start)
init = source[start:end]
reset_start = source.index("static VkFence seq_fence_for(")
reset_end = source.index("uint64_t vk_completed_seq(", reset_start)
reset = source[reset_start:reset_end]

checks = {
    "sequence thread override uses checked cached boolean parser": 'env_bool_cached(&seq_thread_env, "LARECOMP_SEQ_THREAD", automatic)' in init,
    "sequence fence override uses checked cached boolean parser": 'env_bool_cached(&seq_fences_env, "LARECOMP_SEQ_FENCES", 1)' in init,
    "sequence option caches are atomic": "static _Atomic int seq_thread_env = -1;" in source and
        "static _Atomic int seq_fences_env = -1;" in source,
    "legacy atoi parsing removed from sequence initialization": "atoi(e)" not in init and "atoi(f)" not in init,
    "fence creation count tracked": "int made = 0;" in init and "made < SEQ_FENCES" in init,
    "partial fence creation disables fence mode": "seq_fences_on = false;" in init and
        "vkCreateFence(g_vk.dev, &fi, NULL, &seq_fence[made])" in init,
    "partial fence set destroyed on creation failure": "if (!seq_fences_on)" in init and
        "for (int i = 0; i < made; i++)" in init and "vkDestroyFence(g_vk.dev, seq_fence[i], NULL);" in init,
    "failed waiter thread disables fence mode": "if (pthread_create(&th, NULL, seq_waiter, NULL))" in init and
        "seq_thread = 0;" in init and "seq_fences_on = false;" in init,
    "thread creation failure releases all created fences": init.count("vkDestroyFence(g_vk.dev, seq_fence[i], NULL);") >= 2,
    "released fence handles cleared": "seq_fence[i] = VK_NULL_HANDLE;" in init,
    "fence reset result checked": "VK_CHECK(vkResetFences(g_vk.dev, 1, &f));" in reset,
    "unchecked fence reset removed": "vkResetFences(g_vk.dev, 1, &f);" not in reset.replace("VK_CHECK(vkResetFences(g_vk.dev, 1, &f));", ""),
}
for name, ok in checks.items():
    if not ok:
        raise SystemExit(f"FAIL: {name}")
print(f"{len(checks)} sequence-fence lifecycle source checks passed")
