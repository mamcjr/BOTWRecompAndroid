#!/usr/bin/env python3
"""Source assertions for overflow-safe Vulkan resident-arena allocation."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("static uint64_t ga_res_alloc(uint64_t len) {")
end = source.index("\n// The live resident entry covering heap", start)
body = source[start:end]
checks = {
    "test memory cap uses checked integer parsing": "strtol(e, &end, 10)" in body and "errno != ERANGE" in body,
    "test memory cap rejects trailing junk": "end != e" in body and "!*end" in body,
    "test memory cap remains below fixed arena size": "(uint64_t)mb < (GA_RES >> 20)" in body,
    "alignment addition cannot overflow": "len > UINT64_MAX - 255" in body,
    "top allocation uses subtraction-based bounds": "len <= cap - ga_res_top" in body,
    "existing guest range ordering is checked": "e->hi < e->lo" in body,
    "existing range alignment cannot overflow": "span > UINT64_MAX - 255" in body,
    "existing range end cannot overflow": "e->off > UINT64_MAX - span" in body,
    "existing range is constrained to resident arena": "eo > cap || ee > cap" in body,
    "gap allocation uses subtraction-based bounds": "len > cap - at" in body,
    "old repeated atoi parsing is absent": "atoi(e)" not in body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
