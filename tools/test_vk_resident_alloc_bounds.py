#!/usr/bin/env python3
"""Source assertions for resident GPU allocator arithmetic and test-cap parsing."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("static uint64_t ga_res_alloc(uint64_t len) {")
end = source.index("\n// The live resident entry", start)
body = source[start:end]
checks = {
    "memory cap defaults to the actual resident heap": "cap = GA_RES;" in body,
    "test cap uses checked strtol": "strtol(e, &end, 10)" in body and "errno != ERANGE" in body,
    "test cap rejects trailing junk": "end != e" in body and "!*end" in body,
    "test cap is restricted to a smaller positive heap": "mb > 0" in body and "(uint64_t)mb < (GA_RES >> 20)" in body,
    "alignment addition cannot overflow": "len > UINT64_MAX - 255" in body,
    "requests larger than heap are rejected": "if (len > cap || ga_res_top > cap) return ~0ull;" in body,
    "top allocation uses subtraction-based capacity check": "len <= cap - ga_res_top" in body,
    "gap allocation avoids addition overflow": "len > cap - at" in body and "len > UINT64_MAX - at" in body,
    "existing resident extents are validated before arithmetic": "e->hi < e->lo" in body and "span > UINT64_MAX - 255" in body and "e->off > UINT64_MAX - span" in body and "ee > cap" in body,
    "old repeated unchecked atoi parsing is absent": "atoi(e)" not in body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
