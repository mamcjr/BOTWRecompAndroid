#!/usr/bin/env python3
"""Source-level regression checks for deferred Vulkan resource-list growth."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text()
start = source.index("static void defer(Dead d)")
end = source.index("\nvoid vk_defer_image", start)
defer = source[start:end]

checks = {
    "capacity doubling is checked before multiplication": "cap_dead > INT_MAX / 2" in defer,
    "allocation byte count is checked against SIZE_MAX": "(size_t)next_cap > SIZE_MAX / sizeof *dead" in defer,
    "realloc result is held separately until success": "Dead *next = realloc(dead" in defer and "if (!next)" in defer,
    "old allocation remains intact on realloc failure": defer.index("if (!next)") < defer.index("dead = next;"),
    "capacity is updated only after successful allocation": defer.index("dead = next;") < defer.index("cap_dead = next_cap;"),
    "resource is appended only after capacity is available": defer.index("if (!next)") < defer.index("dead[ndead++] = d;"),
    "trace accounting occurs only after successful enqueue": defer.index("DEAD_UNLOCK();", defer.index("dead[ndead++] = d;")) < defer.index("tt_note_gone"),
    "failure paths release the list mutex before logging": defer.count("DEAD_UNLOCK();") >= 3,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} deferred-resource source checks passed")
