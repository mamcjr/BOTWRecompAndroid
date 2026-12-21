#!/usr/bin/env python3
"""Source assertions for thread-safe optional SVC profiler configuration."""
from pathlib import Path

source = Path("runtime/kernel.c").read_text(encoding="utf-8")
start = source.index("static pthread_once_t prof_svc_config_once")
end = source.index("static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc) {", start)
config = source[start:end]
entry = source[end:source.index("\nstatic void svc_impl", end)]
checks = {
    "profiler filters have one-time initialization": "PTHREAD_ONCE_INIT" in config and "pthread_once(&prof_svc_config_once, prof_svc_config_init)" in entry,
    "thread IDs use checked strtol parsing": "strtol(e, &end, 10)" in config and "errno != ERANGE" in config,
    "second thread ID rejects trailing junk": "strtol(end + 1, &second_end, 10)" in config and "!*second_end" in config,
    "start delay rejects overflow before nanosecond conversion": "seconds <= UINT64_MAX / 1000000000ull" in config,
    "condition key rejects malformed hexadecimal values": "strtoull(e, &end, 16)" in config and "!*end" in config,
    "deadline addition is saturated": "UINT64_MAX - prof_svc_start_ns" in config,
    "entry reads immutable once-initialized filters": "prof_svc_watch_tid" in entry and "prof_svc_watch_key" in entry,
    "old racy sentinel caches are absent": "static long watch_tid" not in entry and "static uint64_t from =" not in entry and "static uint64_t watch_key =" not in entry,
    "crash-test trigger is initialized once": "static pthread_once_t test_crash_once = PTHREAD_ONCE_INIT" in source and "pthread_once(&test_crash_once, test_crash_init)" in source,
    "crash-test delay uses checked strtol": "long seconds = strtol(e, &end, 10)" in source and "seconds <= 0" in source,
    "crash-test deadline addition checks overflow": "(UINT64_MAX - now) / 1000000000ull" in source,
    "crash-test trigger count is atomic": "static _Atomic int n;" in source and "atomic_fetch_add_explicit(&n, 1, memory_order_seq_cst)" in source,
    "old racy crash-test sentinel and atoi are absent": "static int64_t at = -1" not in source and 'atoi(e)' not in source,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
