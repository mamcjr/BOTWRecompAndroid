#!/usr/bin/env python3
"""Source assertions for safe, once-only Vulkan write-back slot sizing."""
from pathlib import Path

s = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = s.index("static pthread_once_t wb_max_once")
end = s.index("#define WB_MAX wb_max()", start)
body = s[start:end]
checks = {
    "write-back configuration is initialized with pthread_once": "pthread_once(&wb_max_once, wb_max_init)" in body,
    "default slot size remains 4096 bytes": "static uint64_t wb_max_value = 4096;" in body,
    "environment parsing checks ERANGE": "errno != ERANGE" in body,
    "environment parsing rejects empty and trailing junk": "end != e && end && !*end" in body,
    "environment parsing accepts trailing whitespace": "isspace((unsigned char)*end)" in body,
    "zero-sized slots are rejected": "value >= 1" in body,
    "write-back slot size is bounded to one MiB": "value <= 1024u * 1024u" in body,
    "invalid values retain the safe default": "using 4096\\n" in body and "wb_max_value = (uint64_t)value" in body,
    "pool sizing continues to use the guarded accessor": "#define WB_MAX wb_max()" in s,
    "the old racy lazy static parser is gone": "if (!m) { const char *e = getenv(\"LARECOMP_WRITEBACK_MAX\")" not in s,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
