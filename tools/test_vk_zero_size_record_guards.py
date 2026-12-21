#!/usr/bin/env python3
"""Source checks for malformed zero-sized Vulkan command records."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
start = source.index("static void snap_add(")
end = source.index("\nstatic uint8_t *snap_list", start)
snap = source[start:end]
start = source.index("static void mark_fences(")
end = source.index("\n// A copy of a submitted list", start)
fences = source[start:end]

checks = {
    "snapshot detects zero-sized records": "zero-sized command record before CMD_END" in snap,
    "snapshot does not silently truncate malformed records": "if (!r->size) return;" not in snap,
    "snapshot validates minimum record header size": "r->size < sizeof(CmdRec)" in snap,
    "fence walk detects zero-sized records": "zero-sized fence-list record before CMD_END" in fences,
    "fence walk does not silently stop on malformed records": "if (!r->size) return;" not in fences,
    "fence walk retains address overflow protection": "p > UINT64_MAX - r->size" in fences,
    "both walkers retain bounded traversal": "guard < 10000000" in snap and "guard < 10000000" in fences,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
