#!/usr/bin/env python3
"""Source-level regression checks for bounded Vulkan command-list traversal."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
start = source.index("static void snap_add(")
end = source.index("\nstatic uint8_t *snap_list", start)
snap = source[start:end]
start = source.index("static void mark_fences(")
end = source.index("\n// A copy of a submitted list", start)
fences = source[start:end]

checks = {
    "snapshot traversal has a bounded record loop": "guard < 10000000" in snap,
    "snapshot traversal fails rather than silently truncating": "command list traversal exceeded its record limit" in snap,
    "snapshot end marker remains a normal successful exit": "if (r->op == CMD_END) return;" in snap,
    "fence traversal has a bounded record loop": "guard < 10000000" in fences,
    "fence traversal fails rather than silently missing syncs": "fence-list traversal exceeded its record limit" in fences,
    "fence address advancement is overflow-checked": "p > UINT64_MAX - r->size" in fences,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
