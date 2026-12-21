#!/usr/bin/env python3
"""Source-level regression checks for the per-thread Vulkan image-view lookup cache."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.find("VkImageView vk_image_view(")
if start < 0:
    raise SystemExit("FAIL: vk_image_view not found")
opening = source.find("{", start)
depth = 0
end = -1
for pos in range(opening, len(source)):
    if source[pos] == "{":
        depth += 1
    elif source[pos] == "}":
        depth -= 1
        if depth == 0:
            end = pos + 1
            break
if end < 0:
    raise SystemExit("FAIL: vk_image_view body unterminated")
body = source[opening + 1:end - 1]
checks = {
    "last slot is thread-local and bounded by the table size": "static __thread uint32_t last_view_slot = VIEW_TAB;" in body and "if (last_view_slot < VIEW_TAB)" in body,
    "fast path validates image backend and both complete key words": "last->b == b && last->k1 == k1 && last->k2 == k2 && last->view" in body,
    "validated fast path returns the cached image view": "if (last->b == b && last->k1 == k1 && last->k2 == k2 && last->view)\n            return last->view;" in body,
    "hash computation is deferred until after the TLS fast path": body.index("return last->view;") < body.index("uint64_t h ="),
    "original bounded 16-slot probe remains as fallback": "for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VIEW_TAB - 1))" in body,
    "shared-table hits refresh the thread-local slot": "last_view_slot = slot;\n            return e->view;" in body,
    "newly created views refresh the thread-local slot": "*e = (ViewEnt){b, k1, k2, v};\n    last_view_slot = slot;" in body,
    "Vulkan image-view creation and failure handling remain present": "vkCreateImageView(g_vk.dev, &vi, NULL, &v)" in body and "return VK_NULL_HANDLE;" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} image-view cache source checks passed")
