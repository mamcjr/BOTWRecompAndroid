#!/usr/bin/env python3
"""Source-level regression checks for strict native execution configuration."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/native.c").read_text(encoding="utf-8")

checks = {
    "native override is parsed with strtol rather than atoi":
        "long value = strtol(e, &end, 10);" in source,
    "native override rejects conversion overflow":
        "errno == ERANGE" in source,
    "native override rejects trailing non-whitespace":
        "while (end && *end && isspace((unsigned char)*end)) end++;" in source and
        "(end && *end)" in source,
    "native override accepts only explicit zero or one":
        "(value != 0 && value != 1)" in source and "return value == 1;" in source,
    "invalid override preserves the saved setting":
        "return g_settings.native_code;" in source,
    "native override documents why malformed values must not enable prototype execution":
        "malformed launcher/environment setting" in source,
    "tick frequency override checks conversion overflow":
        "errno != ERANGE" in source and "strtoull(e, &end, 0)" in source,
    "tick frequency override rejects trailing junk and zero":
        "!*end && value > 0" in source,
    "invalid tick frequency keeps the hardware counter":
        "using the device counter frequency\\n" in source,
    "native setting log uses a real newline":
        'using the saved setting\\n");' not in source,
    "native thread-table keys are loaded atomically with acquire ordering":
        "__atomic_load_n(&e[k].tp, __ATOMIC_ACQUIRE)" in source,
    "native thread-table lookup stops only at a genuinely empty slot":
        "if (!key) break;" in source,
    "thread-table CPU pointer is read after the acquire key match":
        "if (key == tp) return &e[k];" in source,
    "reusable thread slots are checked with an atomic acquire load":
        "__atomic_load_n(&s[k].tp, __ATOMIC_ACQUIRE) <= 1" in source,
}

failed = [name for name, passed in checks.items() if not passed]
for name, passed in checks.items():
    print(f'{"PASS" if passed else "FAIL"}: {name}')
if failed:
    raise SystemExit(f"{len(failed)} native configuration source checks failed")
print(f"{len(checks)}/{len(checks)} native configuration source checks passed")
