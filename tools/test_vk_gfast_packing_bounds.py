#!/usr/bin/env python3
"""Source-level regression checks for fast global-memory staging bounds."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static void gfast_prepare(")
end = source.index("// Dispatches one after another", start)
block = source[start:end]
checks = {
    "range count checked before fixed-size region writes":
        block.index("if (m > GMAP_MAX) return;") < block.index("cp[i] = (VkBufferCopy)"),
    "alignment round-up addition checked":
        "len > UINT64_MAX - 255ull" in block,
    "aligned length computed after overflow check":
        block.index("len > UINT64_MAX - 255ull") < block.index("uint64_t padded = (len + 255ull)"),
    "actual and padded extents checked with subtraction":
        "len > GFAST_SIZE - off || padded > GFAST_SIZE - off" in block,
    "offset advances only by validated padded length":
        "off += padded;" in block,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} gfast packing source checks passed")
