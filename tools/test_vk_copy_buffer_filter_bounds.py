#!/usr/bin/env python3
"""Source-level regression checks for Vulkan buffer-copy empty-region filtering."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static void copy_buffer_(")
end = source.index("static VkBufferCopy gfast_cp", start)
helper = source[start:end]

checks = {
    "zero count and null input are ignored safely": "if (!n || !regions) return;" in helper,
    "stack-sized variable-length array is removed": "VkBufferCopy kept[n];" not in helper,
    "allocation multiplication is checked": "(size_t)n > SIZE_MAX / sizeof(VkBufferCopy)" in helper,
    "temporary allocation failure is handled": "if (!kept) FATAL" in helper,
    "only non-empty regions are submitted": "vk_copies_nonempty(regions, n, kept)" in helper,
    "temporary storage is released after command recording": helper.index("vkCmdCopyBuffer(cb, src, dst, k, kept);") < helper.index("free(kept);"),
    "fast path avoids allocation when all regions are non-empty": "vkCmdCopyBuffer(cb, src, dst, n, regions);" in helper,
    "LOG diagnostic uses a single newline escape": r'(exec.c:%d)\\n"' not in helper and r'(exec.c:%d)\n"' in helper,
    "FATAL diagnostics use single newline escapes": all(r"\\n" not in line for line in helper.splitlines() if "FATAL(" in line),
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} buffer-copy filter source checks passed")
