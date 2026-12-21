#!/usr/bin/env python3
"""Source-level regression checks for bounded, lock-free Vulkan deferred cleanup."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text()
start = source.index("void vk_collect_dead(void)")
end = source.index("\nstatic VkFormat resolve_tex_format", start)
collect = source[start:end]

checks = {
    "cleanup uses a fixed per-submission budget": "DEAD_COLLECT_BUDGET = 64" in collect,
    "only completed resources enter the ready batch": "dead[i].seq > done || nready == DEAD_COLLECT_BUDGET" in collect,
    "unprocessed resources remain queued": "dead[k++] = dead[i];" in collect,
    "shared list is compacted before unlocking": collect.index("ndead = k;") < collect.index("DEAD_UNLOCK();"),
    "Vulkan object destruction happens after unlocking": collect.index("DEAD_UNLOCK();") < collect.index("vkDestroyImageView"),
    "image allocation destruction happens after unlocking": collect.index("DEAD_UNLOCK();") < collect.index("vmaDestroyImage"),
    "ready batch is bounded": "Dead ready[DEAD_COLLECT_BUDGET];" in collect,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} deferred-cleanup source checks passed")
