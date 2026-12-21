#!/usr/bin/env python3
"""Regression checks for cross-thread benchmark window publication."""
from pathlib import Path

source = Path("runtime/hle/benchmark.c").read_text(encoding="utf-8")
checks = {
    "window state uses C atomics, not volatile-only synchronization":
        "static _Atomic int win_n;" in source and "static _Atomic bool win_on;" in source
        and "static volatile int win_n;" not in source and "static volatile bool win_on;" not in source,
    "measurement enable is published with release semantics":
        "atomic_store_explicit(&win_on, true, memory_order_release);" in source,
    "render callback observes measurement enable with acquire semantics":
        "atomic_load_explicit(&win_on, memory_order_acquire)" in source,
    "frame samples are published before the count with release semantics":
        "atomic_store_explicit(&win_n, index + 1, memory_order_release);" in source,
    "measurement count is acquired before report processing":
        "atomic_load_explicit(&win_n, memory_order_acquire)" in source,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
