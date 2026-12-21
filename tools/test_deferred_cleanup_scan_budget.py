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

rpcompat = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/rpcompat.c").read_text()
rp_start = rpcompat.index("void vk_rp_collect(uint64_t done)")
rp_end = rpcompat.index("\n}", rp_start) + 2
rp_body = rpcompat[rp_start:rp_end]

queue_start = rpcompat.index("static void destroy_late")
queue_end = rpcompat.index("\nstatic void drop_all", queue_start)
queue_body = rpcompat[queue_start:queue_end]
checks["framebuffer queue growth checks size_t multiplication overflow"] = "(size_t)ncap > SIZE_MAX / sizeof *late" in queue_body
checks["framebuffer queue keeps old allocation on realloc failure"] = "void *nl = realloc(late" in queue_body and "if (!nl)" in queue_body and "late = nl;" in queue_body

forget_start = rpcompat.index("void vk_rp_forget_view")
forget_end = rpcompat.index("\\n}", forget_start) + 2
forget_body = rpcompat[forget_start:forget_end]
checks["view invalidation detaches framebuffers while holding the cache lock"] = "ready[nready++] = e->fb;" in forget_body and "e->state = 2;" in forget_body
checks["view invalidation releases the cache lock before driver destruction"] = forget_body.index("pthread_mutex_unlock(&lock);") < forget_body.index("vkDestroyFramebuffer")
checks["view invalidation destroys every detached framebuffer"] = "for (int i = 0; i < nready; i++)" in forget_body and "vkDestroyFramebuffer(g_vk.dev, ready[i], NULL);" in forget_body

checks.update({
    "framebuffer cleanup has a fixed scan budget": "LATE_SCAN_BUDGET = 256" in rp_body,
    "framebuffer cleanup has a fixed destruction budget": "LATE_DESTROY_BUDGET = 64" in rp_body,
    "framebuffer scan rotates across calls": "late_scan_cursor++;" in rp_body,
    "framebuffer entries are removed with swap-delete": "late[late_scan_cursor] = late[--n];" in rp_body,
    "framebuffer destruction happens after releasing the shared lock": rp_body.index("pthread_mutex_unlock(&lock);") < rp_body.index("vkDestroyFramebuffer"),
})

for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} deferred cleanup source checks passed")
