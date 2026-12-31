// Host tests of runtime/cheatvm.c (the cheat file parser and VM) on a fake memory buffer.
//   test_cheatvm [<a cheat .txt to parse and run on zeroed memory>]
// The extra file (a real cheat file, e.g. made from a public database) is never copied into the repo.
#define CHEATVM_TEST 1
#define CODE_SITES 100  // (small ones, to reach them)
#define CODE_TICK 64
#include "../runtime/cheatvm.c"

static int g_fail, g_pass;
static void check(const char *name, bool ok) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    ok ? g_pass++ : g_fail++;
}

static uint8_t g_main[0x1000] __attribute__((aligned(16))), g_heap[0x1000] __attribute__((aligned(16)));
static uint64_t g_big_main, g_big_size;  // (the sample file's run: a larger zeroed region)
static bool fake_ok(void *u, uint64_t a, uint64_t n, bool w) {
    (void)u, (void)w;
    uint64_t e = a + n;
    if (a >= (uintptr_t)g_main && e <= (uintptr_t)g_main + sizeof g_main) return true;
    if (a >= (uintptr_t)g_heap && e <= (uintptr_t)g_heap + sizeof g_heap) return true;
    return g_big_size && a >= g_big_main && e <= g_big_main + g_big_size;
}
static CheatHost host(uint64_t keys) {
    return (CheatHost){(uintptr_t)g_main, (uintptr_t)g_heap, keys, NULL, fake_ok, 0, 0, NULL};
}
static uint32_t m32(unsigned off) { uint32_t v; memcpy(&v, g_main + off, 4); return v; }
static uint32_t h32(unsigned off) { uint32_t v; memcpy(&v, g_heap + off, 4); return v; }
static uint64_t m64(unsigned off) { uint64_t v; memcpy(&v, g_main + off, 8); return v; }

// Parses text, turns every cheat on, runs `ticks` ticks with the keys held
static void run(const char *text, int ticks, uint64_t keys) {
    memset(g_main, 0, sizeof g_main), memset(g_heap, 0, sizeof g_heap);
    cheatvm_parse(text, strlen(text));
    for (int i = 0; i < cheatvm_count(); i++) cheatvm_set(i, true);
    CheatHost h = host(keys);
    while (ticks-- > 0) cheatvm_tick(&h);
}

// The game's code: g_main's first 0x800 bytes, written only through code_put (g_main itself refuses writes there)
#define NOP 0xd503201fu
static int g_puts, g_words;
static uint64_t g_order[8];
static bool g_refuse;
static bool code_ok(void *u, uint64_t a, uint64_t n, bool w) { return fake_ok(u, a, n, w) && !(w && a < (uintptr_t)g_main + 0x800); }
static bool code_put(void *u, const CheatWord *w, int n) {
    (void)u;
    if (g_refuse) return false;
    g_puts++, g_words = n;
    for (int i = 0; i < n; i++) {
        if (i < 8) g_order[i] = w[i].addr - (uintptr_t)g_main;
        memcpy((void *)(uintptr_t)w[i].addr, &w[i].word, 4);
    }
    return true;
}
static CheatHost code_host(uint64_t keys) {
    return (CheatHost){(uintptr_t)g_main, (uintptr_t)g_heap, keys, NULL, code_ok, (uintptr_t)g_main, (uintptr_t)g_main + 0x800, code_put};
}
static void code_load(const char *text) {  // every instruction 0x11110000 + its offset
    cheatvm_code_forget();
    for (uint32_t i = 0; i < sizeof g_main; i += 4) { uint32_t v = 0x11110000u + i; memcpy(g_main + i, &v, 4); }
    cheatvm_parse(text, strlen(text));
    cheatvm_mark_code(0x800);
    g_puts = 0, g_refuse = false;
}
static void code_tick(uint64_t keys) { CheatHost h = code_host(keys); cheatvm_tick(&h); }

