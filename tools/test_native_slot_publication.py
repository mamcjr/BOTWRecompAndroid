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
native = s
tab_bound = native[native.index("#define TAB_PROBES"):native.index("#define TAB_PROBES") + 32]
branch_encoder = native[native.index("static uint32_t enc_b"):native.index("static uint32_t enc_stp_pre")]
checks = {
    "native C and assembly share a 64-slot probe bound": "#define TAB_PROBES 64" in tab_bound and "mov x14, #64" in lookup,
    "empty slot traps instead of returning a null Cpu": "cbz \\rk, 3f" in lookup and "3:  brk #0" in lookup,
    "probe counter bounds collision traversal": "sub x14, x14, #1" in lookup and "cbnz x14, 1b" in lookup,
    "lookup preserves guest condition flags": "cmp \\rk, \\rt" not in lookup and "subs x14" not in lookup,
    "matching key is checked before advancing": lookup.index("eor \\rk, \\rk, \\rt") < lookup.index("cbz \\rk, 2f") < lookup.index("add \\rd, \\rd, #16"),
    "tombstones continue probing": "tombstones (key 1) keep probing" in lookup and "add \\rd, \\rd, #16" in lookup,
    "svc and patch gates preserve x14": gate.count("str x14, [sp, #40]") == 2 and gate.count("ldr x14, [sp, #40]") == 2,
    "HLE gate preserves x14": "str x14, [sp, #16]" in gate and "ldr x14, [sp, #16]" in gate,
    "assembly acquires slot key before reading Cpu": "ldar \\rk, [\\rd]" in lookup,
    "fast-path Cpu read is acquire atomic": "__atomic_load_n(&e->cpu, __ATOMIC_ACQUIRE)" in body,
    "old key is invalidated before changing the Cpu pointer": body.index("__atomic_store_n(&e->tp, 1, __ATOMIC_RELEASE)") < body.index("__atomic_store_n(&e->cpu, c, __ATOMIC_RELAXED)"),
    "thread key is release-published after Cpu pointer": body.index("__atomic_store_n(&e->cpu, c, __ATOMIC_RELAXED)") < body.index("__atomic_store_n(&e->tp, tp, __ATOMIC_RELEASE)"),
    "slot is revalidated after acquiring writer lock": body.index("pthread_mutex_lock(&tab_lock)") < body.rindex("e = tab_find(tp);") < body.index("if (!e)"),
    "slot lookup fast path remains before mutex": body.index("tab_find(tp)") < body.index("pthread_mutex_lock(&tab_lock)"),
    "publication-race rationale is documented": "slot publication" in body,
    "TLS stubs reserve four non-guest temporaries": "int t[4]" in native and "for (int r = 13; r <= 17 && k < 4; r++)" in native,
    "TLS lookup acquires the published thread key": "0xC8DFFC00u | (b << 5) | c" in native,
    "TLS lookup is bounded to 64 probes": "64u << 5" in native and "0xB5FFFF60u | d" in native,
    "TLS lookup traps when no matching slot exists": "0xD4200000u;                                       // brk #0: no slot in 64 probes" in native,
    "TLS stub preserves all four allocated temporaries": "enc_stp(c, d, SP, 16)" in native and "enc_ldp(c, d, SP, 16)" in native,
    "TLS stub preserves guest x12 and x23 used by hash calculation": "enc_stp(12, 23, SP, 32)" in native and "enc_ldp(12, 23, SP, 32)" in native,
    "TLS stub restores a 16-byte-aligned 48-byte stack frame": "enc_stp_pre(a, b, SP, -48)" in native and "enc_ldp_post(a, b, SP, 48)" in native,
    "TLS stub literal and return size match expanded sequence": "at + 92" in native and "return 100;" in native and "enc_b(at + 84, site + 4)" in native,
    "module patch area accounts for expanded TLS stubs": "nsites * 104" in native and "/ 104" in native,
    "native lock override uses strict integer parsing": "strtol(e, &end, 10)" in native and "value != 0 && value != 1" in native,
    "native lock option cache is atomically published": "__atomic_compare_exchange_n(&enabled, &expected, selected" in native,
    "invalid native lock override keeps acquire ordering enabled": 'int selected = 1;' in native and 'invalid LARECOMP_NATIVE_LOCKS' in native,
    "native lock rewrite no longer uses atoi": "atoi(getenv(\"LARECOMP_NATIVE_LOCKS\"))" not in native,
    "native lock diagnostic has a real newline escape": 'enabled\\n");' in native and 'enabled\\\\n");' not in native,
    "no plain Cpu pointer access remains in binder": "e->cpu =" not in body and "e->cpu ==" not in body,
    "branch encoder rejects unaligned source and target": "if ((from | to) & 3)" in branch_encoder and "unaligned branch" in branch_encoder,
    "branch encoder checks positive signed range before encoding": "delta >= (1ull << 27)" in branch_encoder,
    "branch encoder accepts only the exact negative boundary": "delta > (1ull << 27)" in branch_encoder,
    "literal encoder validates destination register and alignment": "rt < 0 || rt > 31" in branch_encoder and "invalid literal load register/alignment" in branch_encoder,
    "literal encoder checks both signed range directions": "delta >= (1ull << 20)" in branch_encoder and "delta > (1ull << 20)" in branch_encoder,
    "literal encoder no longer truncates an unchecked unsigned delta": "(to - from) >> 2" not in branch_encoder,
}
failed = [k for k, v in checks.items() if not v]
for k, v in checks.items():
    print(("PASS" if v else "FAIL") + ": " + k)
print(f"{len(checks)-len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
