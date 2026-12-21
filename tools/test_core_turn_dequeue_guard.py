#!/usr/bin/env python3
"""Source assertions for safe core-turn waiter dequeue."""
from pathlib import Path
s = Path("runtime/kernel.c").read_text(encoding="utf-8")
start = s.index("static void core0_acquire(")
end = s.index("\n// Apply a pending migration", start)
body = s[start:end]
checks = {
    "waiter dequeue stops at a null link": "while (*p && *p != t)" in body,
    "missing waiter is detected before dereference": "if (!*p)" in body and "waiter t%llu disappeared" in body,
    "queue removal happens after membership validation": body.index("if (!*p)") < body.index("*p = t->core0_next"),
    "queue tail is repaired on removal": "if (cq[core].tail == t) cq[core].tail = prev;" in body,
    "waiter link is cleared after removal": "t->core0_next = NULL;" in body,
    "wakeups are broadcast on unwind and migration": body.count("pthread_cond_broadcast(&c0_cv)") >= 2,
}
failed = [k for k,v in checks.items() if not v]
for k,v in checks.items(): print(("PASS" if v else "FAIL")+": "+k)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