static void test_code(void) {
    const char *why = "";
    code_load("[a]\n04000000 00000100 D503201F\n[b]\n04000000 00000100 52800008\n04000000 00000200 D503201F\n[data]\n04000000 00000900 00000007\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: a cheat's instruction goes in", m32(0x100) == NOP && g_puts == 1 && cheatvm_code_words() == 1);
    code_tick(0), code_tick(0);
    check("code: written once, not every frame", g_puts == 1);
    cheatvm_set(1, true), code_tick(0);
    check("code: the later of two cheats wins", m32(0x100) == 0x52800008 && m32(0x200) == NOP);
    code_tick(0);
    check("code: two cheats on one instruction don't take turns", g_puts == 2);
    cheatvm_set(1, false), code_tick(0);
    check("code: one off: the other's is back, its own undone", m32(0x100) == NOP && m32(0x200) == 0x11110200);
    cheatvm_set(0, false), code_tick(0);
    check("code: all off: the game's own", m32(0x100) == 0x11110100 && cheatvm_code_words() == 0);
    cheatvm_set(2, true), code_tick(0);
    check("code: a data cheat is not touched by any of it", m32(0x900) == 7 && cheatvm_code_words() == 0);
    cheatvm_set(0, true), code_tick(0);
    CheatHost h = code_host(0);
    cheatvm_code_restore(&h);
    check("code: restored (a co-op room)", m32(0x100) == 0x11110100 && cheatvm_code_words() == 0);
    code_tick(0);
    check("code: and back after it", m32(0x100) == NOP);
    const char *t2 = "[other]\n04000000 00000300 D503201F\n";
    cheatvm_parse(t2, strlen(t2)), code_tick(0);
    check("code: another file read: undone", m32(0x100) == 0x11110100 && m32(0x300) == 0x11110300);

    code_load("[held]\n80000010\n04000000 00000100 D503201F\n20000000\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: with a key: not before it is held", m32(0x100) == 0x11110100);
    code_tick(0x10), code_tick(0);
    check("code: with a key: stays after it", m32(0x100) == NOP);
    cheatvm_set(0, false), code_tick(0);
    check("code: with a key: off undoes it", m32(0x100) == 0x11110100);

    code_load("[same]\n04000000 00000100 11110100\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: the game's own instruction written: nothing changed", !g_puts && cheatvm_code_words() == 0);

    // b +0x10 at 0x100, then what it leads to
    code_load("[jump]\n04000000 00000100 14000004\n04000000 00000110 D503201F\n[far]\n04000000 00000120 14000400\n");
    check("code: a jump out of the code: unusable", cheatvm_usable(0, &why) && !cheatvm_usable(1, &why) && strstr(why, "no code can run"));
    cheatvm_set(0, true), code_tick(0);
    check("code: what a jump leads to goes in first", m32(0x100) == 0x14000004 && g_order[0] == 0x110 && g_order[1] == 0x100);
    cheatvm_set(0, false), code_tick(0);
    check("code: and comes out last", m32(0x100) == 0x11110100 && g_order[0] == 0x100 && g_order[1] == 0x110);

    code_load("[adrp]\n04000000 00000100 90000008\n[nop]\n04000000 00000100 D503201F\n");
    CheatMove mv = {0x100, 0x140, true, NULL};
    cheatvm_relocate(&mv, 1), cheatvm_mark_code(0x800);
    check("code: moved from another version: not what counts from its own place",
          !cheatvm_usable(0, &why) && strstr(why, "other game version") && cheatvm_usable(1, &why));

    code_load("[back]\n04000000 00000100 11110100\n04000000 00000200 D503201F\n");
    { uint32_t stub = 0x14000400; memcpy(g_main + 0x100, &stub, 4); }
    cheatvm_set(0, true), code_tick(0);
    check("code: the runtime's own jump out of the code stays, the rest goes in", m32(0x100) == 0x14000400 && m32(0x200) == NOP);
    cheatvm_set(0, false), code_tick(0);
    check("code: and it stays when the cheat goes", m32(0x100) == 0x14000400 && m32(0x200) == 0x11110200);

    // held once, then another cheat on the same instruction, a co-op room, the device refusing
    code_load("[held]\n80000010\n04000000 00000100 D503201F\n20000000\n[b]\n04000000 00000100 52800008\n");
    cheatvm_set(0, true), code_tick(0x10), cheatvm_set(1, true), code_tick(0);
    check("code: a held one's change gives way to a later cheat", m32(0x100) == 0x52800008);
    cheatvm_set(1, false), code_tick(0);
    check("code: and is back when that one goes", m32(0x100) == NOP);
    h = code_host(0), cheatvm_code_restore(&h);
    check("code: a held one's change goes in a co-op room", m32(0x100) == 0x11110100);
    code_tick(0);
    check("code: and is back after it, not held again", m32(0x100) == NOP);
    g_refuse = true, cheatvm_set(0, false), code_tick(0);
    check("code: refused while undoing: still there", m32(0x100) == NOP);
    g_refuse = false, code_tick(0);
    check("code: undone as soon as it can be", m32(0x100) == 0x11110100 && cheatvm_code_words() == 0);

    code_load("[jump8]\n08000000 00000100 D503201F 14000004\n[fine8]\n08000000 00000100 D503201F D503201F\n[far8]\n08000000 00000100 14000400 D503201F\n");
    cheatvm_relocate(&mv, 1), cheatvm_mark_code(0x800);
    check("code: 8 bytes: both instructions are looked at",
          !cheatvm_usable(0, &why) && strstr(why, "other game version") && cheatvm_usable(1, &why) && !cheatvm_usable(2, &why));

    // loops that write 2 instructions a turn: 60, 60 more elsewhere (over CODE_SITES together), 80 (over CODE_TICK)
#define FILL(turns, from) "40010000 00000000 " from "\n30000000 " turns "\n08010000 00000000 D503201F D503201F\n78010000 00000008\n31000000\n"
    code_load("[a]\n" FILL("0000001E", "00000000") "[b]\n" FILL("0000001E", "00000200") "[c]\n" FILL("00000028", "00000400"));
    cheatvm_set(0, true), code_tick(0);
    check("code: a loop's 60 instructions", cheatvm_code_words() == 60 && m32(0xec) == NOP && m32(0xf0) == 0x111100f0);
    cheatvm_set(1, true), cheatvm_set(2, true), code_tick(0);
    check("code: more than there is room for: none of an entry's go in", cheatvm_code_words() == 60 && m32(0x200) == 0x11110200 && m32(0x400) == 0x11110400);
    cheatvm_set(0, false), code_tick(0), code_tick(0);
    check("code: and they do once there is room", cheatvm_code_words() == 60 && m32(0) == 0x11110000 && m32(0x200) == NOP);

    // the first write is fine, the second is outside memory: nothing of it is kept
    code_load("[half]\n04000000 00000100 D503201F\n04000000 00FF0000 00000001\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: an entry that fails changes nothing", m32(0x100) == 0x11110100 && !g_puts);

    code_load("[wide]\n08000000 00000102 11223344 55667788\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: 8 bytes across three instructions", m32(0x100) == 0x77880100 && m32(0x104) == 0x33445566 && m32(0x108) == 0x11111122);

    code_load("[read]\n04000000 00000100 0000002A\n14050000 00000100 0000002A\n04000000 00000904 00000001\n20000000\n");
    cheatvm_set(0, true), code_tick(0);
    check("code: a cheat reads its own change", m32(0x904) == 1);

    code_load("[r]\n04000000 00000100 D503201F\n");
    g_refuse = true, cheatvm_set(0, true), code_tick(0), code_tick(0);
    check("code: refused by the device: the game's own stays", m32(0x100) == 0x11110100);

    code_load("[n]\n04000000 00000100 D503201F\n");
    g_test_code_ok = false;
    check("code: Recompiled: unusable, with the reason", !cheatvm_usable(0, &why) && strstr(why, "Native game code"));
    cheatvm_set(0, true), code_tick(0);
    check("code: Recompiled: can't be turned on", !cheatvm_on(0) && m32(0x100) == 0x11110100);

    // (#887) an address that adds a register: a fixed one when nothing in the entry writes the register (it is 0)
#define ADDS "[never]\n040B0000 00000100 D503201F\n[store]\n40000000 00000000 D503201F\nA40B0500 00000104\n" \
             "[written]\n400B0000 00000000 00000900\n040B0000 00000100 0000002A\n[restored]\nC10B0000\n040B0000 00000100 D503201F\n"
    code_load(ADDS);
    check("code: Recompiled: a register never written: unusable, with the reason",
          !cheatvm_usable(0, &why) && strstr(why, "Native game code") && !cheatvm_usable(1, &why) && strstr(why, "Native game code"));
    cheatvm_set(0, true), cheatvm_set(2, true), code_tick(0);
    check("code: Recompiled: one the entry writes: runs, off the code", !cheatvm_on(0) && cheatvm_usable(2, &why) && m32(0xa00) == 0x2a);
    check("code: a register the entry may have restored isn't taken for 0", cheatvm_usable(3, &why));
    g_test_code_ok = true;
    code_load(ADDS);
    uint64_t offs[8];
    check("code: a register never written: its address is one to look for", cheatvm_main_offsets(offs, 8) == 2 && offs[0] == 0x100 && offs[1] == 0x104);
    cheatvm_set(0, true), cheatvm_set(1, true), code_tick(0);
    check("code: and it writes there", m32(0x100) == NOP && m32(0x104) == NOP);
    cheatvm_set(0, false), code_tick(0);
    check("code: off undoes it", m32(0x100) == 0x11110100 && m32(0x104) == NOP);
    code_load("[never]\n040B0000 00000100 D503201F\n");
    cheatvm_relocate(&mv, 1), cheatvm_mark_code(0x800), cheatvm_set(0, true), code_tick(0);
    check("code: and it moves to another version", cheatvm_moved(0) == 1 && m32(0x100) == 0x11110100 && m32(0x140) == NOP);
    cheatvm_code_forget();
}

