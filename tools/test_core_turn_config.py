#!/usr/bin/env python3
"""Source-level regression checks for safe Switch-style core-turn configuration."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/kernel.c").read_text(encoding="utf-8")

checks = {
    "core-turn overrides use checked strtol":
        "long value = strtol(e, &end, base);" in source,
    "core-turn parser rejects numeric overflow":
        "errno == ERANGE" in source,
    "core-turn parser rejects trailing characters":
        "end == e || *end" in source,
    "core lock mask is restricted to four supported bits":
        'core_env_long("LARECOMP_CORE_LOCKS", 0, 0, 15, 1, &value)' in source,
    "invalid core mask falls back to core zero only":
        "invalid LARECOMP_CORE_LOCKS (expected mask 0..15); using core 0 only" in source,
    "priority handoff is restricted to a boolean":
        'core_env_long("LARECOMP_TURN_PRIO", 10, 0, 1, 0, &value)' in source,
    "invalid priority setting disables priority handoff":
        "invalid LARECOMP_TURN_PRIO (expected 0 or 1); disabling priority handoff" in source,
    "cooperative slice is bounded to one through sixty thousand ms":
        'core_env_long("LARECOMP_C0_SLICE_MS", 10, 1, 60000, 0, &value)' in source,
    "slice duration conversion uses a 64-bit multiplier":
        "(uint64_t)value * 1000000ull" in source,
    "core zero disable still disables all core turns":
        "if (!c0_on) core_locks = 0;" in source,
    "slice worker requests detached creation before starting":
        "pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)" in source and
        "pthread_create(&th, &attr, core0_slicer, NULL)" in source,
    "slice worker startup result is checked":
        "if (rc != 0)" in source and "cannot start core-0 slice worker" in source,
    "failed optional worker startup disables slicing":
        "c0_slice_ns = 0;" in source,
    "guest thread started state is atomically published":
        "__atomic_store_n(&t->started, true, __ATOMIC_RELEASE)" in source,
    "guest thread started state is read with acquire ordering":
        "__atomic_load_n(&t->started, __ATOMIC_ACQUIRE)" in source,
    "thread state accessors are declared before watchdog use":
        source.index("static bool thread_started(const KThread *t);") <
        source.index("void kernel_log_stuck_stacks"),
    "reboot thread scan uses the synchronized started accessor":
        "if (thread_started(t) && !thread_finished(t)) { live++; wake(t); }" in source,
    "kernel option cache publishes with compare exchange":
        "__atomic_compare_exchange_n(cache, &expected, selected" in source,
    "host yield accepts only supported modes 0 through 2":
        "parsed >= 0 && parsed <= 2" in source,
    "thread list head is acquire-loaded":
        "__atomic_load_n(&g_threads, __ATOMIC_ACQUIRE)" in source,
    "thread list head is release-published":
        "__atomic_store_n(&g_threads, t, __ATOMIC_RELEASE)" in source,
    "watchdog traversal is serialized against kernel reset":
        "pthread_mutex_lock(&g_thread_log_lock)" in source and
        "pthread_mutex_unlock(&g_thread_log_lock)" in source and
        "pthread_mutex_lock(&g_thread_log_lock);" in source[source.index("void kernel_reset"):],
    "kernel reset atomically clears the thread list":
        "__atomic_store_n(&g_threads, NULL, __ATOMIC_RELEASE)" in source,
    "guest thread completion is release-published":
        "__atomic_store_n(&t->finished, true, __ATOMIC_RELEASE)" in source,
    "watchdog completion reads use acquire ordering":
        "__atomic_load_n(&t->finished, __ATOMIC_ACQUIRE)" in source,
    "guest thread creation is serialized with reboot":
        "pthread_mutex_lock(&g_klock);" in source[source.index("static void thread_start"):source.index("KThread *kernel_create_main_thread")] and
        "__atomic_load_n(&g_rt_unwind, __ATOMIC_ACQUIRE)" in source[source.index("static void thread_start"):source.index("KThread *kernel_create_main_thread")] and
        "pthread_create(&t->host, &attr, thread_main, t)" in source[source.index("static void thread_start"):source.index("KThread *kernel_create_main_thread")],
    "kernel reboot unwind flag uses atomic publication":
        "__atomic_store_n(&g_rt_unwind, 1, __ATOMIC_RELEASE)" in source and
        "__atomic_store_n(&g_rt_unwind, 0, __ATOMIC_RELEASE)" in source and
        "__atomic_load_n(&g_rt_unwind, __ATOMIC_ACQUIRE)" in source,
    "kernel reboot unwind flag has no plain runtime reads":
        "if (g_rt_unwind)" not in source and "!g_rt_unwind" not in source,
    "watchdog signal handler installation is serialized":
        "pthread_once(&c0_where_once, c0_where_install)" in source and
        "static bool c0_where_installed;" in source,
    "core holder stack capture is protected from reset":
        "bool kernel_core0_where" in source and
        "pthread_mutex_lock(&g_thread_log_lock)" in
        source[source.index("bool kernel_core0_where"):source.index("// The threads that run but stand still")],
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)

if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
