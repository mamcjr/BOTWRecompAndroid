#!/usr/bin/env python3
"""Source assertions for overflow-safe Vulkan resident-arena allocation."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
gres_start = source.index("static GaRes *gres_get(uint64_t lo, uint64_t hi, bool create) {")
gres_end = source.index("\\n", gres_start)
gres_body = source[gres_start:source.index("    for (int i = 0; i < ga_nres; i++)", gres_start)]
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
    "resident lookup rejects empty and out-of-heap guest ranges": "if (hi <= lo || hi > HEAP_MAX) return NULL;" in gres_body,
}
gcopy_start = source.index("static pthread_once_t gcopy_margin_once")
gcopy_end = source.index("\\nstatic void gcopy_prepare", gcopy_start)
gcopy_body = source[gcopy_start:gcopy_end]
checks.update({
    "GMARGIN uses checked one-time parsing": "pthread_once(&gcopy_margin_once, gcopy_margin_init)" in gcopy_body and "strtol(e, &end, 10)" in gcopy_body,
    "GMARGIN is bounded to one MiB": "value >= 0 && value <= (1 << 20)" in gcopy_body,
    "guest range addition is checked by subtraction": "sz > HEAP_MAX - off" in gcopy_body,
    "aligned end cannot overflow": "end > UINT64_MAX - 255" in gcopy_body,
    "aligned range is clamped to guest heap": "if (hi > HEAP_MAX) hi = HEAP_MAX;" in gcopy_body,
    "old unchecked margin conversion is absent": "atol(e)" not in gcopy_body,
})
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
