#!/usr/bin/env python3
"""Source-level regression checks for Vulkan descriptor-pool exhaustion handling."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")

start = source.index("VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout)")
end = source.index("// ================================================================== transient memory ring", start)
body = source[start:end]

checks = {
    "successful descriptor allocation returns immediately":
        "if (r == VK_SUCCESS) return set;" in body,
    "only pool exhaustion and fragmentation advance to another pool":
        "r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL" in body,
    "unexpected Vulkan errors use the standard fatal/device-lost handler":
        "if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) VK_CHECK(r);" in body,
    "error classification happens before advancing the pool index":
        body.index("VK_CHECK(r);") < body.index("s->cur_pool++;"),
    "descriptor pool reset result is checked":
        "VK_CHECK(vkResetDescriptorPool(g_vk.dev, s->pools[i], 0));" in source,
    "command pool reset result is checked":
        "VK_CHECK(vkResetCommandPool(g_vk.dev, s->cpool, 0));" in source,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
