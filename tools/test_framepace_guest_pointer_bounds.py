#!/usr/bin/env python3
"""Source-level regression checks for frame-pacing guest-pointer validation."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/hle/framepace.c").read_text(encoding="utf-8")

checks = {
    "Havok world class range is validated before pointer formation":
        "if (!guest_span(world, classes_end)) return 1;" in source and
        source.index("if (!guest_span(world, classes_end)) return 1;") < source.index("float *m = (float *)(uintptr_t)(world + PHYS_CLASSES"),
    "Havok class range includes the complete sixth class":
        "PHYS_CLASSES + 5 * 0x20 + 8 + 2 * sizeof(float)" in source,
    "solver info subtraction is guarded against underflow":
        "solver_info < PHYS_SOLVER_INFO" in source,
    "solver-derived world address is range-checked":
        "uint64_t world = solver_info - PHYS_SOLVER_INFO;" in source and
        "PhysWorld *p = phys_world(world, false);" in source,
    "keyframed quaternion pointer is range-checked before dereference":
        "if (!guest_span(q, 4 * sizeof(float))) return 0.0f;" in source,
    "keyframed quaternion components reject non-finite values":
        "if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2]) || !isfinite(v[3])) return 0.0f;" in source,
    "frame pacing environment parser uses checked strtol conversion":
        "long value = strtol(e, &end, 10);" in source,
    "frame pacing environment parser rejects conversion overflow":
        "errno == ERANGE" in source and "value < INT_MIN || value > INT_MAX" in source,
    "frame pacing environment parser rejects trailing junk":
        "return *end ? def : (int)value;" in source,
    "guest span rejects addresses below the guest window":
        "addr >= GUEST_LO" in source,
    "guest span checks the exclusive upper bound before subtraction":
        "addr <= GUEST_HI && size <= GUEST_HI - addr" in source,
    "UI screen holder is validated before dereference":
        "if (!guest_span(holder, sizeof(uint64_t))) return 0;" in source,
    "UI screen global is validated before its first dereference":
        "if (!KNOWN_GLOBALS || !guest_span(UI_SCREENS, sizeof(uint64_t))) return 0;" in source,
    "UI manager is validated before reading fields":
        "return guest_span(mgr, 0x38) ? mgr : 0;" in source,
    "screen array range is validated before reading screen slot":
        "guest_span(screens, 16) && *(uint64_t *)(uintptr_t)(screens + 8)" in source,
    "title detection uses the shared guarded manager lookup":
        "uint64_t mgr = ui_screen_manager();" in source,
    "event manager range covers the active-event offset":
        "if (!guest_span(manager, 0x1d2c0)) return 0;" in source,
    "event manager global address is validated before its first dereference":
        "if (!guest_span(manager_global, sizeof(uint64_t))) return 0;" in source and
        source.index("if (!guest_span(manager_global, sizeof(uint64_t))) return 0;") <
        source.index("uint64_t manager = *(uint64_t *)(uintptr_t)manager_global;"),
    "active event pointer is validated before use":
        "return guest_span(event, sizeof(uint64_t)) ? event : 0;" in source,
    "thermal cap override uses the checked integer parser":
        'int value = env_int("LARECOMP_THERMAL_CAP", -1);' in source,
    "thermal cap override accepts only explicit boolean values":
        "if (value == 0 || value == 1) env = value;" in source,
    "invalid thermal cap override falls back to the saved setting":
        "env = -1;" in source and "return env >= 0 ? env : g_settings.thermal_cap;" in source,
    "event-name read validates the full field span":
        "if (!guest_span(ev, 0x70)) return \"\";" in source,
    "event-name string validates its terminator byte without pointer overflow":
        "if (!guest_span(s, 33)) return \"\";" in source,
    "pause-state read is centralized behind guest-span validation":
        "static bool game_paused(void)" in source
        and "guest_span(PAUSE_STATE, sizeof(uint32_t))" in source,
    "menu and title checks use the guarded pause-state helper":
        "if (game_paused()) return true;" in source
        and "!game_paused() && in_menu()" in source
        and "mgr && !game_paused()" in source,
    "VFR pause detection uses the guarded helper":
        "if (KNOWN_GLOBALS) return game_paused();" in source,
    "event and menu predicates share guarded accessors":
        "static bool in_event(void) { return active_event() != 0; }" in source
        and "static bool in_menu(void)" in source,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)

if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
