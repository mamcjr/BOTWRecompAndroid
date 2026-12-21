#!/usr/bin/env python3
"""Source-level regression checks for the optional KGSL GPU-floor heartbeat interval."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/gpu_floor.c").read_text(encoding="utf-8")

start = source.index("static int beat_interval_ms(void)")
end = source.index("// ---- the beat:", start)
parser = source[start:end]

checks = {
    "interval parsing uses checked strtol":
        "strtol(e, &end, 10)" in parser and "errno" in parser,
    "malformed and partially numeric values use the 8 ms default":
        "errno || end == e || *end) return 8;" in parser,
    "interval has a 4 ms lower bound":
        "if (value < 4) return 4;" in parser,
    "interval has a 1000 ms upper bound":
        "if (value > 1000) return 1000;" in parser,
    "setup log reports the normalized interval":
        "beat_interval_ms());" in source,
    "submission path uses the normalized interval":
        "if (!ms) ms = beat_interval_ms();" in source,
    "old unchecked atol path is absent":
        'atol(getenv("LARECOMP_GPU_FLOOR_BEAT_MS"))' not in source,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
