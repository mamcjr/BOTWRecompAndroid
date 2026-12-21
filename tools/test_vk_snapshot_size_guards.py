#!/usr/bin/env python3
"""Source-level regression checks for Vulkan command-list snapshot arithmetic."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")
start = source.index("static uint8_t *snap_buf_grow(")
end = source.index("\nstatic uint8_t *snap_buf_get", start)
grow = source[start:end]
start = source.index("static void snap_add(")
end = source.index("\nstatic uint8_t *snap_list", start)
add = source[start:end]
start = source.index("static uint8_t *snap_list(")
end = source.index("\nvoid vk_async_execute", start)
listing = source[start:end]

checks = {
    "allocation header addition is overflow-checked": "want > SIZE_MAX - SNAP_HDR" in grow,
    "undersized command records are rejected": "r->size < sizeof(CmdRec)" in add,
    "record accumulation is overflow-checked": "(size_t)r->size > SIZE_MAX - s->n" in add,
    "capacity doubling cannot overflow": "need > SIZE_MAX / 2 ? need : need * 2" in add,
    "command-list address advancement is overflow-checked": "p > UINT64_MAX - r->size" in add,
    "terminator allocation is overflow-checked": "s->n > SIZE_MAX - sizeof(CmdRec)" in listing,
    "pool reuse hint is bounded": "need >= SNAP_KEEP_MAX - SNAP_KEEP_MAX / 4 ? SNAP_KEEP_MAX" in listing,
}

failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
