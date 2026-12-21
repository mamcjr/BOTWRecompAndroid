#!/usr/bin/env python3
"""Source-level regression checks for bounded frame pacing overrides."""
from pathlib import Path

source = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
start = source.index("static int env_fps(const char *name, int def) {")
end = source.index("\n}", start)
helper = source[start:end]
start = source.index("int framepace_target(void) {")
end = source.index("\n}", start)
target = source[start:end]

checks = {
    "override parser uses the strict integer parser": "env_int(name, def)" in helper,
    "negative values below the sentinel are rejected": "value < -1" in helper,
    "values above the frame ceiling are rejected": "value > FPS_CEILING" in helper,
    "invalid values fall back to the supplied default": "return def;" in helper,
    "all four override variables use the bounded parser": all(
        f'env_fps("{name}"' in target
        for name in ("LARECOMP_FPS", "LARECOMP_MOVIE_FPS", "LARECOMP_MENU_FPS", "LARECOMP_EVENT_FPS")
    ),
    "the no-limit sentinel remains accepted": "value < -1 || value > FPS_CEILING" in helper,
    "the frame-period calculation retains its zero guard": "(fps > 0 ? fps : FPS_CEILING)" in source,
    "frame pacing option cache is atomically published": "__atomic_compare_exchange_n(&on, &expected, selected" in source,
    "shared environment option cache parses only after its sentinel check":
        "static int env_int_cached(int *cache" in source and
        source.index("if (value == INT_MIN)") < source.index("int selected = env_int(name, def);"),
    "physics tick cache uses the matching atomic sentinel": "static int g_phys_tick = INT_MIN;" in source,
    "physics tick remains gated by frame pacing and high-FPS fixes":
        "static bool phys_tick_on(void)" in source and
        "return fixes_on() && framepace_on() &&" in source and
        'env_int_cached(&g_phys_tick, "LARECOMP_PHYS_TICK", 1)' in source,
    "physics deactivation hook uses the shared atomic gate":
        "if (!phys_tick_on() || solver_info < PHYS_SOLVER_INFO)" in source and
        "if (g_phys_tick <= 0" not in source,
    "shared frame ratio is an atomic float":
        "static _Atomic float g_frame_ratio = 1.0f;" in source,
    "frame ratio reads use standard atomic loads":
        "atomic_load_explicit(&g_frame_ratio, memory_order_relaxed)" in source,
    "frame ratio writes use standard atomic stores":
        source.count("atomic_store_explicit(&g_frame_ratio") == 2,
}

failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
