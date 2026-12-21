#!/usr/bin/env python3
"""Source-level checks for the per-thread Vulkan format capability fast path."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.find("bool vk_format_filters_linear(VkFormat f)")
if start < 0:
    raise SystemExit("FAIL: vk_format_filters_linear missing")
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
    raise SystemExit("FAIL: function body unterminated")
body = source[opening + 1:end - 1]
checks = {
    "TLS format key exists": "static __thread VkFormat last_format = VK_FORMAT_UNDEFINED;" in body,
    "TLS result exists": "static __thread bool last_ok;" in body,
    "same-format fast path precedes shared-table scan": body.index("if (last_format == f) return last_ok;") < body.index("for (int i = 0; i < n; i++)"),
    "table hit refreshes TLS result": "last_format = f; last_ok = cache[i].ok;" in body,
    "capability query still uses original Vulkan feature": "format_supports(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)" in body,
    "new result refreshes TLS": "last_format = f; last_ok = ok;" in body,
    "shared fallback table remains bounded": "cache[64]" in body and "if (n < 64)" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} format fast-path source checks passed")
