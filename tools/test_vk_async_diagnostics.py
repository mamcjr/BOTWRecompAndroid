#!/usr/bin/env python3
"""Source assertions for readable Vulkan async diagnostics."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
checks = {
    "async thread creation diagnostic uses a real newline": 'cannot start async render thread: %d\\n' in source,
    "ADPF setting diagnostic uses a real newline": 'keeping elapsed-time ADPF accounting\\n' in source,
    "zero-sized fence record diagnostic uses a real newline": 'zero-sized fence-list record before CMD_END\\n' in source,
    "fence-list overflow diagnostic uses a real newline": 'fence-list address overflow\\n' in source,
    "fence-list traversal diagnostic uses a real newline": 'fence-list traversal exceeded its record limit (possible cycle)\\n' in source,
    "zero-sized command record diagnostic uses a real newline": 'zero-sized command record before CMD_END\\n' in source,
    "command-list traversal diagnostic uses a real newline": 'command list traversal exceeded its record limit (possible cycle)\\n' in source,
    "no C string contains a double-escaped newline": '\\\\n' not in source,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
