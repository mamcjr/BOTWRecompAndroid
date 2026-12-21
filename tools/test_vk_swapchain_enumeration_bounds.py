#!/usr/bin/env python3
"""Source-level regression checks for bounded Vulkan swapchain enumeration."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/device.c").read_text()

def section(start_marker: str, end_marker: str) -> str:
    start = source.index(start_marker)
    end = source.index(end_marker, start)
    return source[start:end]

modes = section("static bool surface_present_modes(", "static bool surface_formats(")
formats = section("static bool surface_formats(", "static VkPresentModeKHR present_mode(")
images = section("static bool swapchain_images(", "static void create_swapchain(")
create = section("static void create_swapchain(", "int vk_between_fps(")

checks = {
    "present modes validate output pointers": "!modes || !count" in modes,
    "present mode count is cleared before query": "*count = 0;" in modes,
    "present modes have bounded retries": "attempt < 3" in modes,
    "present mode capacity is bounded by destination array": "capacity > 16" in modes,
    "present mode second query uses captured capacity": "uint32_t written = capacity;" in modes,
    "present mode published count is bounded": "written <= capacity" in modes,
    "surface formats validate output pointers": "!formats || !count" in formats,
    "surface formats have bounded retries": "attempt < 3" in formats,
    "surface format capacity is bounded by destination array": "capacity > 64" in formats,
    "surface format published count is bounded": "written <= capacity" in formats,
    "swapchain image helper rejects null handles and outputs": "!images || !count || swapchain == VK_NULL_HANDLE" in images,
    "swapchain image capacity is bounded by renderer storage": "capacity > VK_MAX_SWAP_IMAGES" in images,
    "swapchain image count is published only after validation": "written && written <= capacity" in images,
    "surface image-count limits are validated before increment": "caps.minImageCount > VK_MAX_SWAP_IMAGES" in create,
    "requested swapchain count is checked against renderer and surface limits":
        "count > VK_MAX_SWAP_IMAGES" in create and "count > caps.maxImageCount" in create,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} swapchain enumeration source checks passed")
