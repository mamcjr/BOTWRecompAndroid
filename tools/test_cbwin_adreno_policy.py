#!/usr/bin/env python3
"""Source-level regression checks for the Adreno 7xx snapshot-backed CB-window policy."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")

def body(signature: str) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for i in range(opening, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1:i]
    raise AssertionError(f"unterminated function: {signature}")

policy = body("static bool cbwin_wanted(void)")
bind = body("static bool cbwin_bind(int stage, int k, uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out)")
checks = {
    "Adreno model is parsed from the Vulkan device name":
        "vk_backend_adreno_number(g_vk.props.deviceName)" in policy,
    "default is restricted to Adreno 7xx copy mode or Mali copy mode":
        "!gp && gc && (vk_driver_is_mali() || (adreno >= 700 && adreno < 800))" in policy,
    "explicit setting still overrides the automatic policy":
        "cur >= 0 ? (cur && (gp || gc)) : cbwin_default" in policy,
    "placed heap is not newly enabled by the default":
        "!gp && gc" in policy,
    "snapshot remains enabled by default":
        "snap = !se || atoi(se) != 0" in bind,
    "copy mode refuses the unsafe in-place fallback":
        "if (!use_snap && !placed_ok) return false;" in bind,
    "submission snapshot path is used":
        "cbwin_base_copy(addr, size, first, first + n * 16)" in bind,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
