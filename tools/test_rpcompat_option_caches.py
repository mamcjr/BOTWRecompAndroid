#!/usr/bin/env python3
"""Source assertions for concurrent render-pass compatibility option caches."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/rpcompat.c").read_text(encoding="utf-8")
feedback_start = source.index("bool vk_feedback_input_att(void)")
feedback_end = source.index("\nstatic VkRenderPass make_rp", feedback_start)
feedback = source[feedback_start:feedback_end]
ring_start = source.index("static _Atomic int ring_on")
ring_end = source.index("\nvoid vk_pass_ring_note", ring_start)
ring = source[ring_start:ring_end]
checks = {
    "feedback option cache is atomic": "static _Atomic int env = -1" in feedback,
    "feedback cache uses acquire/release publication": "atomic_load_explicit(&env, memory_order_acquire)" in feedback and "memory_order_acq_rel" in feedback,
    "feedback option is parsed once without a racy sentinel": "atomic_compare_exchange_strong_explicit(&env" in feedback and "if (env < 0)" not in feedback,
    "feedback runtime restrictions remain intact": "!enabled || g_vk.dyn_render" in feedback,
    "deferred framebuffer overflow diagnostic uses a real newline": "deferred destroy queue size overflow\\n" in source and "deferred destroy queue size overflow\\\\n" not in source,
    "pass-ring option cache is atomic": "static _Atomic int ring_on = -1" in ring,
    "pass-ring publication uses compare-exchange": "atomic_compare_exchange_strong_explicit(&ring_on" in ring,
    "pass-ring diagnostic is emitted only by publishing thread": "if (published && enabled)" in ring,
    "pass-ring vendor defaults are preserved": "g_vk.props.vendorID == 0x19e5" in ring and "g_vk.props.vendorID == 0x13b5 && !g_vk.dyn_render" in ring,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
