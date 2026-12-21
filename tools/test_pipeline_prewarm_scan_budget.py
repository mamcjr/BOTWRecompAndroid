#!/usr/bin/env python3
"""Source-level regression checks for bounded Vulkan pipeline prewarm scanning."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/pipeline_prewarm.inc").read_text()
start = source.index("static void prewarm_tick(void)")
end = source.index("\nstatic void prewarm_first_draw", start)
tick = source[start:end]

checks = {
    "prewarm scan has a fixed per-tick upper bound": "prog_cache.capacity < 64 ? prog_cache.capacity : 64" in tick,
    "scan loop is bounded by scan_cap": "scanned < scan_cap" in tick,
    "cursor is reset safely if program-cache capacity shrinks": "if (scan_cap && pw_prog_scan >= prog_cache.capacity) pw_prog_scan = 0;" in tick,
    "scan starts at the rotating cursor": "size_t j = pw_prog_scan;" in tick,
    "cursor advances exactly one slot per inspected entry": "pw_prog_scan = (pw_prog_scan + 1) % prog_cache.capacity;" in tick,
    "zero-capacity cache performs no modulo operation": tick.index("scanned < scan_cap") < tick.index("pw_prog_scan = (pw_prog_scan + 1) % prog_cache.capacity;"),
    "prewarm still stops after queuing one pipeline": "pw_pending = p;" in tick and "pw_queued_boot++;" in tick and tick.rstrip().endswith("}"),
    "replacement storage is allocated before the old list is released":
        "PwRecord *next = calloc(cap, sizeof *next);" in source
        and source.index("PwRecord *next = calloc(cap, sizeof *next);") < source.index("free(pw_records);"),
    "allocation failure preserves existing records":
        "if (!next) return false;" in source
        and "if (pw_records && pw_count) memcpy(next, pw_records, (size_t)pw_count * sizeof *next);" in source,
    "a smaller replacement cap never truncates the live index":
        "if (pw_count > cap) return false;" in source,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} pipeline prewarm scan source checks passed")
