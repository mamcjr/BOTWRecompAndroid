#!/usr/bin/env python3
"""Source-level regression checks for pipeline-cache autosave environment parsing."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/device.c").read_text(encoding="utf-8")

checks = {
    "shared local parser rejects signed values": '*e == \'-\' || *e == \'+\'' in source,
    "parser rejects conversion overflow": "errno == ERANGE" in source,
    "parser rejects trailing characters": "if (*end || (!allow_zero && !parsed)) return false;" in source,
    "cache size threshold has a bounded conversion": 'mb > 65536ull ? 65536ull : mb' in source,
    "save delay has a bounded seconds conversion": "seconds > 86400ull" in source,
    "zero delay remains explicitly supported": 'vk_cache_env_u64("LARECOMP_PCACHE_SAVE_BIG_S", &seconds, true)' in source,
}

for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")

if not all(checks.values()):
    raise SystemExit(1)
