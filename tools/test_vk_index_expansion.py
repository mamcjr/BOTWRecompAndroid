#!/usr/bin/env python3
"""Source-level regression checks for safe Vulkan primitive index expansion."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static uint32_t *expand_indices(")
end = source.index("static bool topology(", start)
helper = source[start:end]
checks = {
    "validates output-count pointer": "!out_count" in helper,
    "validates supported source index widths": "itype != 0 && itype != 1 && itype != 2" in helper,
    "computes triangle count in 64 bits": "uint64_t tris" in helper,
    "computes expanded index count in 64 bits": "uint64_t index_count = tris * 3;" in helper,
    "rejects output-count overflow": "index_count > UINT32_MAX" in helper,
    "rejects allocation-size overflow": "index_count > SIZE_MAX / sizeof(uint32_t) - 1" in helper,
    "uses size_t for allocation bytes": "size_t bytes = ((size_t)index_count + 1) * sizeof(uint32_t);" in helper,
    "checks allocation failure": "if (!out) return NULL;" in helper,
    "non-indexed caller handles failure": "if (!e) FATAL(\"[vk] cannot expand non-indexed primitive indices" in source,
    "indexed caller handles failure": "if (!e) FATAL(\"[vk] cannot expand indexed primitive indices" in source,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} primitive index expansion source checks passed")
