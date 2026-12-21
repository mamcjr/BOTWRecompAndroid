#!/usr/bin/env python3
"""Source-level regression checks for Vulkan readback allocation bounds."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("VkSpan vk_readback(uint64_t size)")
end = source.index("// The readback's first size bytes", start)
readback = source[start:end]
checks = {
    "rounding granularity is explicit": "const uint64_t granularity = 16ull << 20;" in readback,
    "round-up addition is checked before use": "size > UINT64_MAX - (granularity - 1)" in readback,
    "overflow fails before destroying the old buffer": readback.index("size > UINT64_MAX - (granularity - 1)") < readback.index("vmaDestroyBuffer"),
    "capacity rounds using a power-of-two mask": "cap = (size + granularity - 1) & ~(granularity - 1);" in readback,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} readback allocation source checks passed")
