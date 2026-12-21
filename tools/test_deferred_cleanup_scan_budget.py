#!/usr/bin/env python3
"""Source-level regression checks for bounded deferred Vulkan resource collection."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text()
start = source.index("void vk_collect_dead(void)")
end = source.index("\nstatic VkFormat resolve_tex_format", start)
body = source[start:end]

checks = {
    "collection has a fixed scan budget": "DEAD_SCAN_BUDGET = 256" in body,
    "collection has a fixed destruction budget": "DEAD_COLLECT_BUDGET = 64" in body,
    "one pass scans no more than the fixed budget": "scanned < scan_limit" in body,
    "scan cursor rotates across calls": "dead_scan_cursor++;" in body,
    "cursor is normalized after list shrink": "if (dead_scan_cursor >= ndead) dead_scan_cursor = 0;" in body,
    "completed entries are removed with swap-delete": "dead[dead_scan_cursor] = dead[--ndead];" in body,
    "only completed entries enter the ready batch": "if (d.seq <= done)" in body,
    "driver destruction occurs after releasing the shared lock": body.index("DEAD_UNLOCK();") < body.index("vkDestroyImageView") < body.index("vmaDestroyImage"),
    "deferred-list growth remains overflow guarded": "next_cap > SIZE_MAX / sizeof *dead" in source and "if (!next)" in source,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} deferred cleanup source checks passed")
