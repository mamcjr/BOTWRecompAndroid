#!/usr/bin/env python3
"""Static regression checks for transient-ring metadata allocation failure handling."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static int new_chunk(uint64_t size)")
end = source.index("static void ring_remove", start)
fn = source[start:end]

allocation = fn.index("Chunk *grown = realloc(chunks,")
failure_check = fn.index("if (!grown) FATAL(", allocation)
assignment = fn.index("chunks = grown;", allocation)
first_dereference = fn.index("Chunk *c = &chunks[nchunks];", allocation)

checks = {
    "realloc result stored separately": allocation < failure_check,
    "allocation failure handled before replacing pointer": failure_check < assignment,
    "metadata pointer checked before dereference": failure_check < first_dereference,
    "fatal diagnostic identifies chunk index": "[vk] cannot allocate transient ring metadata for chunk %d" in fn,
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} transient-ring allocation checks passed")
