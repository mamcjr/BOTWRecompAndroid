#!/usr/bin/env python3
"""Source-level regression checks for the 8-entry per-thread format cache."""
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
    "eight-entry valid TLS cache exists": "recent[8]" in body and "static __thread" in body and "recent[i].valid" in body,
    "TLS replacement cursor exists": "static __thread unsigned recent_next;" in body,
    "TLS scan occurs before shared cache": body.index("if (recent[i].f == f) return recent[i].ok;") < body.index("for (int i = 0; i < n; i++)"),
    "TLS cache uses bounded round-robin slots": "recent_next++ & 7" in body,
    "shared format cache remains bounded": "cache[64]" in body and "if (!found && n < 64)" in body,
    "shared cache accesses are mutex-protected": "static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;" in body and body.count("pthread_mutex_lock(&cache_lock);") == 2 and body.count("pthread_mutex_unlock(&cache_lock);") == 3,
    "capability query stays outside cache mutex": body.index("pthread_mutex_unlock(&cache_lock);") < body.index("format_supports(f,") < body.rindex("pthread_mutex_lock(&cache_lock);"),
    "Vulkan linear-filter capability query preserved": "format_supports(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)" in body,
    "fallback environment override preserved": 'getenv("LARECOMP_NO_FILTER_FALLBACK")' in body,
    "unsupported-format diagnostic preserved": 'LOG("[vk] format %d can\'t be filtered linearly' in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} recent format cache source checks passed")
