#!/usr/bin/env python3
"""Source assertions for safe fallback from optional guest-heap memory import."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("static bool gmem_import(uint64_t size)")
end = source.index("\nstatic uint64_t gmem_tried", start)
body = source[start:end]
checks = {
    "buffer bind result is checked":
        "if (vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS)" in body,
    "failed bind destroys the temporary buffer":
        body.index("vkDestroyBuffer(g_vk.dev, buf, NULL);") > body.index(
            "if (vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS)"
        ),
    "failed bind frees the temporary memory":
        body.index("vkFreeMemory(g_vk.dev, mem, NULL);") > body.index(
            "if (vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS)"
        ),
    "failed bind returns to caller's fallback path":
        body.index("return false;", body.index("if (vkBindBufferMemory")) <
        body.index("gmem_buf = buf;"),
    "global import state is published only after successful bind":
        body.index("gmem_buf = buf;") > body.index("if (vkBindBufferMemory"),
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
