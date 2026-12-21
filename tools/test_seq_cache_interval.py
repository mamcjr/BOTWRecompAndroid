#!/usr/bin/env python3
"""Source-level regression checks for the Vulkan sequence-cache interval parser."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")

checks = {
    "uses the shared strict unsigned parser": 'env_u64("LARECOMP_SEQ_CACHE_US", &us, false)' in source,
    "shared parser rejects signs and malformed values": "'-' || *e == '+'" in source,
    "shared parser rejects numeric overflow": "errno == ERANGE" in source,
    "shared parser rejects trailing garbage": "if (*end || (!allow_zero && !parsed)) return false;" in source,
    "caps stale-completion window at one second": "if (us > 1000000ull) us = 1000000ull;" in source,
    "preserves zero-query default": "if (!env_u64(\"LARECOMP_SEQ_CACHE_US\", &us, false)) return 0;" in source,
    "guards monotonic-clock subtraction": "now >= at && now - at < (uint64_t)every" in source,
}

for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")

if not all(checks.values()):
    raise SystemExit(1)

print(f"{len(checks)}/{len(checks)} sequence-cache interval source checks passed")
