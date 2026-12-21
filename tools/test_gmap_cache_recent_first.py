#!/usr/bin/env python3
"""Source-level regression checks for the Android GPU-map transient-copy cache."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("static VkSpan gmap_copy(void)")
if start < 0:
    raise SystemExit("FAIL: gmap_copy missing")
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
    raise SystemExit("FAIL: gmap_copy body unterminated")
body = source[opening + 1:end - 1]
checks = {
    "cache remains bounded to eight submission-local entries": "} c[8];" in source[source.rfind("static struct {", 0, start):start],
    "newest inserted slot is selected from the next-write cursor": "int recent = (next + 7) & 7;" in body,
    "newest slot is checked before the fallback scan": body.index("c[recent].seq == seq") < body.index("for (int i = 0; i < 7; i++)"),
    "fallback visits the other seven slots": "int slot = (recent - 1 - i) & 7;" in body,
    "all hits still validate the full table contents": body.count("!memcmp(") == 2 and "sizeof c[recent].tab" in body and "sizeof c[slot].tab" in body,
    "cache misses still copy the table into transient memory": "vk_transient_copy(gmap_tab, sizeof c[0].tab, 256)" in body,
    "insertion cursor advances with the original ring policy": "next = (next + 1) % 8;" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} GPU-map cache source checks passed")
