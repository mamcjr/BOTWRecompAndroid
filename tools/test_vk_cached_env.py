#!/usr/bin/env python3
"""Source assertions for thread-safe Vulkan cached environment parsing."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
bool_start = source.index("static int env_bool_cached(")
bool_end = source.index("\nstatic int env_int_cached(", bool_start)
bool_body = source[bool_start:bool_end]
int_start = bool_end + 1
int_end = source.index("\nstatic int env_bool01_cached(", int_start)
int_body = source[int_start:int_end]
checks = {
    "boolean cache uses checked strtol": "strtol(e, &end, 10)" in bool_body and "errno == ERANGE" in bool_body,
    "boolean cache rejects trailing junk": "!end || *end" in bool_body,
    "boolean cache preserves unset default": "int selected = default_value;" in bool_body and "if (e)" in bool_body,
    "integer cache uses checked strtol": "strtol(e, &end, 10)" in int_body and "errno != ERANGE" in int_body,
    "integer cache rejects trailing junk": "end != e" in int_body and "!*end" in int_body,
    "integer cache bounds to int range": "parsed >= INT_MIN && parsed <= INT_MAX" in int_body,
    "both caches retain atomic publication": "atomic_compare_exchange_strong_explicit" in bool_body and "atomic_compare_exchange_strong_explicit" in int_body,
    "unchecked atoi is absent from both caches": "atoi(e)" not in bool_body and "atoi(e)" not in int_body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
