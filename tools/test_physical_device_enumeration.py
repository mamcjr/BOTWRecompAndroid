#!/usr/bin/env python3
"""Source-level regression checks for defensive Vulkan physical-device enumeration.

This test does not build the Android app, invoke a GPU driver, or run GitHub Actions.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "runtime/nvn/vulkan/device.c").read_text(encoding="utf-8")


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


def main() -> None:
    helper = function_body(SOURCE, "static bool physical_devices(")
    assert "if (!out || !count) return false;" in helper
    assert "*out = NULL;" in helper and "*count = 0;" in helper
    assert "attempt < 3" in helper
    assert "r == VK_SUCCESS && written <= capacity" in helper
    assert "if (r != VK_INCOMPLETE) return false;" in helper
    assert "free(items);" in helper

    # Both Android and non-Android selection paths must use the same checked helper.
    start = SOURCE.index("static bool physical_devices(")
    first = SOURCE.index("static void pick_device(void) {", start)
    second = SOURCE.index("static void pick_device(void) {", first + 1)
    for begin, end in ((first, second), (second, len(SOURCE))):
        body = function_body(SOURCE[begin:end], "static void pick_device(void) {")
        assert "physical_devices(&pd, &n)" in body
        assert "vkEnumeratePhysicalDevices(" not in body
        assert "if (!n) FATAL(\"no Vulkan device\\n\");" in body

    print("PASS: Vulkan physical-device enumeration guards and both selection paths")


if __name__ == "__main__":
    main()
