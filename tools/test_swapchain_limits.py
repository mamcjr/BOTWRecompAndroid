#!/usr/bin/env python3
"""Static regression checks for Vulkan surface and swapchain image limits."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("static void create_swapchain(void)")
end = source.index("static void recreate_swapchain(void)", start)
block = source[start:end]

checks = {
    "errno support included for strict numeric parsing": "#include <errno.h>" in source,
    "zero surface minimum rejected": "!caps.minImageCount" in block,
    "surface minimum cannot exceed renderer array": "caps.minImageCount > VK_MAX_SWAP_IMAGES" in block,
    "invalid surface max/min relation rejected": "caps.maxImageCount && caps.maxImageCount < caps.minImageCount" in block,
    "default image count avoids unsigned overflow": "caps.minImageCount < VK_MAX_SWAP_IMAGES ? caps.minImageCount + 1" in block,
    "override uses checked strtoul": "strtoul(sc_env, &end, 10)" in block and "errno = 0;" in block,
    "override rejects numeric overflow": "errno != ERANGE" in block,
    "override requires full numeric token": "end != sc_env" in block and "*end == '\\0'" in block,
    "override respects surface minimum": "requested >= caps.minImageCount" in block,
    "override respects renderer maximum": "requested <= VK_MAX_SWAP_IMAGES" in block,
    "override respects surface maximum": "!caps.maxImageCount || requested <= caps.maxImageCount" in block,
    "final count validated before platform-specific usage": "count > VK_MAX_SWAP_IMAGES" in block and "caps.maxImageCount && count > caps.maxImageCount" in block and block.index("count > VK_MAX_SWAP_IMAGES") < block.index("VkImageUsageFlags usage"),
    "unsafe atoi override removed": "atoi(sc_env)" not in block,
    "A/B interval parser uses strict strtol":
        "static int swap_ab_seconds(void)" in source and "strtol(e, &end, 10)" in source,
    "A/B interval is bounded to a positive value":
        "parsed > 0 && parsed <= 86400" in source,
    "A/B toggle uses the validated interval and cannot divide by zero":
        "int interval = swap_ab_seconds();" in source and
        "if (interval <= 0) return true;" in source and
        "(Uint64)interval % 2" in source,
    "A/B interval is safely published across callers":
        "__atomic_compare_exchange_n(&seconds, &expected, selected" in source,
}
for name, ok in checks.items():
    if not ok:
        raise SystemExit(f"FAIL: {name}")
print(f"{len(checks)} swapchain-limit source checks passed")
