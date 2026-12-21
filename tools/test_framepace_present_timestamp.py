#!/usr/bin/env python3
"""Regression checks for reusing the post-wait present timestamp."""
from pathlib import Path

pace = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
header = Path("runtime/framepace.h").read_text(encoding="utf-8")
objects = Path("runtime/nvn/objects.c").read_text(encoding="utf-8")
checks = {
    "public declaration carries grid and real timestamps":
        "framepace_presented(uint64_t t, uint64_t real_t, bool on_grid)" in header,
    "present path passes the post-wait timestamp":
        "framepace_presented(last, t1, on_grid)" in objects,
    "real cadence uses the supplied timestamp":
        "(real_t - prev_real) / 1e9" in pace and "prev_real = real_t;" in pace,
    "real cadence no longer reads the clock inside framepace_presented":
        "uint64_t now = plat_now_ns();" not in pace[pace.index("void framepace_presented("):pace.index("// ------------------------------------------------------------------ the game's code above 30 fps")],
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
