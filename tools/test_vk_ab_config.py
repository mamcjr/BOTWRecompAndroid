#!/usr/bin/env python3
"""Source-level regression checks for race-free Vulkan A/B configuration."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("static pthread_once_t ab_once")
end = source.index("\nstatic void split_long_pass", start)
body = source[start:end]

checks = {
    "A/B configuration is initialized exactly once":
        "pthread_once(&ab_once, ab_init)" in body,
    "A/B frame count uses strict strtol parsing":
        "strtol(e, &end, 10)" in body and "errno != ERANGE" in body,
    "A/B frame count rejects trailing junk and overflow":
        "(!*end || *end == ':')" in body and "parsed <= INT_MAX" in body,
    "A/B option name is copied before release publication":
        body.index("snprintf(ab_what") < body.index("atomic_store_explicit(&ab_n, n, memory_order_release)"),
    "A/B readers acquire the initialized frame count":
        "atomic_load_explicit(&ab_n, memory_order_acquire)" in body,
    "disabled A/B fast path is a single atomic load":
        "#define AB(what) (__atomic_load_n(&ab_n, __ATOMIC_RELAXED) == 0 ? -1 : vk_ab(what))" in source,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} Vulkan A/B source checks passed")
