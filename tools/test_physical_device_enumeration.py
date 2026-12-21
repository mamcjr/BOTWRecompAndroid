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
    env = function_body(SOURCE, "static bool env_on(const char *name)")
    assert "strtol(v, &end, 10)" in env
    assert "errno != ERANGE" in env
    assert "end != v" in env and "*end == '\\0'" in env
    assert "parsed != 0" in env
    assert "atoi(v)" not in env
    value_on = function_body(SOURCE, "static bool env_value_on(const char *v)")
    assert "strtol(v, &end, 10)" in value_on
    assert "errno != ERANGE" in value_on
    assert "isspace((unsigned char)*end)" in value_on
    assert "parsed != 0" in value_on
    assert "atoi(" not in value_on
    for checked in ("LARECOMP_VK_GUEST_FPCR", "LARECOMP_VK_HOST_IMPORT", "LARECOMP_PACE_VSYNC",
                    "LARECOMP_VB_COMPACT", "LARECOMP_PREROTATE", "LARECOMP_SWAP_B_PREROTATE",
                    "LARECOMP_PCACHE_SAVE_THREAD"):
        assert checked in SOURCE
    assert "atoi(e)" not in SOURCE
    assert "atoi(pv)" not in SOURCE
    assert "atoi(vbc)" not in SOURCE
    assert "atoi(pre_e)" not in SOURCE
    assert "atoi(pre_b)" not in SOURCE
    gpu = function_body(SOURCE, "static int requested_gpu(void)")
    assert "strtol(e, &end, 10)" in gpu
    assert "errno == ERANGE" in gpu
    assert "end == e" in gpu and "*end" in gpu
    assert "value < -1 || value > INT_MAX" in gpu
    assert 'invalid LARECOMP_GPU value' in gpu
    assert SOURCE.count("int want = requested_gpu(), best = -1, best_score = -1;") == 2
    assert 'atoi(getenv("LARECOMP_GPU"))' not in SOURCE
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

    # Instance creation and custom-driver probing must not request Vulkan 1.3
    # from a loader that only supports 1.1 or 1.2.
    driver = (ROOT / "runtime/nvn/vulkan/android_driver.c").read_text(encoding="utf-8")
    instance = function_body(SOURCE, "static void create_instance(void)")
    probe = function_body(driver, "static bool driver_has_gpu(")
    for body in (instance, probe):
        assert "vkEnumerateInstanceVersion" in body
        assert "VK_API_VERSION_1_1" in body
        assert "loader_api < VK_API_VERSION_1_3" in body

    print("PASS: Vulkan enumeration guards and Android instance-version negotiation")


if __name__ == "__main__":
    main()
