#!/usr/bin/env python3
"""Source assertions for strict, one-time Vulkan command-history option parsing."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
start = source.index("static void cmd_hist_init(void) {")
end = source.index("\nstatic bool cmd_hist_enabled(void)", start)
body = source[start:end]
checks = {
    "diagnostic option is initialized once": "pthread_once(&cmd_hist_once, cmd_hist_init)" in source,
    "uses checked integer parsing": "strtol(e, &end, 10)" in body and "errno != ERANGE" in body,
    "accepts only explicit zero or one": "(value == 0 || value == 1)" in body,
    "rejects trailing junk": "!*end" in body and "end != e" in body,
    "permits trailing whitespace": "'\\t'" in body and "'\\r'" in body and "'\\n'" in body,
    "invalid values leave history disabled": "command history disabled\\n" in body and "cmd_hist_enabled_value = (int)value" in body,
    "unchecked atoi is removed": "atoi(e)" not in body,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
