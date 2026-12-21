#!/usr/bin/env python3
"""Source-level regression checks for the per-thread nearest sampler cache."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.find("VkSampler vk_sampler_nearest(NvnSamplerDesc *d, bool compare)")
if start < 0:
    raise SystemExit("FAIL: vk_sampler_nearest missing")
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
    "thread-local descriptor key exists": "static __thread const NvnSamplerDesc *last_d;" in body,
    "thread-local compare key exists": "static __thread bool last_compare;" in body,
    "thread-local sampler handle exists": "static __thread VkSampler last_sampler;" in body,
    "TLS hit bypasses table scan": body.index("if (last_d == d && last_compare == compare && last_sampler) return last_sampler;") < body.index("for (int i = 0; i < n; i++)"),
    "table hit refreshes TLS": "last_d = d; last_compare = compare; last_sampler = tab[i].s;" in body,
    "new sampler refreshes TLS": "last_d = d; last_compare = compare; last_sampler = s;" in body,
    "original bounded table retained": "tab[256]" in body and "next++ % 256" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} nearest sampler source checks passed")
