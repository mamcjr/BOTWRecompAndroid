#!/usr/bin/env python3
"""Source-level regression checks for transient Vulkan ring bounds."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("VkSpan vk_transient(uint64_t size, uint64_t align)")
end = source.index("// GPU -> CPU copies", start)
allocator = source[start:end]
checks = {
    "minimum alignment retained": "if (align < 16) align = 16;" in allocator,
    "non-power-of-two alignment rejected": "if (align & (align - 1)) FATAL" in allocator,
    "alignment addition checked before rounding": "c->used <= UINT64_MAX - (align - 1)" in allocator,
    "offset checked before subtraction": "if (off <= c->size && size <= c->size - off)" in allocator,
    "used cursor advances only after validated range": "c->used = off + size;" in allocator,
    "new chunk starts at aligned offset zero": "chunks[pick].used = size;" in allocator,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} transient ring source checks passed")
