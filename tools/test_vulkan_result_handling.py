#!/usr/bin/env python3
"""Source-level regression checks for Vulkan completion and present error handling."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
exec_source = (root / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
device_source = (root / "runtime/nvn/vulkan/device.c").read_text(encoding="utf-8")

start = exec_source.index("uint64_t vk_completed_seq(void)")
end = exec_source.index("// (LARECOMP_VK_PROF)", start)
completed = exec_source[start:end]

present_at = device_source.index("VkResult r = vkQueuePresentKHR(g_vk.queue, &pi);")
present_end = device_source.index("cur_frame.ok = false;", present_at)
present = device_source[present_at:present_end]

acquire_at = device_source.index("if (r == VK_TIMEOUT || r == VK_NOT_READY) {")
acquire_end = device_source.index("cur_frame.acquired = acquire_sem[slot];", acquire_at)
acquire = device_source[acquire_at:acquire_end]

checks = {
    "timeline semaphore query checks its VkResult":
        "VK_CHECK(vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v));" in completed,
    "timeline completion cache remains opt-in":
        "static int64_t every = -1;" in completed and
        "if (every < 0) every = (int64_t)seq_cache_interval_ns();" in completed,
    "unexpected presentation errors use VK_CHECK":
        ") VK_CHECK(r);" in present,
    "out-of-date remains recoverable":
        "r != VK_ERROR_OUT_OF_DATE_KHR" in present and
        "if (r == VK_ERROR_OUT_OF_DATE_KHR) recreate_swapchain();" in present,
    "Android surface-lost remains recoverable":
        "#ifdef __ANDROID__\n        && r != VK_ERROR_SURFACE_LOST_KHR" in present,
    "unexpected image-acquire errors use VK_CHECK":
        "if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) VK_CHECK(r);" in acquire,
    "bounded acquire timeout remains a skipped frame":
        "if (r == VK_TIMEOUT || r == VK_NOT_READY) return false;" in acquire,
    "swapchain recreation checks device idle":
        "static void recreate_swapchain(void)" in device_source and
        "VK_CHECK(vkDeviceWaitIdle(g_vk.dev));\\n    create_swapchain();" in device_source,
    "Android surface recreation checks device idle":
        "WdMark wd_mark = vk_wd_enter(WD_R_SWAPCHAIN, 1);  // (freeze watchdog)\\n    VK_CHECK(vkDeviceWaitIdle(g_vk.dev));" in device_source,
    "backend reset checks device idle":
        "vk_async_drain();\\n#endif\\n    VK_CHECK(vkDeviceWaitIdle(g_vk.dev));" in device_source,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
