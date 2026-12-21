#!/usr/bin/env python3
"""Source-level checks for the render-thread texture-view hash cache."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.find("static void texture_info(")
if start < 0:
    raise SystemExit("FAIL: texture_info not found")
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
    raise SystemExit("FAIL: texture_info body unterminated")
body = source[opening + 1:end - 1]
checks = {
    "cache is thread-local": "static __thread struct {" in body and "NvnTexEntry *entry;" in body,
    "entry and texture identity are checked": "last_view_hash.entry == e && last_view_hash.tex == e->tex" in body,
    "view-presence state is checked": "last_view_hash.has_view == e->has_view" in body,
    "view contents are compared before reusing the hash": "memcmp(&last_view_hash.view, &e->view, sizeof e->view) == 0" in body,
    "hash is recomputed on cache miss": "vh = e->has_view ? hash_words(0, &e->view, sizeof e->view) : 0;" in body,
    "snapshot is refreshed on miss": "last_view_hash.view = e->view;" in body and "last_view_hash.hash = vh;" in body,
    "existing per-frame memo key still includes frame and generation": "memo[ms].frame == frame && memo[ms].gen == vk_view_gen" in body,
    "memo disable and view resolution path remain": "if (!nomemo && memo[ms].tex == e->tex" in body and "view = vk_view(rt, &e->view, e->has_view, false, st_->type);" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} texture-view hash cache source checks passed")
