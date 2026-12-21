#!/usr/bin/env python3
"""Source assertions for the C/AArch64 native thread-table ABI."""
from pathlib import Path

c = Path("runtime/native.c").read_text(encoding="utf-8")
asm = Path("runtime/native_gate.S").read_text(encoding="utf-8")
checks = {
    "thread key is fixed at byte offset zero": "__builtin_offsetof(NativeTabEnt, tp) == 0" in c,
    "Cpu pointer is fixed at byte offset eight": "__builtin_offsetof(NativeTabEnt, cpu) == 8" in c,
    "C entry stride is fixed at sixteen bytes": "sizeof(NativeTabEnt) == 16" in c,
    "hash table retains its 4096-slot mask": "TAB_N == (1u << 12)" in c,
    "C table includes the complete bounded-probe tail": "== TAB_N + TAB_PROBES" in c,
    "assembly advances by one 16-byte C entry": "add \\rd, \\rd, #16" in asm,
    "assembly loads Cpu from the second 8-byte field": "ldr \\rd, [\\rd, #8]" in asm,
    "assembly and C both cap probes at 64": "mov x14, #64" in asm and "#define TAB_PROBES 64" in c,
    "TLS generated lookup advances by one 16-byte entry": "0x91004000u | (b << 5) | b" in c,
    "TLS generated lookup reads Cpu at offset eight": "enc_ldr(a, b, 8)" in c,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
