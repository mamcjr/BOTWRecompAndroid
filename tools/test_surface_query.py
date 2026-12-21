#!/usr/bin/env python3
"""Static regression checks for Vulkan surface present-mode enumeration."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("static VkPresentModeKHR present_mode(void)")
end = source.index("#ifdef __ANDROID__\nstatic bool surface_lost", start)
fn = source[start:end]

checks = {
    "count query result is checked": "VkResult query = vkGetPhysicalDeviceSurfacePresentModesKHR" in fn and
        "query != VK_SUCCESS || !n" in fn,
    "empty result falls back to FIFO": "if (query != VK_SUCCESS || !n)" in fn and
        "return VK_PRESENT_MODE_FIFO_KHR;" in fn,
    "mode array is initialized": "VkPresentModeKHR m[16] = {0};" in fn,
    "requested capacity is clamped before filling": "if (n > sizeof m / sizeof *m) n = sizeof m / sizeof *m;" in fn,
    "incomplete enumeration is handled": "query != VK_SUCCESS && query != VK_INCOMPLETE" in fn,
    "failed fill query falls back safely": fn.index("query != VK_SUCCESS && query != VK_INCOMPLETE") <
        fn.index("for (uint32_t i = 0; i < n; i++)"),
    "returned count is clamped before reading": fn.rindex("if (n > sizeof m / sizeof *m)") <
        fn.index("for (uint32_t i = 0; i < n; i++)"),
    "FIFO remains the final fallback": fn.rstrip().endswith("return VK_PRESENT_MODE_FIFO_KHR;\n}"),
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} Vulkan surface present-mode checks passed")
