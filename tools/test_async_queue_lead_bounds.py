#!/usr/bin/env python3
"""Source-level regression checks for bounded async Vulkan queue lead."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")

checks = {
    "async settings use checked strtol parsing":
        "long value = strtol(s, &end, 10);" in source,
    "async settings reject overflow":
        "errno == ERANGE" in source,
    "async settings reject partial numeric values":
        "end == s || *end" in source,
    "async enable flag accepts only zero or one":
        'env_int_bounded("LARECOMP_VK_ASYNC", 1, 0, 1, &enabled)' in source,
    "async frame lead is bounded to one through three":
        'env_int_bounded("LARECOMP_VK_ASYNC_AHEAD", 1, 1, 3, &ahead)' in source,
    "default async lead remains one frame":
        "static int ahead = 1;" in source,
    "present admission remains bounded by the configured lead":
        "q_presents >= ahead" in source,
    "invalid settings retain safe defaults":
        "using the default (on)" in source and "using 1" in source,
    "ADPF CPU timing override is parsed as a bounded boolean":
        'env_int_bounded("LARECOMP_ADPF_CPU_TIME", 0, 0, 1, &cpu_timing_setting)' in source,
    "ADPF keeps elapsed-time accounting when override is invalid":
        "keeping elapsed-time ADPF accounting" in source,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)

if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
