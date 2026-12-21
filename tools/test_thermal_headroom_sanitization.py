#!/usr/bin/env python3
"""Source-level regression checks for thermal headroom sanitization."""
from pathlib import Path

source = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
start = source.index("void framepace_thermal_sample(int thermal, float headroom) {")
end = source.index("\n}", start)
body = source[start:end]

checks = {
    "thermal sample rejects non-finite headroom": "if (!isfinite(headroom))" in body,
    "invalid headroom becomes unavailable sentinel": "headroom = -1.0f;" in body,
    "sanitization precedes thermal threshold evaluation": body.index("isfinite(headroom)") < body.index("bool hot ="),
    "hot threshold remains unchanged": "thermal >= 3 || headroom >= 1.0f" in body,
    "cool threshold remains unchanged": "headroom < 0 || headroom < 0.9f" in body,
    "thermal sampling retains its existing gap reset": "if (gap) cool = 0, still = 0;" in body,
}

failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
