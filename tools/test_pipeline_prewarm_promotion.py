#!/usr/bin/env python3
"""Source-level regression checks for the promoted Android pipeline-prewarming option."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
menu = (root / "runtime/ui/menu.mm").read_text(encoding="utf-8")
settings = (root / "runtime/settings.c").read_text(encoding="utf-8")
header = (root / "runtime/settings.h").read_text(encoding="utf-8")
prewarm = (root / "runtime/nvn/vulkan/pipeline_prewarm.inc").read_text(encoding="utf-8")

checks = {
    "menu no longer labels pipeline prewarming experimental":
        'opt_toggle("Pipeline prewarming", &g_settings.pipe_prewarm' in menu
        and 'Pipeline prewarming (experimental)' not in menu,
    "menu explains learning and background warmup":
        "Learns graphics pipelines as you play" in menu
        and "continues gradually in the background" in menu,
    "menu documents enabled-by-default behavior":
        "Enabled by default to reduce first-use shader" in menu,
    "settings default enables pipeline prewarming":
        ".pipe_prewarm = true" in settings,
    "settings header matches the enabled default":
        "built during loading and gradually while playing" in header
        and "on by default" in header,
    "render-thread scan remains bounded":
        "const size_t scan_cap = prog_cache.capacity < 64 ? prog_cache.capacity : 64;" in prewarm,
    "prewarm cursor remains safe when capacity shrinks":
        "if (scan_cap && pw_prog_scan >= prog_cache.capacity) pw_prog_scan = 0;" in prewarm,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)

if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
