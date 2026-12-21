#!/usr/bin/env python3
"""Source-level regression checks for draw vertex-index arithmetic bounds."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("uint32_t first = 0, count = (uint32_t)r->x[2]")
end = source.index("if (use_index && ss_need", start)
draw = source[start:end]
checks = {
    "non-indexed first-plus-count checked before addition":
        "count > UINT32_MAX - first" in draw and draw.index("count > UINT32_MAX - first") < draw.index("max_index = first + count"),
    "indexed UINT32_MAX cannot wrap when incremented":
        "if (max_index == UINT32_MAX)" in draw and "max_index += 1;" in draw,
    "positive base vertex checked before addition":
        "(uint32_t)base_vertex > UINT32_MAX - max_index" in draw and draw.index("(uint32_t)base_vertex > UINT32_MAX - max_index") < draw.index("max_index += (uint32_t)base_vertex"),
    "deferred direct-index scan rejects UINT32_MAX before increment":
        "if (max_index == UINT32_MAX)" in draw and draw.count("if (max_index == UINT32_MAX)") >= 2,
    "deferred direct-index scan checks positive base-vertex addition":
        draw.count("(uint32_t)base_vertex > UINT32_MAX - max_index") >= 2,
    "failures report the unsafe draw range":
        "non-indexed draw vertex range overflows" in draw and "indexed draw base vertex overflows" in draw,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} draw index-bound source checks passed")
