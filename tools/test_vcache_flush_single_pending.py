#!/usr/bin/env python3
"""Source-level regression checks for the single-entry vertex-cache flush fast path."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("void vc_flush(void) {")
end = source.find("\n}\n", start)
if start < 0 or end < 0:
    raise SystemExit("FAIL: vc_flush not found")
body = source[start:end + 2]
checks = {
    "empty pending list still returns immediately": "if (!vc_npend) return;" in body,
    "sorting is skipped for exactly one pending entry": "if (vc_npend > 1) qsort(vc_pend, (size_t)vc_npend, sizeof vc_pend[0], vc_pend_cmp);" in body,
    "multi-entry pending lists retain the original comparator": "vc_pend_cmp" in body,
    "pending entries are still processed in sorted order": "for (int i = 0; i < vc_npend; i++)" in body,
    "pending list is cleared after flush": "vc_npend = 0;" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} vertex-cache flush source checks passed")