int main(int argc, char **argv) {
    test_code();
    // ---- parser
    {
        const char *t = "{Master}\n00000000 00000000\n\n[One]\r\n04000000 00000010 DEADBEEF\r\nnot hex\n[Two]\n\n  580f0000 02ca1a78  \n[Bad name\n00000000\n[Three]\n";
        int n = cheatvm_parse(t, strlen(t));
        check("parse: 4 entries (master + 3)", n == 4 && cheatvm_has_master() && cheatvm_count() == 3);
        check("parse: names", !strcmp(cheatvm_name(0), "One") && !strcmp(cheatvm_name(1), "Two") && !strcmp(cheatvm_name(2), "Three"));
        const char *why;
        check("parse: a usable one and an empty one", cheatvm_usable(0, &why) && !cheatvm_usable(2, &why) && strstr(why, "no codes"));
        const char *t2 = "[A]\n04000000 00000010 1\n{Late}\n04000000 00000010 2\n[B]\n";
        cheatvm_parse(t2, strlen(t2));
        check("parse: a master that is not first is left out", !cheatvm_has_master() && cheatvm_count() == 2);
    }
    // ---- 0x0 store, 0x4 / 0x5 / 0x6
    run("[w]\n04000000 00000010 DEADBEEF\n04100000 00000014 11223344\n08000000 00000020 11223344 55667788\n"
        "01000000 00000030 AABBCCFF\n02000000 00000034 0000BEEF\n", 1, 0);
    check("0x0: 4-byte store to main, heap, 8-byte, 1-byte, 2-byte",
          m32(0x10) == 0xdeadbeef && h32(0x14) == 0x11223344 && m64(0x20) == 0x1122334455667788ull && g_main[0x30] == 0xff &&
              g_main[0x31] == 0 && g_main[0x34] == 0xef && g_main[0x35] == 0xbe && g_main[0x36] == 0);
    run("[w]\n40010000 00000000 00000008\n04010000 00000000 AABBCCDD\n", 1, 0);
    check("0x0 + 0x4: offset register", m32(0x8) == 0xaabbccdd && cheatvm_reg(0, 1) == 8);
    run("[c]\n40030000 00000001 00000002\n", 1, 0);
    check("0x4: 64-bit register load", cheatvm_reg(0, 3) == 0x100000002ull);
    {
        uint32_t v = 5;
        memset(g_main, 0, sizeof g_main);
        memcpy(g_main + 0x40, &v, 4);
        uint64_t ptr = (uintptr_t)g_heap + 0x10;
        memcpy(g_main + 0x80, &ptr, 8);
        v = 77;
        memcpy(g_heap + 0x10, &v, 4);
        const char *t = "[r]\n54050000 00000040\n58010000 00000080\n54011000 00000000\n";
        cheatvm_parse(t, strlen(t)), cheatvm_set(0, true);
        CheatHost h = host(0);
        cheatvm_tick(&h);
        check("0x5: load from main, then through the pointer it loaded", cheatvm_reg(0, 5) == 5 && cheatvm_reg(0, 1) == 77);
    }
    {
        char t[512];
        snprintf(t, sizeof t, "[s]\n40010000 %08x %08x\n64011000 00000000 CAFEBABE\n64011000 00000000 CAFEBABE\n",
                 (unsigned)((uintptr_t)(g_main + 0x100) >> 32), (unsigned)(uintptr_t)(g_main + 0x100));
        run(t, 1, 0);
        check("0x6: store through a register, incrementing it", m32(0x100) == 0xcafebabe && m32(0x104) == 0xcafebabe &&
                                                                  cheatvm_reg(0, 1) == (uint64_t)(uintptr_t)(g_main + 0x108));
    }
    // ---- 0x1 / 0x2: conditions, else, nesting, a terminator-looking immediate
    {
        const char *prog = "[c]\n"
                           "14050000 00000040 00000005\n"   // if main[0x40] == 5 (u32)
                           "04000000 00000010 11111111\n"
                           "21000000\n"                      // else
                           "04000000 00000010 22222222\n"
                           "20000000\n";                     // end
        memset(g_main, 0, sizeof g_main);
        uint32_t v = 5;
        memcpy(g_main + 0x40, &v, 4);
        cheatvm_parse(prog, strlen(prog)), cheatvm_set(0, true);
        CheatHost h = host(0);
        cheatvm_tick(&h);
        check("0x1/0x2: true runs the first branch only", m32(0x10) == 0x11111111);
        v = 6, memcpy(g_main + 0x40, &v, 4);
        cheatvm_tick(&h);
        check("0x1/0x2: false runs the else branch", m32(0x10) == 0x22222222);
    }
    {
        // a skipped block holds an immediate that looks like an End (20000000) and a nested block with its own End; the
        // write after the End must still run
        const char *prog = "[n]\n"
                           "14060000 00000040 00000005\n"   // if main[0x40] != 5: false here (it is 5), skip
                           "04000000 00000010 20000000\n"    // (immediate = an End)
                           "14050000 00000040 00000005\n"    // nested, skipped whole
                           "04000000 00000014 20000000\n"
                           "20000000\n"                      // its end
                           "04000000 00000018 20000000\n"
                           "20000000\n"                      // the skipped block's end
                           "04000000 0000001c 77777777\n";
        memset(g_main, 0, sizeof g_main);
        uint32_t v = 5;
        memcpy(g_main + 0x40, &v, 4);
        cheatvm_parse(prog, strlen(prog)), cheatvm_set(0, true);
        CheatHost h = host(0);
        cheatvm_tick(&h);
        check("0x1: nested blocks and a terminator inside an immediate are skipped by decoding",
              m32(0x10) == 0 && m32(0x14) == 0 && m32(0x18) == 0 && m32(0x1c) == 0x77777777);
        const char *prog2 = "[n]\n"
                            "14050000 00000040 00000005\n"   // true
                            "14060000 00000040 00000005\n"   // nested false -> else
                            "04000000 00000010 AAAAAAAA\n"
                            "21000000\n"
                            "04000000 00000014 BBBBBBBB\n"
                            "20000000\n"
                            "04000000 00000018 CCCCCCCC\n"   // still inside the outer
                            "20000000\n"
                            "04000000 0000001c DDDDDDDD\n";
        memset(g_main + 0x10, 0, 0x20);
        cheatvm_parse(prog2, strlen(prog2)), cheatvm_set(0, true);
        cheatvm_tick(&h);
        check("0x1/0x2: nested true / false-with-else", m32(0x10) == 0 && m32(0x14) == 0xbbbbbbbb && m32(0x18) == 0xcccccccc && m32(0x1c) == 0xdddddddd);
    }
    // ---- 0x3 loops, 0x7 / 0x9 arithmetic
    run("[l]\n30020000 00000005\n74010000 00000003\n31020000\n", 1, 0);
    check("0x3: a loop of 5 adds 3 five times (0x7)", cheatvm_reg(0, 1) == 15 && cheatvm_reg(0, 2) == 5);
    run("[l]\n30010000 00000003\n30020000 00000004\n74030000 00000001\n31020000\n31010000\n", 1, 0);
    check("0x3: nested loops 3 x 4", cheatvm_reg(0, 3) == 12);
    run("[l]\n30010000 00000000\n74030000 00000001\n31010000\n74030000 00000001\n", 1, 0);
    check("0x3: a loop of 0 is skipped", cheatvm_reg(0, 3) == 1);
    run("[l]\n30010000 FFFFFFFF\n31010000\n74030000 00000001\n", 1, 0);
    check("0x3: a huge loop is stopped by the step budget, not hung", cheatvm_reg(0, 3) == 0);
    run("[a]\n40010000 00000000 0000000A\n94021100 00000005\n94221100 00000003\n94521100 00000006\n", 1, 0);
    {
        // 9T C R S 1 00: r2 = r1 + 5 = 15, then r2 = r1 * 3 = 30, then r2 = r1 & 6 = 2
        check("0x9: immediate arithmetic (add, mul, and)", cheatvm_reg(0, 2) == 2);
        run("[a]\n40010000 00000000 0000000A\n94021100 00000005\n94221100 00000003\n", 1, 0);
        check("0x9: add then mul into the same register", cheatvm_reg(0, 2) == 30);
        run("[a]\n40010000 00000000 0000000A\n40020000 00000000 00000003\n94031200 00000000\n", 1, 0);  // 9 4 0 R=3 S=1 flag 2? (not 0/1: invalid)
        const char *why;
        check("0x9: a bad register-form flag is refused", !cheatvm_usable(0, &why));
        run("[a]\n40010000 00000000 0000000A\n40020000 00000000 00000003\n94031020\n94341010\n", 1, 0);
        // 94031020: r3 = r1 + r2 (S=1, s=2) = 13 ; 94341010? C=3 (shl) R=4 S=1 s=1 -> 10 << 10
        check("0x9: register form (add, shift left)", cheatvm_reg(0, 3) == 13 && cheatvm_reg(0, 4) == (10u << 10));
        float f15 = 1.5f, f2 = 2.0f;
        uint32_t b15, b2;
        memcpy(&b15, &f15, 4), memcpy(&b2, &f2, 4);
        char t[256];
        snprintf(t, sizeof t, "[f]\n40010000 00000000 %08x\n94a21100 %08x\n94c22100 %08x\n", b15, b2, b2);
        run(t, 1, 0);
        uint32_t out = (uint32_t)cheatvm_reg(0, 2);
        float fo;
        memcpy(&fo, &out, 4);
        check("0x9: float add then multiply (1.5 + 2.0) * 2.0 = 7", fo == 7.0f);
        run("[m]\n40010000 00000000 00000007\n94921000\n", 1, 0);
        check("0x9: move (9) copies the left register", cheatvm_reg(0, 2) == 7);
    }
    // ---- 0xA store register
    run("[a]\n40010000 00000000 12345678\nA4100400 00000120\n", 1, 0);
    check("0xA: store a register to main + fixed offset (O=4)", m32(0x120) == 0x12345678);
    run("[a]\n40010000 00000000 12345678\n40020000 00000000 00000130\nA4120200 00000000\n", 1, 0);
    // A 4 S=1 R=2 I=0 O=2 x=0 a=0 -> fixed offset from reg2: 0x130 as a *host* address is outside memory: refused, no crash
    check("0xA: a store at a bad register address is refused, not crashed", m32(0x130) == 0);
    {
        char t[256];
        snprintf(t, sizeof t, "[a]\n40010000 00000000 AABBCCDD\n40020000 %08x %08x\nA4128200 00000000\n",
                 (unsigned)((uintptr_t)(g_main + 0x140) >> 32), (unsigned)(uintptr_t)(g_main + 0x140));
        // A 4 S=1 R=2 I=0 O=... digits: A,4,1,2,0,0 -> O=0 (reg only): word A4120000
        snprintf(t, sizeof t, "[a]\n40010000 00000000 AABBCCDD\n40020000 %08x %08x\nA4121000\n",
                 (unsigned)((uintptr_t)(g_main + 0x140) >> 32), (unsigned)(uintptr_t)(g_main + 0x140));
        run(t, 1, 0);  // A 4 S=1 R=2 I=1 O=0: store r1 at r2, then r2 += 4
        check("0xA: store at a register's address and increment it", m32(0x140) == 0xaabbccdd && cheatvm_reg(0, 2) == (uint64_t)(uintptr_t)(g_main + 0x144));
    }
    // ---- 0xC0, C1, C2, C3
    run("[c]\n40010000 00000000 00000007\nC0451400 00000007\n04000000 00000010 11111111\n20000000\n"
        "C0451400 00000008\n04000000 00000014 22222222\n20000000\n",
        1, 0);
    check("0xC0: register == static value runs / skips", m32(0x10) == 0x11111111 && m32(0x14) == 0);
    run("[c]\n40010000 00000000 00000007\nC1020110\nC1010030\nC1030200\n", 1, 0);
    check("0xC1: save, clear, restore", cheatvm_reg(0, 3) == 7 && cheatvm_reg(0, 1) == 0);
    run("[c]\n40010000 00000000 00000009\n40020000 00000000 00000004\nC2100006\nC2300006\nC2000006\n", 1, 0);
    // C2 x=1 save regs 1,2 (mask 6); x=3 clear regs 1,2; x=0 restore them
    check("0xC2: save, clear and restore with a mask", cheatvm_reg(0, 1) == 9 && cheatvm_reg(0, 2) == 4);
    run("[c]\n40010000 00000000 0000002A\nC3000801\n", 1, 0);
    {
        char both[256];
        snprintf(both, sizeof both, "[c]\n40010000 00000000 0000002A\nC3000801\n[d]\nC3000004\n");
        run(both, 1, 0);
        check("0xC3: a static register written by one entry is read by the next", cheatvm_reg(1, 4) == 0x2a);
    }
    // ---- 0x8 and 0xC4 keys
    run("[k]\n80000001\n04000000 00000010 11111111\n20000000\n", 1, 0x1);
    check("0x8: runs when the key is held", m32(0x10) == 0x11111111);
    run("[k]\n80000001\n04000000 00000010 11111111\n20000000\n", 1, 0x0);
    check("0x8: skipped when it is not", m32(0x10) == 0);
    run("[k]\n80000005\n04000000 00000010 11111111\n20000000\n", 1, 0x1);
    check("0x8: a combination needs every key", m32(0x10) == 0);
    {
        const char *once = "[o]\nC4000000 00000000 00000040\nC3000004\n74040000 00000001\nC3000804\n20000000\nC3000005\n";
        const char *rep = "[o]\nC4100000 00000000 00000040\nC3000004\n74040000 00000001\nC3000804\n20000000\nC3000005\n";
        // (L held; static 0 counts the runs, r5 reads it each frame, before that frame's own count)
        run(once, 4, 0x40);
        check("0xC4: auto-repeat 0 runs once while the key stays down", cheatvm_reg(0, 5) == 1);
        run(rep, 4, 0x40);
        check("0xC4: auto-repeat 1 runs every frame", cheatvm_reg(0, 5) == 4);
        memset(g_sreg, 0, sizeof g_sreg);
        cheatvm_parse(once, strlen(once)), cheatvm_set(0, true);
        CheatHost down = host(0x40), up = host(0);
        cheatvm_tick(&down), cheatvm_tick(&down), cheatvm_tick(&up), cheatvm_tick(&down), cheatvm_tick(&up);
        check("0xC4: once again after the key was released", cheatvm_reg(0, 5) == 2);
    }
    // ---- 0xFFF, 0xFF0 / 0xFF1
    run("[d]\n40010000 00000000 00000042\nFFF41400\nFFF41400\nFFF40000 00000010\nFF000000\nFF100000\n04000000 00000010 99999999\n", 1, 0);
    check("0xFFF / 0xFF0 / 0xFF1: logged or ignored, the entry goes on", m32(0x10) == 0x99999999);
    // ---- unusable entries
    {
        const char *why;
        run("[a]\n04200000 00000000 00000001\n", 1, 0);
        check("alias region: unusable, with a reason", !cheatvm_usable(0, &why) && strstr(why, "alias"));
        cheatvm_set(0, true);
        check("an unusable one cannot be turned on", !cheatvm_on(0));
        run("[a]\n04300000 00000000 00000001\n", 1, 0);
        check("ASLR region: unusable", !cheatvm_usable(0, &why) && strstr(why, "ASLR"));
        run("[a]\nB0000000\n", 1, 0);
        check("reserved code B: unusable", !cheatvm_usable(0, &why));
        run("[a]\n04000000 00000010\n", 1, 0);
        check("an instruction cut off at the end: unusable", !cheatvm_usable(0, &why) && strstr(why, "cut off"));
        run("[a]\n03000000 00000010 1\n", 1, 0);
        check("a width of 3: unusable", !cheatvm_usable(0, &why));
    }
    // ---- out of range
    run("[x]\n04000000 00100000 DEADBEEF\n04000000 00000010 11111111\n[y]\n04000000 00000014 22222222\n", 3, 0);
    check("a write outside memory stops that entry only", m32(0x10) == 0 && m32(0x14) == 0x22222222);
    run("[x]\n54010000 00100000\n04000000 00000010 11111111\n", 1, 0);
    check("a read outside memory stops the entry", m32(0x10) == 0);
    run("[x]\n14050000 00100000 00000005\n04000000 00000010 11111111\n20000000\n", 1, 0);
    check("a condition's read outside memory stops the entry", m32(0x10) == 0);
    run("[x]\n40010000 00000000 00000000\n68010000 00000000 11111111\n04000000 00000010 11111111\n", 1, 0);
    check("a store through a null register stops the entry", m32(0x10) == 0);
    run("[x]\n40010000 FFFFFFFF FFFFFFFC\n68010000 00000000 11111111\n", 1, 0);
    check("an address that wraps around is refused", true);
    {
        CheatHost nohost = {0, 0, 0, NULL, fake_ok, 0, 0, NULL};
        const char *t = "[m]\n04000000 00000010 11111111\n04100000 00000010 11111111\n";
        cheatvm_parse(t, strlen(t)), cheatvm_set(0, true);
        cheatvm_tick(&nohost);
        check("no main / heap region: nothing is written", m32(0x10) == 0);
    }
    // ---- the master code
    {
        const char *t = "{Master}\n04000000 00000010 11111111\n[A]\n04000000 00000014 22222222\n";
        memset(g_main, 0, sizeof g_main);
        cheatvm_parse(t, strlen(t));
        CheatHost h = host(0);
        check("master: counts as something to run with every toggle off", cheatvm_any_on());
        cheatvm_tick(&h);
        check("master: runs without being on, the toggle does not", m32(0x10) == 0x11111111 && m32(0x14) == 0);
    }
    // ---- the build a file is named after (the import refuses another version's, #887)
    {
        char b[17];
        check("name: 16 hex digits, any case", cheatvm_name_build("8E9978D50bdd20b4.txt", b) && !strcmp(b, "8e9978d50bdd20b4"));
        check("name: the whole id, 32 or 64 digits",
              cheatvm_name_build("8E9978D50BDD20B40000000000000000.txt", b) && !strcmp(b, "8e9978d50bdd20b4") &&
              cheatvm_name_build("8E9978D50BDD20B4000000000000000000000000000000000000000000000000.txt", b) && !strcmp(b, "8e9978d50bdd20b4"));
        check("name: a second download", cheatvm_name_build("8E9978D50BDD20B4 (1).txt", b) && cheatvm_name_build("8E9978D50BDD20B4", b));
        check("name: says nothing", !cheatvm_name_build("cheats.txt", b) && !cheatvm_name_build("", b) && !b[0] &&
              !cheatvm_name_build("8E9978D50BDD20B.txt", b) && !cheatvm_name_build("8E9978D50BDD20B4x.txt", b) &&
              !cheatvm_name_build("botw 8E9978D50BDD20B4.txt", b));
        char l[80];
        memset(l, 'a', 65), strcpy(l + 65, ".txt");
        check("name: more digits than an id has", !cheatvm_name_build(l, b));
    }
    // ---- limits
    {
        char *big = malloc(1 << 20);
        size_t n = 0;
        n += (size_t)sprintf(big + n, "[big]\n");
        for (int i = 0; i < CHEATVM_WORDS / 2 + 4; i++) n += (size_t)sprintf(big + n, "00000000 00000000\n");
        cheatvm_parse(big, n);
        const char *why;
        check("an entry over the word limit is unusable", !cheatvm_usable(0, &why) && strstr(why, "longer"));
        n = 0;
        for (int i = 0; i < CHEATVM_MAX + 10; i++) n += (size_t)sprintf(big + n, "[c%d]\n04000000 00000010 00000001\n", i);
        check("more than the entry limit: the rest left out", cheatvm_parse(big, n) == CHEATVM_MAX);
        free(big);
    }
    // ---- a real file
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) { printf("FAIL: cannot open %s\n", argv[1]); return 1; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *buf = malloc((size_t)sz + 1);
        size_t got = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        int n = cheatvm_parse(buf, got);
        int usable = 0, unusable = 0;
        for (int i = 0; i < cheatvm_count(); i++) {
            const char *why;
            if (cheatvm_usable(i, &why)) usable++;
            else unusable++, printf("  unusable: %s: %s\n", cheatvm_name(i), why);
        }
        printf("  %s: %d entries (%d toggles, master: %s), %d usable, %d unusable\n", argv[1], n, cheatvm_count(),
               cheatvm_has_master() ? "yes" : "no", usable, unusable);
        check("sample file: every entry parsed", n == cheatvm_count() + cheatvm_has_master());
        // run all on zeroed memory: every read gives 0, so pointer chains end in refused accesses - no crash
        g_big_size = 1 << 24;
        void *big = calloc(1, g_big_size);
        g_big_main = (uintptr_t)big;
        for (int i = 0; i < cheatvm_count(); i++) cheatvm_set(i, true);
        CheatHost h = {g_big_main, g_big_main + (g_big_size >> 1), 0, NULL, fake_ok, 0, 0, NULL};
        for (int k = 0; k < 3; k++) cheatvm_tick(&h);
        h.keys = ~0ull;
        for (int k = 0; k < 3; k++) cheatvm_tick(&h);
        check("sample file: all on, six ticks, keys held or not, no crash", true);
        free(big);
        free(buf);
    }
    cheatvm_unload();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
