// Android regression test of the HLE gate (runtime/native_gate.S); no game files needed. Guest code (assembly below,
// entered as the runtime does, native_enter) calls a host function through the gate: the arguments reach it, the
// results come back, what the procedure call standard keeps across a call (x19-x29, d8-d15, sp) is kept, also when the
// host function calls the guest back, and x18 is each side's own.
// Built and run by tools/test_android_runtime.ps1 with runtime/native_gate.S.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../runtime/cpu.h"

typedef struct { uint64_t tp; Cpu *cpu; } NativeTabEnt;
NativeTabEnt g_native_tab[4096 + 64] __attribute__((aligned(64), visibility("hidden")));
void native_enter(Cpu *c, uint64_t addr);
extern char native_hle_gate[], guest_main[], guest_callback[];
uint64_t gate_now;                // the gate guest_main calls
uint64_t seen[64], seen_v[32];    // what guest_main found after the call: x0, x1, x18-x29 (from 2), sp moved (16);
                                  // d8-d15 (0-7), v0-v3 low halves (8-11)
uint64_t host_x18_before;
static int calls, nested;

void native_svc_c(Cpu *c, uint32_t imm) { (void)c, (void)imm; abort(); }
int native_patch_c(Cpu *c, uint32_t n) { (void)c, (void)n; abort(); }

// The host function: checks its arguments, spoils everything a call may spoil, gives results
__attribute__((visibility("hidden"), noinline)) void native_hle_c(Cpu *c, uint32_t i) {
    uint64_t x18;
    __asm__ volatile("mov %0, x18" : "=r"(x18));
    assert(x18 == host_x18_before);
    calls++;
    if (i == 9) {  // (from guest_callback: the inner call, after the outer one's registers were saved)
        assert(c->x[0] == 0x900);
        c->x[0] = 0x901;
        __asm__ volatile("" ::: "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory", "cc");
        return;
    }
    assert(i == 7);
    for (int r = 0; r < 8; r++) assert(c->x[r] == 0x100u + r);
    assert(c->x[8] == 0x108);
    for (int r = 19; r < 30; r++) assert(c->x[r] == 0x1000u + r);
    for (int r = 0; r < 8; r++) assert((uint64_t)c->v[r] == 0x2000u + r);
    if (nested) {
        Cpu *save = malloc(sizeof *save);
        *save = *c;
        c->x[0] = 0x900;
        uint64_t lr = c->x[30];
        native_enter(c, (uint64_t)(uintptr_t)guest_callback);
        c->x[30] = lr;
        assert(c->x[0] == 0x902);
        assert(c->sp == save->sp);
        for (int r = 19; r < 30; r++) assert(c->x[r] == save->x[r]);
        free(save);
    }
    for (int r = 2; r < 16; r++) c->x[r] = 0xDEAD0000u + r;  // (nothing the caller may read)
    c->nzcv = 0xF0000000u;
    for (int r = 4; r < 8; r++) c->v[r] = 0xBAD;
    c->x[0] = 0x300, c->x[1] = 0x301;
    for (int r = 0; r < 4; r++) c->v[r] = 0x4000u + r;
    __asm__ volatile("movi v16.16b, #255\n\tmovi v31.16b, #255\n\tmov x9, #-1\n\tmov x15, #-1\n\tcmp x9, #0\n" :::
                     "x9", "x15", "v16", "v31", "cc");
}

