#!/usr/bin/env python3
"""Source assertions for bounded Vulkan write-back image sizing."""
from pathlib import Path

s = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = s.index("static uint64_t wb_size_mul")
end = s.index("static bool wb_eligible", start)
helper = s[start:end]
qstart = s.index("static void wb_queue(NvnTexture *t)")
qend = s.index("static void wb_apply", qstart)
queue = s[qstart:qend]
checks = {
    "write-back multiplication checks UINT64 overflow": "a > UINT64_MAX / b" in helper,
    "overflow reports the affected size category": 'write-back %s size overflows' in helper,
    "write-back diagnostic uses one real newline escape": 'write-back %s size overflows\\n' in helper and 'write-back %s size overflows\\\\n' not in helper,
    "format and dimensions are validated before sizing": "!qfi || !qfi->bpb || !t->width || !t->height" in queue,
    "padded dimensions are validated before sizing": "!ql.wb || !ql.hb" in queue,
    "image byte count uses checked multiplication": 'wb_size_mul(wb_size_mul(t->width, t->height, "image"), qbpb, "image")' in queue,
    "padded byte count uses checked multiplication": 'wb_size_mul(wb_size_mul(ql.wb, ql.hb, "padded image"), qbpb, "padded image")' in queue,
    "both byte counts are bounded by the largest slot": "if (need > WB_SLOT || padded > WB_SLOT)" in queue,
    "slot selection happens only after the bounds check": queue.index("if (need > WB_SLOT") < queue.index("bool small ="),
    "queued entry reuses the validated format and layout": "const FormatInfo *fi = qfi;" in queue and "LevelLayout l = ql;" in queue,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
