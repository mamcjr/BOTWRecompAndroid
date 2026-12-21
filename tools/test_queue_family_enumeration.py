#!/usr/bin/env python3
"""Static regression checks for bounded Vulkan queue-family enumeration."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("static bool queue_family_properties(")
end = source.index("static void pick_device(void)", start)
helper = source[start:end]

checks = {
    "bounded retries": "attempt < 3" in helper,
    "null output validation": "!out || !count" in helper,
    "outputs initialized": "*out = NULL;" in helper and "*count = 0;" in helper,
    "allocation checked": "if (!items) return false;" in helper,
    "capacity passed to second query": "uint32_t written = capacity;" in helper,
    "count checked before publishing array": "if (written == confirmed && written <= capacity)" in helper,
    "count re-queried after filling array": "uint32_t confirmed = 0;" in helper and
        "vkGetPhysicalDeviceQueueFamilyProperties(pd, &confirmed, NULL);" in helper,
    "count changes between queries trigger retry": "written == confirmed" in helper and "free(items);" in helper,
    "array freed on retry": "free(items);" in helper,
    "caller uses safe helper": "queue_family_properties(pd[i], &qp, &nq)" in source,
    "bad device is skipped instead of aborting enumeration":
        'LOG("[vk-cap] skipping %s: queue-family query failed or ran out of memory\\n", p.deviceName);' in source and
        'FATAL("could not query Vulkan queue information safely' not in source,
    "Android device selection uses safe queue helper": "queue_family_properties(pd[i], &qp, &nq)" in source,
    "desktop device setup uses safe queue helper": "queue_family_properties(g_vk.phys, &qp, &nq)" in source,
    "both device paths use bounded queue helper": source.count("queue_family_properties(") >= 3,
    "surface present modes use bounded retry helper": "surface_present_modes(m, &n)" in source,
    "surface formats use bounded retry helper": "surface_formats(fmts, &nf)" in source,
}
for name, ok in checks.items():
    if not ok:
        raise SystemExit(f"FAIL: {name}")
print(f"{len(checks)} queue-family enumeration source checks passed")