__asm__(
    ".text\n.p2align 4\n"
    // the guest: a frame, its own callee-saved values, the arguments, the call, what it finds after
    ".globl guest_main\nguest_main:\n"
    "    stp x29, x30, [sp, #-160]!\n"
    "    stp x19, x20, [sp, #16]\n    stp x21, x22, [sp, #32]\n    stp x23, x24, [sp, #48]\n"
    "    stp x25, x26, [sp, #64]\n    stp x27, x28, [sp, #80]\n"
    "    stp d8, d9, [sp, #96]\n    stp d10, d11, [sp, #112]\n    stp d12, d13, [sp, #128]\n    stp d14, d15, [sp, #144]\n"
    "    adrp x9, gate_now\n    ldr x9, [x9, :lo12:gate_now]\n    str x9, [sp, #-16]!\n"
    "    mov x10, sp\n    str x10, [sp, #8]\n"
    "    mov x18, #0x777\n"
    "    mov x0, #0x100\n    mov x1, #0x101\n    mov x2, #0x102\n    mov x3, #0x103\n    mov x4, #0x104\n"
    "    mov x5, #0x105\n    mov x6, #0x106\n    mov x7, #0x107\n    mov x8, #0x108\n"
    "    movz x19, #0x1013\n    movz x20, #0x1014\n    movz x21, #0x1015\n    movz x22, #0x1016\n    movz x23, #0x1017\n"
    "    movz x24, #0x1018\n    movz x25, #0x1019\n    movz x26, #0x101a\n    movz x27, #0x101b\n    movz x28, #0x101c\n"
    "    movz x29, #0x101d\n"
    "    mov x9, #0x2000\n    fmov d0, x9\n    mov x9, #0x2001\n    fmov d1, x9\n    mov x9, #0x2002\n    fmov d2, x9\n"
    "    mov x9, #0x2003\n    fmov d3, x9\n    mov x9, #0x2004\n    fmov d4, x9\n    mov x9, #0x2005\n    fmov d5, x9\n"
    "    mov x9, #0x2006\n    fmov d6, x9\n    mov x9, #0x2007\n    fmov d7, x9\n"
    "    mov x9, #0x5008\n    fmov d8, x9\n    mov x9, #0x5009\n    fmov d9, x9\n    mov x9, #0x500a\n    fmov d10, x9\n"
    "    mov x9, #0x500b\n    fmov d11, x9\n    mov x9, #0x500c\n    fmov d12, x9\n    mov x9, #0x500d\n    fmov d13, x9\n"
    "    mov x9, #0x500e\n    fmov d14, x9\n    mov x9, #0x500f\n    fmov d15, x9\n"
    "    ldr x16, [sp]\n    mov x17, #7\n    blr x16\n"
    "    adrp x9, seen\n    add x9, x9, :lo12:seen\n"
    "    stp x0, x1, [x9]\n    stp x18, x19, [x9, #16]\n    stp x20, x21, [x9, #32]\n    stp x22, x23, [x9, #48]\n"
    "    stp x24, x25, [x9, #64]\n    stp x26, x27, [x9, #80]\n    stp x28, x29, [x9, #96]\n"
    "    mov x10, sp\n    ldr x11, [sp, #8]\n    sub x10, x10, x11\n    str x10, [x9, #128]\n"
    "    adrp x9, seen_v\n    add x9, x9, :lo12:seen_v\n"
    "    stp d8, d9, [x9]\n    stp d10, d11, [x9, #16]\n    stp d12, d13, [x9, #32]\n    stp d14, d15, [x9, #48]\n"
    "    stp d0, d1, [x9, #64]\n    stp d2, d3, [x9, #80]\n"
    "    add sp, sp, #16\n"
    "    ldp x19, x20, [sp, #16]\n    ldp x21, x22, [sp, #32]\n    ldp x23, x24, [sp, #48]\n"
    "    ldp x25, x26, [sp, #64]\n    ldp x27, x28, [sp, #80]\n"
    "    ldp d8, d9, [sp, #96]\n    ldp d10, d11, [sp, #112]\n    ldp d12, d13, [sp, #128]\n    ldp d14, d15, [sp, #144]\n"
    "    ldp x29, x30, [sp], #160\n    ret\n"
    // the guest function the host calls back: its own callee-saved values and a call through the same gate
    ".globl guest_callback\nguest_callback:\n"
    "    stp x29, x30, [sp, #-48]!\n    stp x19, x20, [sp, #16]\n    stp d8, d9, [sp, #32]\n"
    "    movz x19, #0x6013\n    movz x20, #0x6014\n    fmov d8, x19\n    fmov d9, x20\n    mov x18, #0x778\n"
    "    adrp x9, gate_now\n    ldr x16, [x9, :lo12:gate_now]\n    mov x17, #9\n    blr x16\n"
    "    movz x9, #0x6013\n    cmp x19, x9\n    b.ne 1f\n"
    "    movz x9, #0x6014\n    cmp x20, x9\n    b.ne 1f\n"
    "    fmov x9, d8\n    cmp x9, x19\n    b.ne 1f\n"
    "    cmp x0, #0x901\n    b.ne 1f\n"
    "    cmp x18, #0x778\n    b.ne 1f\n"
    "    mov x0, #0x902\n"
    "1:  ldp x19, x20, [sp, #16]\n    ldp d8, d9, [sp, #32]\n    ldp x29, x30, [sp], #48\n    ret\n");

int main(void) {
    static uint64_t stack[65536] __attribute__((aligned(16)));
    Cpu *c = aligned_alloc(16, sizeof *c);
    memset(c, 0, sizeof *c);
    uint64_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    g_native_tab[(((tp ^ (tp >> 12)) >> 12) & 4095)] = (NativeTabEnt){tp, c};
    __asm__ volatile("mov %0, x18" : "=r"(host_x18_before));
    for (int round = 0; round < 1000; round++)
        for (nested = 0; nested < 2; nested++) {
            gate_now = (uint64_t)(uintptr_t)native_hle_gate;
            memset(seen, 0, sizeof seen);
            memset(seen_v, 0, sizeof seen_v);
            c->sp = (uint64_t)(uintptr_t)(stack + 65000) & ~15ull;
            c->x[19] = 0x55;
            native_enter(c, (uint64_t)(uintptr_t)guest_main);
            assert(seen[0] == 0x300 && seen[1] == 0x301);  // the results
            // (the guest's x18, which a call back into the guest may have left another value in: native_exit)
            if (seen[2] != (nested ? 0x778 : 0x777)) {
                printf("x18 %llx, nested %d, round %d\n", (unsigned long long)seen[2], nested, round);
                abort();
            }
            for (int r = 19; r < 30; r++) assert(seen[3 + r - 19] == 0x1000u + r);
            assert(seen[16] == 0);  // sp where it was
            for (int r = 0; r < 8; r++) assert(seen_v[r] == 0x5008u + r);
            for (int r = 0; r < 4; r++) assert(seen_v[8 + r] == 0x4000u + r);
            assert(c->x[19] == 0x55 && c->sp == ((uint64_t)(uintptr_t)(stack + 65000) & ~15ull));
        }
    assert(calls == 1000 * 3);
    puts("PASS: arguments, results, callee-saved registers, sp and x18 through the HLE gate, with a callback");
    return 0;
}
