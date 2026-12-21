#!/usr/bin/env python3
"""Source-level regression check for Vulkan timeline completion query errors."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")

start = source.index("uint64_t vk_completed_seq(void)")
end = source.index("// (LARECOMP_VK_PROF)", start)
body = source[start:end]

checks = {
    "timeline semaphore query is checked":
        "VK_CHECK(vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v));" in body,
    "unchecked timeline query is absent":
        "vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v);" not in body.replace(
            "VK_CHECK(vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v));", ""
        ),
    "completion cache remains opt-in by default":
        "static int64_t every = -1;" in body and
        "if (every < 0) every = (int64_t)seq_cache_interval_ns();" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
