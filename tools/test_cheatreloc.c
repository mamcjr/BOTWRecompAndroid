// Host tests of runtime/cheatreloc.c (main offsets found in another version's main by the code around them) and of
// cheatvm_relocate (cheat entries rewritten by them), on synthetic ARM64 images. Run: tools/test_cheatreloc.sh
#define _GNU_SOURCE
#define CHEATVM_TEST 1
#include <unistd.h>
#include "../runtime/cheatvm.c"
#include "../runtime/cheatreloc.c"

static int g_fail, g_pass;
static void check(const char *name, bool ok) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    ok ? g_pass++ : g_fail++;
}

static uint32_t g_rng = 12345;
static uint32_t rnd(void) { return g_rng = g_rng * 1664525u + 1013904223u; }
static uint32_t noise(void) { return 0xD2800000u | (rnd() & 0x1FFFFF); }   // MOVZ: nothing the compare leaves out
static uint32_t adrp(int rd, uint64_t pc, uint64_t target) {
    int64_t pages = (int64_t)(target >> 12) - (int64_t)(pc >> 12);
    uint32_t imm = (uint32_t)pages & 0x1FFFFF;
    return 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | (uint32_t)rd;
}
static uint32_t add_imm(int rd, int rn, unsigned imm12) { return 0x91000000u | imm12 << 10 | (uint32_t)rn << 5 | (uint32_t)rd; }
static uint32_t ldr_x(int rt, int rn, unsigned imm12) { return 0xF9400000u | imm12 << 10 | (uint32_t)rn << 5 | (uint32_t)rt; }
static uint32_t bl(int64_t words) { return 0x94000000u | ((uint32_t)words & 0x3FFFFFF); }

typedef struct { uint32_t *w; size_t n, cap; } Code;
static void emit(Code *c, uint32_t w) {
    if (c->n == c->cap) c->cap = c->cap ? c->cap * 2 : 1024, c->w = realloc(c->w, c->cap * 4);
    c->w[c->n++] = w;
}
static void emit_noise(Code *c, int n) { while (n--) emit(c, noise()); }
// A place that computes `target`: 6 instructions of its own noise, ADRP + ADD (or LDR), a BL whose distance differs
// per version, then noise
static void site(Code *c, uint32_t seed, uint64_t target, bool via_ldr, int64_t bl_words) {
    uint32_t keep = g_rng;
    g_rng = seed;
    emit_noise(c, 6);
    uint64_t pc = c->n * 4;
    emit(c, adrp(8, pc, target));
    emit(c, via_ldr ? ldr_x(0, 8, (unsigned)((target & 0xFFF) >> 3)) : add_imm(9, 8, (unsigned)(target & 0xFFF)));
    emit(c, bl(bl_words));
    emit_noise(c, 8);
    g_rng = keep;
}

// An image: text from c, then a read-only part and a data part, bss after it
static RelocImage image(const Code *c, uint64_t data_end, uint64_t bss_end) {
    RelocImage im;
    memset(&im, 0, sizeof im);
    im.text_size = c->n * 4;
    im.len = data_end;
    im.size = bss_end;
    im.p = calloc(1, data_end + 16);
    memcpy(im.p, c->w, c->n * 4);
    return im;
}

