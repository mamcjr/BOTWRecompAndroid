#!/usr/bin/env python3
"""Source assertions for safe guest tick-scale parsing and arithmetic."""
from pathlib import Path

source = Path("runtime/kernel.c").read_text(encoding="utf-8")
start = source.index("static pthread_once_t tick_scale_once")
end = source.index("\n// The kernel's timed waits", start)
body = source[start:end]
checks = {
    "one-time initialization is retained": "pthread_once(&tick_scale_once, tick_scale_init)" in body,
    "uses checked floating-point parsing": "strtod(e, &end)" in body and "errno != ERANGE" in body,
    "rejects trailing non-whitespace input": "isspace((unsigned char)*end)" in body and "!*end" in body,
    "bounds the override and rejects NaN": "value >= 0.01 && value <= 1000.0" in body,
    "zero and near-zero scales are rejected to avoid a stalled guest clock": "value >= 0.01 && value <= 1000.0" in body,
    "scaled nanoseconds saturate before integer conversion": "scaled >= (long double)UINT64_MAX ? UINT64_MAX" in body,
    "native tick path remains untouched": "if (native_on()) return native_ticks();" in body,
    "old unchecked atof conversion is absent": "atof(e)" not in body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
