#!/usr/bin/env python3
"""Source assertions for overflow-safe guest heap span validation."""
from pathlib import Path
s = Path("runtime/hle/framepace.c").read_text(encoding="utf-8")
start = s.index("static int heap_holds(")
end = s.index("\nint rt_actor_link_valid", start)
body = s[start:end]
checks = {
    "rejects unaligned addresses": "(a & 7)" in body,
    "rejects addresses below heap base": "a < HEAP_BASE" in body,
    "computes offset only after lower-bound check": body.index("a < HEAP_BASE") < body.index("a - HEAP_BASE"),
    "checks offset against heap size": "offset <= size" in body,
    "checks length by subtraction without addition overflow": "n <= size - offset" in body,
    "does not use wrapping end-address addition": "a + n" not in body and "HEAP_BASE +" not in body,
}
failed = [k for k,v in checks.items() if not v]
for k,v in checks.items(): print(("PASS" if v else "FAIL")+": "+k)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
