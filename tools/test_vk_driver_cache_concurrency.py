#!/usr/bin/env python3
"""Source assertions for thread-safe Vulkan driver capability caches."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/device.c").read_text(encoding="utf-8")
names = ["vk_driver_is_qualcomm", "vk_driver_is_turnip", "vk_driver_arm_major",
         "vk_driver_is_panvk", "vk_driver_is_radv"]
sections = {}
for index, name in enumerate(names):
    start = source.index(("int " if name == "vk_driver_arm_major" else "bool ") + name + "(void) {")
    candidates = [source.find("\nbool vk_driver_", start + 1), source.find("\nint vk_driver_", start + 1)]
    ends = [value for value in candidates if value >= 0]
    end = min(ends) if ends else len(source)
    sections[name] = source[start:end]
checks = {}
for name, body in sections.items():
    checks[name + " uses atomic cache"] = "static _Atomic int" in body
    checks[name + " publishes with compare-exchange"] = "atomic_compare_exchange_strong_explicit" in body
    checks[name + " reads with acquire ordering"] = "atomic_load_explicit" in body and "memory_order_acquire" in body
checks["all driver IDs remain queried from Vulkan properties"] = all("vkGetPhysicalDeviceProperties2(g_vk.phys, &p)" in body for body in sections.values())
info_start = source.index("const char *vk_driver_info(void) {")
info_end = source.index("\\nbool vk_driver_is_radv(void) {", info_start)
info = source[info_start:info_end]
checks["driver information string is protected during first publication"] = "static pthread_mutex_t info_lock" in info and "pthread_mutex_lock(&info_lock)" in info and "pthread_mutex_unlock(&info_lock)" in info
checks["driver information remains immutable after initialization"] = "if (!info[0] && g_vk.phys)" in info and "return ready ? info : \\"unknown\\";" in info
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
