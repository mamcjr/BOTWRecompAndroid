#!/usr/bin/env python3
"""Source checks for the disabled guest-global-memory descriptor fast path."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("static VkDescriptorBufferInfo gmem_info(void)")
if start < 0:
    start = source.find("VkDescriptorBufferInfo gmem_info(void)")
if start < 0:
    raise SystemExit("FAIL: gmem_info not found")
opening = source.find("{", start)
depth = 0
end = -1
for pos in range(opening, len(source)):
    if source[pos] == "{":
        depth += 1
    elif source[pos] == "}":
        depth -= 1
        if depth == 0:
            end = pos + 1
            break
body = source[opening + 1:end - 1]
checks = {
    "disabled state still uses the original environment and capability checks":
        'off = getenv("LARECOMP_VK_NO_GMEM") != NULL || !g_vk.host_import;' in body,
    "zero fallback is returned only when disabled and no heap buffer exists":
        "if (off && !gmem_buf)" in body and "return (VkDescriptorBufferInfo){s.buf, s.off, sizeof zero};" in body,
    "heap sizing occurs after the disabled/no-buffer fast return":
        body.find("if (off && !gmem_buf)") < body.find("kernel_heap_size()"),
    "enabled import growth path is retained":
        "want > gmem_size && !gmem_import(want)" in body,
    "existing placed/imported buffer descriptor paths remain":
        "if (gmem_buf)" in body and "maxStorageBufferRange" in body,
    "original zero fallback remains for other no-buffer cases":
        "static uint32_t zero[1024];" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} gmem_info source checks passed")
