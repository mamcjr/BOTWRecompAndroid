#!/usr/bin/env python3
"""Source assertions for race-free native thread-slot Cpu publication."""
from pathlib import Path

s = Path("runtime/native.c").read_text(encoding="utf-8")
start = s.index("static void native_bind(Cpu *c)")
end = s.index("\nvoid native_thread_end", start)
body = s[start:end]
gate = Path("runtime/native_gate.S").read_text(encoding="utf-8")
lookup_start = gate.index(".macro CPU_LOOKUP")
lookup_end = gate.index(".endm", lookup_start)
lookup = gate[lookup_start:lookup_end]
checks = {
    "assembly acquires slot key before reading Cpu": "ldar \\rk, [\\rd]" in lookup,
    "fast-path Cpu read is acquire atomic": "__atomic_load_n(&e->cpu, __ATOMIC_ACQUIRE)" in body,
    "Cpu pointer is release-published": "__atomic_store_n(&e->cpu, c, __ATOMIC_RELEASE)" in body,
    "thread key is published after Cpu pointer": body.index("__atomic_store_n(&e->cpu") < body.index("__atomic_store_n(&e->tp"),
    "slot lookup fast path remains before mutex": body.index("tab_find(tp)") < body.index("pthread_mutex_lock(&tab_lock)"),
    "publication-race rationale is documented": "slot publication" in body,
    "no plain Cpu pointer access remains in binder": "e->cpu =" not in body and "e->cpu ==" not in body,
}
failed = [k for k, v in checks.items() if not v]
for k, v in checks.items():
    print(("PASS" if v else "FAIL") + ": " + k)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