int main(void) {
    const uint64_t X1 = 0x1234560, X2 = 0x2000008, X3 = 0x2000100, X5 = 0x1500000, BSS = 0x3000000;
    // ---- the old version
    Code oc = {0};
    emit_noise(&oc, 100);
    site(&oc, 11, X1, false, 20), site(&oc, 12, X1, false, 70), site(&oc, 13, X1, true, 5);
    emit_noise(&oc, 50);
    site(&oc, 21, X2, true, 33);
    site(&oc, 22, X2 + 0, false, 34);  // (X2 + 0 by ADD: the same address by another way)
    emit_noise(&oc, 30);
    site(&oc, 31, X5, false, 9), site(&oc, 31, X5, false, 9);  // (the same place twice: not unique)
    size_t code_at = oc.n * 4;
    emit_noise(&oc, 40);
    RelocImage old = image(&oc, 0x2000200, 0x3000100);
    // ---- the new one: 300 more instructions in front, data and rodata moved by 0x3000, the BLs' distances changed
    Code nc = {0};
    emit_noise(&nc, 400);
    site(&nc, 11, X1 + 0x3000, false, 99), site(&nc, 12, X1 + 0x3000, false, 98), site(&nc, 13, X1 + 0x3000, true, 97);
    emit_noise(&nc, 50);
    site(&nc, 21, X2 + 0x3000, true, 1), site(&nc, 22, X2 + 0x3000, false, 2);
    emit_noise(&nc, 30);
    site(&nc, 31, X5 + 0x3000, false, 9), site(&nc, 31, X5 + 0x3000, false, 9);
    size_t ncode_at = nc.n * 4;
    {   // (the same code as at code_at in the old version: its 16 instructions at X4)
        g_rng = 777;
        for (int i = 0; i < 60; i++) emit(&nc, noise());
    }
    // the old version's code at X4 = code_at must be findable: copy the new window over a known place
    uint32_t odd[RELOC_WIN];
    for (int i = 0; i < RELOC_WIN; i++) odd[i] = oc.w[code_at / 4 + i];
    for (int i = 0; i < RELOC_WIN; i++) nc.w[ncode_at / 4 + 8 + i] = odd[i];
    RelocImage nw = image(&nc, 0x2003200, 0x3003100);

    RelocSig sg[6] = {{.off = X1}, {.off = X2}, {.off = X3}, {.off = X5}, {.off = code_at}, {.off = BSS + 0x500000}};
    reloc_signatures(&old, sg, 6);
    check("signatures: X1 has windows", sg[0].kind == 2 && sg[0].nsites == 3);
    check("signatures: X2 has windows", sg[1].kind == 2 && sg[1].nsites == 2);
    check("signatures: an address nothing computes has none, with a reason", sg[2].kind == 0 && strstr(sg[2].why, "no code"));
    check("signatures: windows that are twice in the old code are left out", sg[3].kind == 0 && strstr(sg[3].why, "isn't unique"));
    check("signatures: code window", sg[4].kind == 1 && sg[4].nsites == 1);
    check("signatures: past the module", sg[5].kind == 0 && strstr(sg[5].why, "outside"));

    RelocMove mv[6];
    reloc_resolve(&nw, sg, mv, 6);
    check("resolve: X1 moved by 0x3000", mv[0].ok && mv[0].to == X1 + 0x3000);
    check("resolve: X2 (an LDR and an ADD) moved by 0x3000", mv[1].ok && mv[1].to == X2 + 0x3000);
    check("resolve: nothing to look up by", !mv[2].ok && mv[2].why[0]);
    check("resolve: not unique", !mv[3].ok);
    check("resolve: code window found at its new place", mv[4].ok && mv[4].to == ncode_at + 8 * 4);
    check("resolve: outside", !mv[5].ok);

    // ---- records on disk
    {
        char path[] = "/tmp/relocsigsXXXXXX";
        int fd = mkstemp(path);
        close(fd);
        check("sigs file: written and read back", reloc_sigs_write(path, 99, sg, 6));
        int n = 0;
        RelocSig *back = reloc_sigs_read(path, 99, &n);
        bool same = back && n == 6;
        for (int i = 0; same && i < 6; i++)
            same = back[i].off == sg[i].off && back[i].kind == sg[i].kind && back[i].nsites == sg[i].nsites &&
                   (!sg[i].nsites || !memcmp(back[i].site, sg[i].site, (size_t)sg[i].nsites * sizeof sg[i].site[0]));
        check("sigs file: the same signatures", same);
        RelocMove *m2 = NULL;
        reloc_resolve(&nw, back, (m2 = calloc(6, sizeof *m2)), 6);
        check("sigs file: resolves the same as the originals", m2[0].ok && m2[0].to == mv[0].to && m2[4].to == mv[4].to);
        free(m2), free(back);
        check("sigs file: another cheat file's hash is refused", !reloc_sigs_read(path, 100, &n));
        check("moves file: round trip", reloc_moves_write(path, 7, mv, 6));
        RelocMove *mb = reloc_moves_read(path, 7, &n);
        check("moves file: contents", mb && n == 6 && mb[0].ok && mb[0].to == mv[0].to && !mb[2].ok && !strcmp(mb[2].why, mv[2].why));
        free(mb);
        remove(path);
    }

    // ---- disagreeing places, and a place that is gone
    {
        Code dc = {0};
        emit_noise(&dc, 400);
        site(&dc, 11, X1 + 0x3000, false, 99), site(&dc, 12, X1 + 0x4000, false, 98), site(&dc, 13, X1 + 0x3000, true, 97);
        emit_noise(&dc, 100);
        RelocImage dw = image(&dc, 0x2003200, 0x3003100);
        RelocMove m1[2];
        reloc_resolve(&dw, sg, m1, 2);
        check("resolve: places that disagree are not moved", !m1[0].ok && strstr(m1[0].why, "different"));
        check("resolve: code gone from the new version", !m1[1].ok && strstr(m1[1].why, "isn't in this version"));
        Code one = {0};
        emit_noise(&one, 400);
        site(&one, 11, X1 + 0x3000, false, 99);  // (one of three places left)
        emit_noise(&one, 100);
        RelocImage ow = image(&one, 0x2003200, 0x3003100);
        reloc_resolve(&ow, sg, m1, 1);
        check("resolve: one place of three isn't enough", !m1[0].ok && strstr(m1[0].why, "only one"));
        reloc_free(&dw), reloc_free(&ow);
        free(dc.w), free(one.w);
    }

    // ---- an NSO read (uncompressed segments, and a literal-only LZ4 block for the text)
    {
        char path[] = "/tmp/relocnsoXXXXXX";
        int fd = mkstemp(path);
        uint8_t file[0x400] = {0};
        memcpy(file, "NSO0", 4);
        uint32_t flags = 1, seg[3][3] = {{0x100, 0, 64}, {0x200, 0x1000, 16}, {0x300, 0x2000, 16}}, bss = 0x800, cs[3] = {66, 16, 16};
        memcpy(file + 0xC, &flags, 4);
        for (int i = 0; i < 3; i++) memcpy(file + 0x10 + 0x10 * i, seg[i], 12), memcpy(file + 0x60 + 4 * i, &cs[i], 4);
        memcpy(file + 0x3C, &bss, 4);
        for (int i = 0; i < 32; i++) file[0x40 + i] = (uint8_t)(0xA0 + i);
        file[0x100] = 0xF0, file[0x101] = 49;  // LZ4: a token of 15 literals, 49 more, then the 64 literal bytes
        for (int i = 0; i < 64; i++) file[0x102 + i] = (uint8_t)i;
        file[0x200] = 1, file[0x201] = 2, file[0x300] = 9, file[0x301] = 8;
        FILE *f = fopen(path, "wb");
        fwrite(file, 1, sizeof file, f);
        fclose(f);
        close(fd);
        RelocImage im;
        bool ok = reloc_nso_load(path, &im);
        check("nso: loads", ok);
        check("nso: text decompressed, rodata and data placed", ok && im.p[5] == 5 && im.p[63] == 63 && im.p[0x1000] == 1 && im.p[0x2000] == 9);
        check("nso: sizes and build id", ok && im.text_size == 64 && im.len == 0x2010 && im.size == 0x3000 && im.build_id[0] == 0xA0);
        if (ok) reloc_free(&im);
        remove(path);
    }

    // ---- cheat entries rewritten by the moves
    {
        const char *t =
            "[Fixed]\n04000000 01234560 00000001\n"                        // X1 (main, fixed, 4-byte store)
            "[Chain]\n580F0000 02000008\n58011000 00000020\n04010000 00000000 00000005\n"  // X2 loaded, then a pointer's field
            "[Heap]\n04100000 00000040 00000001\n"                         // a fixed heap address
            "[Lost]\n04000000 02000100 00000001\n"                         // X3: no code found it
            "[Both]\n04000000 01234560 00000001\n04000000 02000100 00000001\n"
            "[Plain]\n40000000 00000000 00000001\n"                        // no memory at all
            "[Reg]\n40010000 00000000 00000008\n04010000 00000000 00000005\n"; // main + a register only
        cheatvm_parse(t, strlen(t));
        uint64_t offs[16];
        int no = cheatvm_main_offsets(offs, 16);
        check("offsets: the distinct fixed main addresses, ascending", no == 3 && offs[0] == X1 && offs[1] == X2 && offs[2] == X3);
        CheatMove cm[3] = {{X1, X1 + 0x3000, true, ""}, {X2, X2 + 0x3000, true, ""}, {X3, 0, false, "no code that uses it was found in the old version"}};
        cheatvm_relocate(cm, 3);
        const char *why;
        check("relocate: a plain main address moved, the word rewritten", cheatvm_usable(0, &why) && cheatvm_moved(0) == 1 &&
                  g_c[0].code[0] == 0x04000000 && g_c[0].code[1] == X1 + 0x3000);
        check("relocate: a pointer chain: moved, flagged as unchecked", cheatvm_usable(1, &why) && cheatvm_moved(1) == 2 &&
                  g_c[1].code[1] == X2 + 0x3000 && g_c[1].code[3] == 0x20);
        check("relocate: a fixed heap address can't", !cheatvm_usable(2, &why) && strstr(why, "heap"));
        check("relocate: a main address that wasn't found: unusable with its offset and reason", !cheatvm_usable(3, &why) &&
                  strstr(why, "main+0x2000100") && strstr(why, "no code"));
        check("relocate: one lost address makes the entry unusable", !cheatvm_usable(4, &why));
        check("relocate: an entry with no memory is left as it was", cheatvm_usable(5, &why) && cheatvm_moved(5) == 0);
        check("relocate: nothing to check it by", !cheatvm_usable(6, &why) && strstr(why, "nothing in it"));
        // the 0xA store and C0 / FFF compares: the fixed forms are found, and the words rewritten
        const char *t2 = "[A]\nA4000400 01234560\nC0410000 01234560\nFFF40000 01234560\n";
        cheatvm_parse(t2, strlen(t2));
        no = cheatvm_main_offsets(offs, 16);
        check("offsets: found in 0xA (fixed form) and 0xC0 / 0xFFF", no == 1 && offs[0] == X1);
        CheatMove one = {X1, 0x2345678, true, ""};
        cheatvm_relocate(&one, 1);
        check("relocate: those words rewritten too", cheatvm_usable(0, &why) && g_c[0].code[1] == 0x2345678 && g_c[0].code[3] == 0x2345678 &&
                  g_c[0].code[5] == 0x2345678);
    }
    reloc_free(&old), reloc_free(&nw);
    free(oc.w), free(nc.w);
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
