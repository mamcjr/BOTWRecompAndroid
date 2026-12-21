#!/usr/bin/env python3
"""Source checks for per-submission deduplication of zero constant buffers."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
enum_at = source.find("enum { DEDUPE_RSCALE_V")
copy_at = source.find("static VkSpan copy_dedupe(")
cbuf_at = source.find("static VkDescriptorBufferInfo cbuf_info(")
if min(enum_at, copy_at, cbuf_at) < 0:
    raise SystemExit("FAIL: required descriptor helpers not found")
enum_end = source.find(";", enum_at) + 1
copy_open = source.find("{", copy_at)
copy_depth = 0
copy_end = -1
for pos in range(copy_open, len(source)):
    if source[pos] == "{":
        copy_depth += 1
    elif source[pos] == "}":
        copy_depth -= 1
        if copy_depth == 0:
            copy_end = pos + 1
            break
cbuf_open = source.find("{", cbuf_at)
cbuf_depth = 0
cbuf_end = -1
for pos in range(cbuf_open, len(source)):
    if source[pos] == "{":
        cbuf_depth += 1
    elif source[pos] == "}":
        cbuf_depth -= 1
        if cbuf_depth == 0:
            cbuf_end = pos + 1
            break
enum = source[enum_at:enum_end]
copy = source[copy_open:copy_end]
cbuf = source[cbuf_open:cbuf_end]
checks = {
    "zero buffer has its own dedupe slot": "DEDUPE_ZERO" in enum and "DEDUPE_ZERO, DEDUPE_SLOTS" in enum,
    "dedupe is scoped to the pending submission": "uint64_t seq = vk_pending_seq();" in copy,
    "dedupe validates size and bytes before reusing span": "last[slot].seq == seq && last[slot].size == size && !memcmp(last[slot].data, data, size)" in copy,
    "large copies retain the original non-deduplicated fallback": "if (size > sizeof last[0].data) return vk_transient_copy(data, size, align);" in copy,
    "zero cbuf uses the dedicated slot": "if (!r.addr) return ubo_span(copy_dedupe(DEDUPE_ZERO, zeros, size, 256), size);" in cbuf,
    "nonzero cbuf snapshot and direct-buffer paths remain": "if (ubo_direct(r.addr, size, &d)) return d;" in cbuf and "guest_copy(ss->code_addr + ss->const_offset, size)" in cbuf,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} zero-cbuf dedupe source checks passed")
