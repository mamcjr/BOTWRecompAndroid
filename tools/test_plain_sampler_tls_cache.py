#!/usr/bin/env python3
"""Source-level regression checks for the per-thread plain sampler fast path."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.find("VkSampler vk_sampler_plain(NvnSamplerDesc *d)")
if start < 0:
    raise SystemExit("FAIL: vk_sampler_plain missing")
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
    raise SystemExit("FAIL: vk_sampler_plain body unterminated")
body = source[opening + 1:end - 1]

checks = {
    "thread-local pair cache exists": "static __thread VkSampler last_cmp, last_plain;" in body,
    "TLS hit returns before shared mutex": body.index("if (last_cmp == s && last_plain) return last_plain;") < body.index("pthread_mutex_lock(&sampler_cache_lock);"),
    "cache miss still uses shared mutex": "pthread_mutex_lock(&sampler_cache_lock);" in body,
    "shared-table hit refreshes TLS pair": "last_plain = plain;" in body and "last_cmp = s;" in body,
    "newly created pair refreshes TLS after publication": body.rindex("last_plain = p;") > body.rindex("pthread_mutex_unlock(&sampler_cache_lock);") and body.rindex("last_cmp = s;") > body.rindex("pthread_mutex_unlock(&sampler_cache_lock);"),
    "non-comparison samplers retain direct return": "if (!d->compare_mode) return s;" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} sampler fast-path source checks passed")
