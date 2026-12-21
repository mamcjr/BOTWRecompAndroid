#!/usr/bin/env python3
"""Source-level regression checks for guest uniform-buffer update bounds."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static void guest_copy_invalidate(")
end = source.index("static VkSpan guest_copy(", start)
invalidate = source[start:end]
start = source.index("case CMD_UPDATE_UNIFORM_BUFFER:")
end = source.index("case CMD_BARRIER:", start)
update = source[start:end]
checks = {
    "guest-copy end saturates instead of wrapping": "gcopy[s].addr > UINT64_MAX - gcopy[s].size" in invalidate,
    "guest-copy overlap uses the checked end": "lo < copy_hi" in invalidate and "lo < gcopy[s].addr + gcopy[s].size" not in invalidate,
    "uniform update base-plus-offset checked": "r->x[2] > UINT64_MAX - r->x[0]" in update,
    "uniform update end checked before memory access": "sz > UINT64_MAX - dst" in update and update.index("sz > UINT64_MAX - dst") < update.index("memcmp("),
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} guest update source checks passed")
