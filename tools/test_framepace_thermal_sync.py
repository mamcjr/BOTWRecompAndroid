#!/usr/bin/env python3
"""Source assertions for cross-thread thermal frame-cap publication."""
from pathlib import Path

source = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
start = source.index("static _Atomic int g_thermal_hot;")
end = source.index("// ---- 120 fps", start)
thermal = source[start:end]
mode_start = source.index("int fps_mode_now(void)")
mode_end = source.index("\nint fps_mode_fps(void)", mode_start)
mode = source[mode_start:mode_end]
cap_start = source.index("bool framepace_thermal_capped(void)")
cap_end = source.index("\nstatic int env_fps", cap_start)
cap = source[cap_start:cap_end]
checks = {
    "thermal state is atomic rather than volatile": "static _Atomic int g_thermal_hot" in thermal and "static volatile int g_thermal_hot" not in source,
    "thermal producer publishes hot state with release ordering": "atomic_store_explicit(&g_thermal_hot, hot_state, memory_order_release)" in thermal,
    "thermal producer publishes cooled state": "atomic_store_explicit(&g_thermal_hot, 0, memory_order_release)" in thermal,
    "frame-mode reader uses acquire ordering": "atomic_load_explicit(&g_thermal_hot, memory_order_acquire)" in mode,
    "thermal-cap query uses acquire ordering": "atomic_load_explicit(&g_thermal_hot, memory_order_acquire)" in cap,
    "120-to-60-to-30 escalation thresholds are preserved": "++still >= 60" in thermal and "hot_state == 1 ? 2 : 1" in mode,
    "cooldown threshold remains 30 samples": "++cool >= 30" in thermal,
    "thermal override uses atomic one-time publication": "static _Atomic int env = -2" in thermal and "atomic_compare_exchange_strong_explicit(&env" in thermal,
    "thermal setting still falls back to user setting": "value >= 0 ? value : g_settings.thermal_cap" in thermal,
    "title diagnostic flag is cached outside the frame path": "static int log_title = INT_MIN" in source and "env_int_cached(&log_title, \"LARECOMP_LOG_TITLE\", 0)" in source and "getenv(\"LARECOMP_LOG_TITLE\")" not in source,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
