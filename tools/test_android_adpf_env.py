#!/usr/bin/env python3
"""Source-level regression checks for Android ADPF environment parsing."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/platform/android.c").read_text(encoding="utf-8")

start = source.index("static int adpf_env_int(")
end = source.index("static void adpf_work_locked(", start)
parser = source[start:end]
start = source.index("static void adpf_work_locked(")
end = source.index("// Target duration adjustment:", start)
setup = source[start:end]

checks = {
    "ADPF integer parser uses checked strtol":
        "strtol(e, &end, 10)" in parser and "errno" in parser,
    "malformed and trailing input fall back":
        "errno || end == e || *end" in parser,
    "parsed values are clamped":
        "if (value < min_value) return min_value;" in parser and
        "if (value > max_value) return max_value;" in parser,
    "target override is bounded to one second":
        'adpf_env_int("LARECOMP_ADPF_TARGET_US", 0, 0, 1000000)' in source,
    "positive target overrides have a 1 ms floor":
        "target_override_us < 1000) target_override_us = 1000;" in source,
    "margin preserves zero-disable and caps at 100 percent":
        'adpf_env_int("LARECOMP_ADPF_MARGIN", 20, 0, 100)' in source,
    "old unchecked atoi parsing is absent":
        'atoi(to)' not in source and 'atoi(mp)' not in source,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
