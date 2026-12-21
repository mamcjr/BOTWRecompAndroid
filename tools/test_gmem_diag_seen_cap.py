#!/usr/bin/env python3
"""Source regression check for the bounded disabled-GMEM diagnostic table."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("static const void *seen[256];")
if start < 0:
    raise SystemExit("FAIL: disabled-GMEM diagnostic table not found")
end = source.find("\n            }\n#endif", start)
if end < 0:
    raise SystemExit("FAIL: diagnostic block boundary not found")
block = source[start:end]
checks = {
    "diagnostic table remains bounded at 256 entries": "static const void *seen[256];" in block,
    "full table is checked before scanning": "if (nseen < 256)" in block and block.index("if (nseen < 256)") < block.index("for (int k"),
    "shader deduplication remains intact while capacity remains": "seen[k] == si" in block and "seen[nseen++] = si;" in block,
    "one-time diagnostic logging remains intact": 'LOG("[vk] gmem off: stage %d shader %p %s (%d such shaders)\\n"' in block,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} disabled-GMEM diagnostic checks passed")
