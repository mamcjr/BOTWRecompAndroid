#!/usr/bin/env python3
"""Static regression checks for bounded Vulkan swapchain-image enumeration."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("static bool swapchain_images(")
end = source.index("static void create_swapchain(void)", start)
helper = source[start:end]

checks = {
    "null inputs and null swapchain rejected": "!images || !count || swapchain == VK_NULL_HANDLE" in helper,
    "output count initialized": "*count = 0;" in helper,
    "retry count bounded": "attempt < 3" in helper,
    "capacity queried before image writes": helper.index("vkGetSwapchainImagesKHR(g_vk.dev, swapchain, &capacity, NULL)") <
        helper.index("vkGetSwapchainImagesKHR(g_vk.dev, swapchain, &written, images)"),
    "zero capacity rejected": "|| !capacity" in helper,
    "fixed array capacity enforced": "capacity > VK_MAX_SWAP_IMAGES" in helper,
    "written count checked before publishing": "written <= capacity" in helper and "*count = written;" in helper,
    "incomplete result retries": "if (result != VK_INCOMPLETE) return false;" in helper and "attempt < 3" in helper,
    "other Vulkan errors fail safely": "if (result != VK_INCOMPLETE) return false;" in helper,
    "Android caller uses checked helper": "swapchain_images(g_vk.swapchain, g_vk.sc_images, &g_vk.sc_count)" in source,
    "desktop caller uses checked helper": source.count("swapchain_images(g_vk.swapchain, g_vk.sc_images, &g_vk.sc_count)") == 2,
    "present-mode helper retries incomplete": "static bool surface_present_modes(" in source and
        "if (result != VK_INCOMPLETE) return false;" in source[source.index("static bool surface_present_modes("):source.index("static bool surface_formats(")],
    "present-mode helper caps fixed array": "capacity > 16" in source[source.index("static bool surface_present_modes("):source.index("static bool surface_formats(")],
    "surface-format helper retries incomplete": "static bool surface_formats(" in source and
        "if (result != VK_INCOMPLETE) return false;" in source[source.index("static bool surface_formats("):source.index("static bool swapchain_images(")],
    "surface-format helper caps fixed array": "capacity > 64" in source[source.index("static bool surface_formats("):source.index("static bool swapchain_images(")],
    "present-mode caller rejects partial enumeration": "if (!surface_present_modes(m, &n))" in source,
    "surface-format caller uses checked helper": "if (!surface_formats(fmts, &nf))" in source,
    "legacy unchecked format enumeration removed": "vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts)" not in source,
    "old unchecked Android enumeration removed": "VK_CHECK(vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images))" not in source,
    "old unchecked desktop enumeration removed": "vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);" not in source,
}
for name, ok in checks.items():
    if not ok:
        raise SystemExit(f"FAIL: {name}")
print(f"{len(checks)} swapchain-image enumeration source checks passed")
