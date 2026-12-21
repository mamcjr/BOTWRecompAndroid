#!/usr/bin/env python3
"""Source-level regression checks for the per-thread vertex-cache last-slot fast path."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("static bool vcache_lookup(")
end = source.find("\nstatic int vc_pend_cmp", start)
if start < 0 or end < 0:
    raise SystemExit("FAIL: vcache_lookup not found")
body = source[start:end]
reset_start = source.find("void vk_exec_reset(void)")
reset_end = source.find("_Static_assert", reset_start)
reset_body = source[reset_start:reset_end]
checks = {
    "last slot is thread-local": "static __thread uint32_t last_slot = ~0u;" in body,
    "cached slot is range-checked before indexing": "if (last_slot < VC_TAB)" in body,
    "cached entry must still own a live buffer": "if (last->buf && last->lo == lo && last->hi == hi)" in body,
    "reset-cleared slots cannot be reused through stale TLS state": "memset(vc_tab, 0, sizeof vc_tab);" in reset_body and "last->buf && last->lo == lo && last->hi == hi" in body,
    "matching last-slot lookup precedes hash calculation and probing": body.index("if (last->buf && last->lo == lo && last->hi == hi)") < body.index("uint64_t h = (lo * 0x9E3779B97F4A7C15ull)") < body.index("for (int probe = 0; probe < 16"),
    "cache miss retains the original bounded 16-slot probe": "for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VC_TAB - 1))" in body,
    "newly found or allocated entry refreshes the thread-local slot": "last_slot = (uint32_t)(e - vc_tab);" in body,
    "GPU-written page epoch validation remains active": "if (e->epoch != vc_epoch)" in body and "if (e->gpu) { prof_vc_bypass++; return false; }" in body,
    "pending-submission tracking remains active": "e->used_seq = pend;" in body and "vc_pend[vc_npend++]" in body,
    "frame recency and returned offset remain unchanged": "e->frame = frame;" in body and "*off = addr - HEAP_BASE - lo;" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} vertex-cache source checks passed")
