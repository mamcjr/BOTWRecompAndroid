#!/usr/bin/env python3
"""Source-level checks for the Vulkan command snapshot pool fast path."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
start = source.index("static uint8_t *snap_buf_get(")
end = source.index("\nstatic void snap_buf_put", start)
get = source[start:end]
start = source.index("static uint8_t *snap_list(")
end = source.index("\nvoid vk_async_execute", start)
listing = source[start:end]

checks = {
    "adaptive hint is read while holding the pool mutex": get.index("pthread_mutex_lock(&snap_pool_lock)") < get.index("if (snap_hint > want)") < get.index("pthread_mutex_unlock(&snap_pool_lock)"),
    "pool scan shares the same critical section": get.index("if (snap_hint > want)") < get.index("for (int i = 0; i < snap_npool; i++)") < get.index("pthread_mutex_unlock(&snap_pool_lock)"),
    "pool miss allocates after releasing the mutex": get.index("pthread_mutex_unlock(&snap_pool_lock)") < get.index("return b ? b : snap_buf_grow(NULL, want)"),
    "snapshot list uses the unified hint-and-take path": "s->b = snap_buf_get(0x10000, pool);" in listing,
    "snapshot list no longer takes a separate hint lock": "snap_hint" not in listing and "pthread_mutex_lock(&snap_pool_lock)" not in listing,
    "non-pool path retains the minimum allocation size": "snap_buf_get(0x10000, pool)" in listing,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
