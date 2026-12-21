#!/usr/bin/env python3
"""Source assertions for bounded, thread-safe Vulkan swap-height override."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/device.c").read_text(encoding="utf-8")
start = source.index("static int swap_lines(int screen_h) {")
end = source.index("\nstatic void swap_size", start)
body = source[start:end]
trace_start = source.index("static _Atomic int vk_trace_cache = -1;")
trace_end = source.index("\\nVkG g_vk;", trace_start)
trace = source[trace_start:trace_end]
checks = {
    "swap-height cache uses atomic acquire/release": "__atomic_load_n(&env, __ATOMIC_ACQUIRE)" in body and "__ATOMIC_ACQ_REL" in body,
    "only one initialized value is published": "__atomic_compare_exchange_n(&env" in body,
    "override uses checked strtol": "strtol(e, &end, 10)" in body and "errno != ERANGE" in body,
    "trailing whitespace is accepted but junk rejected": "isspace((unsigned char)*end)" in body and "!*end" in body,
    "override is bounded to positive dimensions": "parsed > 0 && parsed <= 32768" in body,
    "automatic low-memory resolution fallback is preserved": "vk_low_ram() ? 720 : 1080" in body,
    "manual setting remains clamped to screen height": "lines > 0 && lines < screen_h" in body,
    "old racy atoi cache is absent": "if (env < 0) { const char *e = getenv" not in body,
    "Vulkan trace option uses a shared atomic cache": "static _Atomic int vk_trace_cache" in trace and "atomic_compare_exchange_strong_explicit" in trace,
    "render and exit paths share the same trace helper": "vk_trace_enabled()" in source[source.index("static bool vk_trace_enabled"):source.index("VkG g_vk;")] and source.count("vk_trace_enabled()") >= 3,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
