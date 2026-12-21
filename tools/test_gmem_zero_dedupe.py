#!/usr/bin/env python3
"""Source checks for per-submission reuse of the zero guest-global-memory descriptor."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
enum_at = source.find("enum { DEDUPE_RSCALE_V")
copy_at = source.find("static VkSpan copy_dedupe(")
gmem_at = source.find("static VkDescriptorBufferInfo gmem_info(void)")
if min(enum_at, copy_at, gmem_at) < 0:
    raise SystemExit("FAIL: required helpers not found")
enum_end = source.find(";", enum_at) + 1

def extract_body(start):
    opening = source.find("{", start)
    depth = 0
    for pos in range(opening, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[opening:pos + 1]
    raise SystemExit("FAIL: unterminated function")

enum = source[enum_at:enum_end]
copy = extract_body(copy_at)
gmem = extract_body(gmem_at)
checks = {
    "global-memory zero has a dedicated slot": "DEDUPE_GMEM_ZERO" in enum,
    "dedupe capacity covers the 4 KiB zero descriptor": "uint8_t data[0x1000];" in copy,
    "dedupe is scoped to the current submission": "uint64_t seq = vk_pending_seq();" in copy,
    "dedupe checks exact size and contents": "last[slot].seq == seq && last[slot].size == size && !memcmp(last[slot].data, data, size)" in copy,
    "disabled/no-buffer path reuses the zero span": "if (off && !gmem_buf)" in gmem and "copy_dedupe(DEDUPE_GMEM_ZERO, zero, sizeof zero, 256)" in gmem,
    "fallback after failed import also reuses the zero span": gmem.count("copy_dedupe(DEDUPE_GMEM_ZERO, zero, sizeof zero, 256)") == 2,
    "actual imported/placed buffer paths are unchanged": "if (gmem_buf) return (VkDescriptorBufferInfo){gmem_buf, 0, gmem_size};" in gmem,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} global-memory zero dedupe source checks passed")
