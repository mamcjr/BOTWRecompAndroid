#!/usr/bin/env python3
"""Source assertions for concurrent Android refresh-rate probing."""
from pathlib import Path

source = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
start = source.index("bool framepace_120_ok(void)")
end = source.index("\nint fps_mode_now(void)", start)
body = source[start:end]
title_start = source.index("bool framepace_on_title(void)")
title_end = source.index("\n// An event is running", title_start)
title = source[title_start:title_end]
checks = {
    "refresh rate cache is atomic": "static _Atomic float hz" in body and "static _Atomic uint64_t next" in body,
    "refresh rate reads use acquire ordering": "atomic_load_explicit(&hz, memory_order_acquire)" in body,
    "only one thread wins each retry window": "atomic_compare_exchange_strong_explicit(&next" in body,
    "retry deadline is published before platform probe": body.index("atomic_compare_exchange_strong_explicit(&next") < body.index("plat_max_refresh_hz()"),
    "successful probe is release-published": "atomic_store_explicit(&hz, measured, memory_order_release)" in body,
    "title diagnostic state is atomic": "static _Atomic int last = -1" in title and "atomic_exchange_explicit(&last, on" in title,
    "old unsynchronized refresh cache is absent": "static float hz = -1" not in body and "next = now +" not in body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
