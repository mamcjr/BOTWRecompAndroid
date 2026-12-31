// Cheat files: the parser and the virtual machine (runtime/cheatvm.h). Written from the public description of the
// Action Replay style format Atmosphere's cheat manager documents (docs/features/cheats.md), not from its code.
//
// A file is a list of entries: "[Name]" (a toggle, off at start) or "{Name}" (the master code: always runs, only as
// the first entry), each followed by lines of hex words. Entries run once per game frame, in file order, each on its
// own registers (16 general, 16 to save into) - only the 0x80 static registers outlive a run and are shared.
//
// An instruction is decoded by its first word's opcode, never found by scanning for a terminator, so a conditional
// can be skipped over exactly and blocks nest. Everything is checked before the entry first runs (a code this VM
// can't run, a region it has no meaning for, a word missing at the end) and the entry is then unusable, with a reason.
#include "cheatvm.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CHEATVM_TEST
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define CHEATVM_ENSURE() ((void)0)
static bool g_test_code_ok = true;
#define CODE_OK() g_test_code_ok
#else
#include <dirent.h>
#include <pthread.h>

#include <sys/stat.h>

#include "cheatreloc.h"
#include "kernel.h"
#include "paths.h"
#include "rt.h"
#define CODE_OK() native_on()
#endif

#define CV_LOGS 20            // log lines (debug codes, parse notes) per entry
#define CV_STEPS 100000       // instructions one entry may run in a frame (a loop that doesn't end is stopped)
#define CV_STATIC 0x80

typedef struct {
    char name[CHEATVM_NAME];
    uint32_t *code;
    int n;
    bool master, too_long;
    _Atomic bool on;
    bool usable;
    const char *why;          // (static text, or whybuf)
    char whybuf[128];
    bool in_text;             // it changes the game's code (cheatvm_mark_code): Native mode only
    int moved;                // 0 as written, 1 moved, 2 moved with pointer offsets unchecked (cheatvm_moved)
    bool err_logged, pause_logged, stub_logged;
    unsigned logs;
    uint8_t latch[CHEATVM_WORDS / 8];  // (C4 once-only: the word's key mask matched the last time it ran)
    uint64_t last_r[16];
} Cheat;

static Cheat g_c[CHEATVM_MAX];
static int g_n;                // entries, the master code (index 0) included
static uint64_t g_sreg[CV_STATIC];

static int pub(int i) { return i + (g_n && g_c[0].master); }  // (toggle i -> entry)

static int nyb(uint32_t w, int i) { return (int)((w >> (28 - 4 * i)) & 0xf); }
static uint64_t wmask(int t) { return t >= 8 ? ~0ull : (1ull << (8 * t)) - 1; }
static bool width_ok(int t) { return t == 1 || t == 2 || t == 4 || t == 8; }
static uint64_t addr_hi(uint32_t w0, uint32_t w1) { return ((uint64_t)(w0 & 0xff) << 32) | w1; }  // ("00AA AAAAAAAA": 40 bits)
static uint64_t addr_hi4(uint32_t w0, uint32_t w1) { return ((uint64_t)(w0 & 0xf) << 32) | w1; }  // (one nybble over the word)

static bool is_cond_begin(uint32_t w) {
    uint32_t top = w >> 28, b = w >> 24;
    return top == 1 || top == 8 || b == 0xc0 || b == 0xc4;
}

// How many words the instruction at p takes; 0 and *why when it is one this VM can't run or runs off the end of the
// entry. Regions are checked by region_of_insn.
static int insn_len(const uint32_t *p, int avail, const char **why) {
    uint32_t w = p[0];
    int len = 0, t = nyb(w, 1);
    *why = "";
    switch (w >> 28) {
    case 0x0: if (!width_ok(t)) { *why = "a width that is not 1, 2, 4 or 8"; return 0; } len = t == 8 ? 4 : 3; break;
    case 0x1:
        if (!width_ok(t) || nyb(w, 3) < 1 || nyb(w, 3) > 6 || nyb(w, 4) > 1) { *why = "a bad conditional"; return 0; }
        len = t == 8 ? 4 : 3;
        break;
    case 0x2: if (nyb(w, 1) > 1) { *why = "a bad end of block"; return 0; } len = 1; break;
    case 0x3: if (nyb(w, 1) > 1) { *why = "a bad loop"; return 0; } len = nyb(w, 1) ? 1 : 2; break;
    case 0x4: len = 3; break;
    case 0x5: if (!width_ok(t) || nyb(w, 4) > 3) { *why = "a bad register load"; return 0; } len = 2; break;
    case 0x6: if (!width_ok(t)) { *why = "a width that is not 1, 2, 4 or 8"; return 0; } len = 3; break;
    case 0x7: if (!width_ok(t) || nyb(w, 4) > 4) { *why = "a bad arithmetic code"; return 0; } len = 2; break;
    case 0x8: len = 1; break;
    case 0x9: {
        int c = nyb(w, 2);
        if (!width_ok(t) || c > 13 || nyb(w, 5) > 1 || (c >= 10 && t != 4 && t != 8)) { *why = "a bad arithmetic code"; return 0; }
        len = nyb(w, 5) ? (t == 8 ? 3 : 2) : 1;
        break;
    }
    case 0xa: if (!width_ok(nyb(w, 1)) || nyb(w, 5) > 5) { *why = "a bad register store"; return 0; }
        len = (nyb(w, 5) == 2 || nyb(w, 5) == 4 || nyb(w, 5) == 5) ? 2 : 1;
        break;
    case 0xc:
        switch (w >> 24) {
        case 0xc0: {
            int x = nyb(w, 5), c = nyb(w, 3);
            if (!width_ok(nyb(w, 2)) || c < 1 || c > 6 || x > 5) { *why = "a bad register conditional"; return 0; }
            len = x == 0 || x == 2 ? 2 : x == 4 ? (nyb(w, 2) == 8 ? 3 : 2) : 1;
            break;
        }
        case 0xc1: if (nyb(w, 6) > 3) { *why = "a bad register save"; return 0; } len = 1; break;
        case 0xc2: if (nyb(w, 2) > 3) { *why = "a bad register save"; return 0; } len = 1; break;
        case 0xc3: len = 1; break;
        case 0xc4: len = 3; break;
        default: *why = "a code this port doesn't have"; return 0;
        }
        break;
    case 0xf:
        if ((w >> 20) == 0xff0 || (w >> 20) == 0xff1) { len = 1; break; }
        if ((w >> 20) == 0xfff) {
            int x = nyb(w, 5);
            if (!width_ok(nyb(w, 3)) || x > 4) { *why = "a bad debug log"; return 0; }
            len = x == 0 || x == 2 ? 2 : 1;
            break;
        }
        *why = "a code this port doesn't have";
        return 0;
    default: *why = "a code this port doesn't have"; return 0;
    }
    if (len > avail) { *why = "an instruction cut off at the end"; return 0; }
    return len;
}

// The memory region an instruction names, -1 if none (4 = non-relative)
static int region_of_insn(const uint32_t *p) {
    uint32_t w = p[0];
    switch (w >> 28) {
    case 0x0: case 0x1: return nyb(w, 2);
    case 0x5: return nyb(w, 4) == 0 || nyb(w, 4) == 3 ? nyb(w, 2) : -1;
    case 0xa: return nyb(w, 5) >= 3 ? nyb(w, 6) : -1;
    case 0xc: if ((w >> 24) == 0xc0 && nyb(w, 5) <= 1) return nyb(w, 6); return -1;
    case 0xf: if ((w >> 20) == 0xfff && nyb(w, 5) <= 1) return nyb(w, 6); return -1;
    }
    return -1;
}

static void validate(Cheat *c) {
    c->usable = true;
    c->why = "";
    if (!c->n) { c->usable = false; c->why = "it has no codes"; return; }
    for (int pc = 0; pc < c->n;) {
        const char *why;
        int len = insn_len(c->code + pc, c->n - pc, &why);
        if (!len) {
            c->usable = false, c->why = c->whybuf;
            snprintf(c->whybuf, sizeof c->whybuf, "it has %s (word %d)", why, pc);
            return;
        }
        int m = region_of_insn(c->code + pc);
        if (m == 2 || m == 3) {
            c->usable = false;
            c->why = m == 2 ? "it uses the alias memory region, which this port doesn't have"
                            : "it uses the ASLR memory region, which this port doesn't have";
            return;
        }
        if (m > 4) {
            c->usable = false, c->why = c->whybuf;
            snprintf(c->whybuf, sizeof c->whybuf, "it names memory region %d (word %d)", m, pc);
            return;
        }
        pc += len;
    }
}

// ---- parsing
static bool parse_words(const char *s, uint32_t *out, int max, int *n) {  // a line of hex words; false: not one
    *n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        const char *e = s;
        uint32_t v = 0;
        while (isxdigit((unsigned char)*e)) {
            if (e - s >= 8) return false;
            v = v << 4 | (uint32_t)(isdigit((unsigned char)*e) ? *e - '0' : (tolower((unsigned char)*e) - 'a' + 10));
            e++;
        }
        if (e == s || (*e && *e != ' ' && *e != '\t')) return false;
        if (*n == max) return false;
        out[(*n)++] = v;
        s = e;
    }
    return true;
}

static void code_disown(void);
void cheatvm_unload(void) {
    code_disown();
    for (int i = 0; i < g_n; i++) free(g_c[i].code);
    memset(g_c, 0, sizeof g_c);
    memset(g_sreg, 0, sizeof g_sreg);
    g_n = 0;
}

int cheatvm_parse(const char *text, size_t len) {
    cheatvm_unload();
    Cheat *cur = NULL;
    int lineno = 0, bad = 0, dropped = 0;
    bool skipping = false;  // (the body of an entry that was left out)
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
        char line[512];
        lineno++;
        if (ll >= sizeof line) ll = sizeof line - 1;
        memcpy(line, p, ll), line[ll] = 0;
        p = nl ? nl + 1 : end;
        char *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r' || (unsigned char)*s == 0xef) s++;  // (a UTF-8 mark: 0xef 0xbb 0xbf)
        if ((unsigned char)s[0] == 0xbb && (unsigned char)s[1] == 0xbf) s += 2;
        for (char *e = s + strlen(s); e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'); e--) e[-1] = 0;
        if (!*s) continue;
        if (*s == '[' || *s == '{') {
            char close = *s == '[' ? ']' : '}';
            char *e = strchr(s + 1, close);
            if (!e) { if (bad++ < 8) LOG("[cheatvm] line %d: a name with no %c: left out\n", lineno, close); cur = NULL, skipping = true; continue; }
            *e = 0;
            bool master = *s == '{';
            skipping = false;
            cur = NULL;
            if (g_n == CHEATVM_MAX) { if (!dropped++) LOG("[cheatvm] more than %d entries: the rest are left out\n", CHEATVM_MAX); skipping = true; continue; }
            if (master && g_n) { LOG("[cheatvm] line %d: {%s} is not the first entry: left out\n", lineno, s + 1); skipping = true; continue; }
            cur = &g_c[g_n++];
            cur->master = master;
            snprintf(cur->name, sizeof cur->name, "%s", s + 1);
            continue;
        }
        if (skipping) continue;
        uint32_t w[64];
        int nw;
        if (!parse_words(s, w, 64, &nw)) { if (bad++ < 8) LOG("[cheatvm] line %d: not hex words: left out\n", lineno); continue; }
        if (!cur) { if (bad++ < 8) LOG("[cheatvm] line %d: codes before any [name]: left out\n", lineno); continue; }
        if (cur->too_long || cur->n + nw > CHEATVM_WORDS) { cur->too_long = true; continue; }
        if (!cur->code) cur->code = malloc(CHEATVM_WORDS * sizeof(uint32_t));
        if (!cur->code) continue;
        memcpy(cur->code + cur->n, w, (size_t)nw * 4);
        cur->n += nw;
    }
    if (bad > 8) LOG("[cheatvm] %d lines in all were left out\n", bad);
    int usable = 0;
    for (int i = 0; i < g_n; i++) {
        Cheat *c = &g_c[i];
        if (c->too_long) {
            c->usable = false, c->why = "it is longer than this port runs";
        } else {
            validate(c);
        }
        usable += c->usable;
        if (!c->usable) LOG("[cheatvm] %s: unusable: %s\n", c->name, c->why);
    }
    LOG("[cheatvm] %d entries, %d usable%s\n", g_n, usable, g_n && g_c[0].master ? ", with a master code" : "");
    return g_n;
}

bool cheatvm_has_master(void) { return g_n && g_c[0].master; }

// ---- moving a file made for another game version (cheatvm.h)
// What a memory instruction addresses: a fixed number in a region (AK_FIXED), a region plus a register (AK_REG), or
// a register alone, a pointer the cheat loaded (AK_PTR). hi: the address's high bits are the low 8 or 4 bits of the
// first word.
enum { AK_NONE, AK_FIXED, AK_REG, AK_PTR };
typedef struct { int kind, region, hi; } Access;

// Registers some instruction of the entry may leave at other than 0 (a bit each). Every run starts with all of them at 0,
// so an address that adds one of the others is a fixed number: "040B0000 <offset> <value>", R11 never written, is how
// many cheat files write to the code (#887).
static unsigned regs_set(const Cheat *c) {
    unsigned set = 0;
    for (int pc = 0; pc < c->n;) {
        const char *why;
        const uint32_t *p = c->code + pc;
        uint32_t w = p[0];
        int len = insn_len(p, c->n - pc, &why);
        if (!len) return 0xffff;
        pc += len;
        switch (w >> 28) {
        case 0x3: case 0x4: case 0x5: case 0x7: case 0x9: set |= 1u << nyb(w, 3); break;
        case 0x6: case 0xa: if (nyb(w, 4)) set |= 1u << nyb(w, 3); break;
        case 0xc:
            if (w >> 24 == 0xc1 && nyb(w, 6) == 0) set |= 1u << nyb(w, 3);
            if (w >> 24 == 0xc2 && nyb(w, 2) == 0) set |= w & 0xffff;
            if (w >> 24 == 0xc3) set |= 1u << nyb(w, 7);
            break;
        }
    }
    return set;
}

// (set: regs_set of the entry p is in)
static Access access_of(const uint32_t *p, unsigned set) {
    uint32_t w = p[0];
    int x;
    #define ADDS(r) ((set >> nyb(w, r) & 1) ? AK_REG : AK_FIXED)
    switch (w >> 28) {
    case 0x0: return (Access){nyb(w, 3) ? ADDS(3) : AK_FIXED, nyb(w, 2), 8};
    case 0x1: return (Access){nyb(w, 4) == 1 ? ADDS(5) : AK_FIXED, nyb(w, 2), 8};
    case 0x5: x = nyb(w, 4); return (Access){x == 0 ? AK_FIXED : x == 3 ? ADDS(5) : AK_PTR, nyb(w, 2), 8};
    case 0x6: return (Access){AK_PTR, -1, 0};
    case 0xa:
        x = nyb(w, 5);
        if (x <= 2) return (Access){AK_PTR, -1, 0};
        return (Access){x == 4 ? AK_FIXED : x == 5 ? ADDS(3) : AK_REG, nyb(w, 6), 4};
    case 0xc:
        if ((w >> 24) != 0xc0) break;
        x = nyb(w, 5);
        return x > 3 ? (Access){AK_NONE, -1, 0} : (Access){x == 0 ? AK_FIXED : x == 1 ? AK_REG : AK_PTR, nyb(w, 6), 4};
    case 0xf:
        if ((w >> 20) != 0xfff) break;
        x = nyb(w, 5);
        return x > 3 ? (Access){AK_NONE, -1, 0} : (Access){x == 0 ? AK_FIXED : x == 1 ? AK_REG : AK_PTR, nyb(w, 6), 4};
    }
    #undef ADDS
    return (Access){AK_NONE, -1, 0};
}

static uint64_t fixed_get(const uint32_t *p, const Access *a) {
    return ((uint64_t)(p[0] & (a->hi == 8 ? 0xffu : 0xfu)) << 32) | p[1];
}
static bool fixed_set(uint32_t *p, const Access *a, uint64_t v) {
    if (v >> (a->hi == 8 ? 40 : 36)) return false;
    p[0] = (p[0] & ~(a->hi == 8 ? 0xffu : 0xfu)) | (uint32_t)(v >> 32);
    p[1] = (uint32_t)v;
    return true;
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

int cheatvm_main_offsets(uint64_t *out, int max) {
    int n = 0;
    for (int i = 0; i < g_n; i++) {
        const Cheat *c = &g_c[i];
        unsigned set = regs_set(c);
        for (int pc = 0; pc < c->n;) {
            const char *why;
            int len = insn_len(c->code + pc, c->n - pc, &why);
            if (!len) break;
            Access a = access_of(c->code + pc, set);
            if (a.kind == AK_FIXED && a.region == 0 && n < max) out[n++] = fixed_get(c->code + pc, &a);
            pc += len;
        }
    }
    qsort(out, (size_t)n, sizeof *out, u64_cmp);
    int k = 0;
    for (int i = 0; i < n; i++)
        if (!k || out[i] != out[k - 1]) out[k++] = out[i];
    return k;
}

void cheatvm_relocate(const CheatMove *mv, int nm) {
    for (int i = 0; i < g_n; i++) {
        Cheat *c = &g_c[i];
        if (!c->usable) continue;
        int mapped = 0, accesses = 0;
        unsigned set = regs_set(c);
        bool ptr = false;
        const char *fail = NULL;
        uint64_t fail_at = 0;
        for (int pc = 0; pc < c->n && !fail;) {
            const char *why;
            int len = insn_len(c->code + pc, c->n - pc, &why);
            Access a = access_of(c->code + pc, set);
            if (a.kind != AK_NONE) accesses++;
            if (a.kind == AK_PTR || a.kind == AK_REG) ptr = true;
            if (a.kind == AK_FIXED && (a.region == 1 || a.region == 4)) {
                fail = a.region == 1 ? "it writes or reads a fixed heap address, which can't be matched between versions"
                                     : "it uses a fixed absolute address, which can't be matched between versions";
            } else if (a.kind == AK_FIXED && a.region == 0) {
                uint64_t off = fixed_get(c->code + pc, &a);
                int lo = 0, hi = nm;
                while (lo < hi) {
                    int mid = (lo + hi) / 2;
                    if (mv[mid].from < off) lo = mid + 1; else hi = mid;
                }
                if (lo == nm || mv[lo].from != off) { fail = "its address wasn't looked for in the other version"; fail_at = off; }
                else if (!mv[lo].ok) { fail = mv[lo].why && *mv[lo].why ? mv[lo].why : "its address wasn't found in this version"; fail_at = off; }
                else if (!fixed_set(c->code + pc, &a, mv[lo].to)) { fail = "its new address doesn't fit in the code"; fail_at = off; }
                else mapped++;
            }
            pc += len;
        }
        if (!fail && accesses && !mapped) fail = "nothing in it can be checked against this version's code";
        if (fail) {
            c->usable = false, c->why = c->whybuf;
            if (fail_at) snprintf(c->whybuf, sizeof c->whybuf, "main+0x%llx: %s", (unsigned long long)fail_at, fail);
            else snprintf(c->whybuf, sizeof c->whybuf, "%s", fail);
            c->moved = 0;
        } else {
            c->moved = mapped ? (ptr ? 2 : 1) : 0;
        }
    }
}

// ---- the game's code (cheatvm.h). A site: an instruction some cheat changed, with the game's own there. A claim: what one
// entry wants at a site; the last to write one wins (seq), and its going leaves the one before it in charge.
typedef struct { uint64_t at; uint32_t orig; } CodeSite;
typedef struct { uint64_t at, seq; uint32_t want; int owner; } CodeClaim;
#ifndef CODE_SITES
#define CODE_SITES 1024
#define CODE_TICK 512  // instructions one entry may change
#endif
#define CODE_CLAIMS (CODE_SITES * 2)
static CodeSite g_site[CODE_SITES];
static CodeClaim g_claim[CODE_CLAIMS];
static int g_nsite, g_nclaim;
static uint64_t g_seq;
static bool g_code_told;  // (the host couldn't change the code: said once, tried again each time)

static bool in_code(const CheatHost *h, uint64_t a, uint64_t n) {
    return h->code_write && a >= h->code_lo && n <= h->code_hi - h->code_lo && a <= h->code_hi - n;
}
static bool is_jump(uint32_t w) { return (w & 0x7c000000u) == 0x14000000u; }  // (b, bl)
// (it reaches code or data by its distance from here: b, bl, adr, adrp, ldr from the code)
static bool is_relative(uint32_t w) { return is_jump(w) || (w & 0x1f000000u) == 0x10000000u || (w & 0x3b000000u) == 0x18000000u; }
static int64_t jump_by(uint32_t w) { return ((int64_t)(w & 0x3ffffffu) - (w & 0x2000000u ? 0x4000000 : 0)) * 4; }
static int site_find(uint64_t at) {
    for (int i = 0; i < g_nsite; i++) if (g_site[i].at == at) return i;
    return -1;
}
static uint32_t code_mem(uint64_t at) { return __atomic_load_n((const uint32_t *)(uintptr_t)at, __ATOMIC_RELAXED); }
static const CodeClaim *claim_top(uint64_t at) {
    const CodeClaim *top = NULL;
    for (int i = 0; i < g_nclaim; i++) if (g_claim[i].at == at && (!top || g_claim[i].seq > top->seq)) top = &g_claim[i];
    return top;
}
static CodeClaim *claim_of(uint64_t at, int owner) {
    for (int i = 0; i < g_nclaim; i++) if (g_claim[i].at == at && g_claim[i].owner == owner) return &g_claim[i];
    return NULL;
}

// Brings the code to what the claims want (own: to the game's own, the claims kept). The game's instructions first, on
// their own, so nothing a cheat asks for can keep them out; of these the jumps first, of the cheats' the jumps last (what
// a jump leads to is there while it is).
static void code_commit(const CheatHost *h, bool own) {
    static CheatWord w[CODE_SITES];
    for (int part = 0; part < 2; part++) {
        int n = 0;
        for (int jumps = 1; jumps >= 0; jumps--)
            for (int i = 0; i < g_nsite; i++) {
                const CodeClaim *c = own ? NULL : claim_top(g_site[i].at);
                uint32_t now = code_mem(g_site[i].at), want = c ? c->want : g_site[i].orig;
                if (now == want || (want == g_site[i].orig) != (part == 0)) continue;
                if ((part == 0 ? is_jump(now) : !is_jump(want)) == (jumps == 1)) w[n++] = (CheatWord){g_site[i].at, want};
            }
        if (n && (!h->code_write || !h->code_write(h->user, w, n)) && !g_code_told) {
            g_code_told = true;
            LOG("[cheatvm] the game's code can't be changed now: %d instructions left as they are\n", n);
        }
    }
    int k = 0;
    for (int i = 0; i < g_nsite; i++)
        if (claim_top(g_site[i].at) || code_mem(g_site[i].at) != g_site[i].orig) g_site[k++] = g_site[i];
    g_nsite = k;
}
void cheatvm_code_restore(const CheatHost *h) { code_commit(h, true); }
int cheatvm_code_words(void) {
    int n = 0;
    for (int i = 0; i < g_nsite; i++) n += code_mem(g_site[i].at) != g_site[i].orig;
    return n;
}
void cheatvm_code_forget(void) { g_nsite = g_nclaim = 0, g_code_told = false; }
static void code_disown(void) { g_nclaim = 0; }  // (the entries go: the next tick puts the game's instructions back)

void cheatvm_mark_code(uint64_t text) {
    for (int i = 0; i < g_n; i++) {
        Cheat *c = &g_c[i];
        unsigned set = regs_set(c);
        for (int pc = 0; pc < c->n && c->usable;) {
            const char *why, *fail = NULL;
            const uint32_t *p = c->code + pc;
            int len = insn_len(p, c->n - pc, &why), t = nyb(p[0], 1);
            Access a = access_of(p, set);
            pc += len;
            bool store = p[0] >> 28 == 0 || p[0] >> 28 == 0xa;
            uint64_t at = a.kind == AK_FIXED && a.region == 0 ? fixed_get(p, &a) : text;
            if (!store || at >= text) continue;
            c->in_text = true;
            for (int i = 0; p[0] >> 28 == 0 && t >= 4 && !(at & 3) && i < t / 4 && !fail; i++) {
                uint32_t word = p[t == 8 ? 3 - i : 2];  // (8 bytes: the high half is written first in the file)
                if (c->moved && is_relative(word)) fail = "it holds an instruction made for the other game version";
                else if (is_jump(word) && at + 4u * (unsigned)i + (uint64_t)jump_by(word) >= text) fail = "it jumps to a place where no code can run";
            }
            if (fail) c->usable = false, c->why = fail;
        }
    }
}

// ---- the VM
typedef struct {
    Cheat *c;
    const CheatHost *h;
    uint64_t r[16], saved[16];
    int lstart[16];
    uint64_t lcount[16];
    CheatWord *code;  // [CODE_TICK]: this run's changes to the code, kept only if the entry gets to its end
    int ncode;
    const char *code_why;  // why a change to the code was refused
} Vm;

static bool vm_base(const Vm *v, int m, uint64_t *b) {
    switch (m) {
    case 0: *b = v->h->main_base; return *b != 0;
    case 1: *b = v->h->heap_base; return *b != 0;
    case 4: *b = 0; return true;
    }
    return false;
}

// (an instruction as the cheats have left it so far, in the code yet or not)
static uint32_t code_word(const Vm *v, uint64_t at) {
    for (int i = v->ncode - 1; i >= 0; i--) if (v->code[i].addr == at) return v->code[i].word;
    const CodeClaim *c = claim_top(at);
    int s = c ? -1 : site_find(at);
    return c ? c->want : s >= 0 ? g_site[s].orig : code_mem(at);
}
static bool vm_read(const Vm *v, uint64_t a, int w, uint64_t *out) {
    if (a + (uint64_t)w < a || !v->h->ok(v->h->user, a, (uint64_t)w, false)) return false;
    uint64_t x = 0;
    if (in_code(v->h, a, (uint64_t)w))
        for (int i = 0; i < w; i++) x |= (uint64_t)(code_word(v, (a + (uint64_t)i) & ~3ull) >> ((a + (uint64_t)i) & 3) * 8 & 0xff) << i * 8;
    else memcpy(&x, (const void *)(uintptr_t)a, (size_t)w);
    *out = x;
    return true;
}
static bool vm_write_code(Vm *v, uint64_t a, int w, uint64_t x) {
    for (uint64_t at = a & ~3ull; at < a + (uint64_t)w; at += 4) {
        uint32_t word = code_word(v, at);
        // The runtime's own (native.c sends the instruction to a stub outside the game's code: a system call, a fix):
        // it stays. A cheat that puts the game's instructions back would take it out.
        int s = site_find(at);
        uint32_t orig = s >= 0 ? g_site[s].orig : code_mem(at);
        if (is_jump(orig) && !in_code(v->h, at + (uint64_t)jump_by(orig), 4)) {
            if (!v->c->stub_logged) LOG("[cheatvm] %s: the instruction at main+%llx is this port's own: left as it is\n", v->c->name,
                                        (unsigned long long)(at - v->h->main_base));
            v->c->stub_logged = true;
            continue;
        }
        for (int b = 0; b < 4; b++) {
            uint64_t p = at + (uint64_t)b;
            if (p >= a && p < a + (uint64_t)w) word = (word & ~(0xffu << b * 8)) | (uint32_t)(x >> (p - a) * 8 & 0xff) << b * 8;
        }
        if (is_jump(word) && !in_code(v->h, at + (uint64_t)jump_by(word), 4)) return v->code_why = "it jumps to a place where no code can run", false;
        int k = 0;
        while (k < v->ncode && v->code[k].addr != at) k++;
        if (k == CODE_TICK) return v->code_why = "it changes more instructions than this port keeps", false;
        if (k == v->ncode) v->ncode++;
        v->code[k] = (CheatWord){at, word};
    }
    return true;
}
static bool code_keep(const Vm *v) {  // (the entry ran to its end: all of its changes, or none if there is no room)
    int owner = (int)(v->c - g_c), sites = 0, claims = 0;
    for (int i = 0; i < v->ncode; i++) {
        bool s = site_find(v->code[i].addr) >= 0;
        if (!s && code_mem(v->code[i].addr) == v->code[i].word) continue;  // (the game's own instruction: nothing to change)
        sites += !s, claims += !claim_of(v->code[i].addr, owner);
    }
    if (g_nsite + sites > CODE_SITES || g_nclaim + claims > CODE_CLAIMS) return false;
    if (v->ncode) g_seq++;
    for (int i = 0; i < v->ncode; i++) {
        uint64_t at = v->code[i].addr;
        if (site_find(at) < 0) {
            if (code_mem(at) == v->code[i].word) continue;
            g_site[g_nsite++] = (CodeSite){at, code_mem(at)};
        }
        CodeClaim *c = claim_of(at, owner);
        if (!c) c = &g_claim[g_nclaim++];
        *c = (CodeClaim){at, g_seq, v->code[i].word, owner};
    }
    return true;
}
static bool vm_write(Vm *v, uint64_t a, int w, uint64_t x) {
    if (a + (uint64_t)w >= a && in_code(v->h, a, (uint64_t)w)) return vm_write_code(v, a, w, x);
    if (a + (uint64_t)w < a || !v->h->ok(v->h->user, a, (uint64_t)w, true)) return false;
    memcpy((void *)(uintptr_t)a, &x, (size_t)w);
    return true;
}

static uint64_t arith(int t, int op, uint64_t a, uint64_t b) {
    uint64_t m = wmask(t), bits = (uint64_t)t * 8;
    a &= m, b &= m;
    uint64_t r = 0;
    switch (op) {
    case 0: r = a + b; break;
    case 1: r = a - b; break;
    case 2: r = a * b; break;
    case 3: r = b >= bits ? 0 : a << b; break;
    case 4: r = b >= bits ? 0 : a >> b; break;
    case 5: r = a & b; break;
    case 6: r = a | b; break;
    case 7: r = ~a; break;
    case 8: r = a ^ b; break;
    case 9: r = a; break;
    default:  // 10-13: float add, sub, mul, div (4: single, 8: double)
        if (t == 4) {
            float x, y, z;
            uint32_t xa = (uint32_t)a, xb = (uint32_t)b, xz;
            memcpy(&x, &xa, 4), memcpy(&y, &xb, 4);
            z = op == 10 ? x + y : op == 11 ? x - y : op == 12 ? x * y : x / y;
            memcpy(&xz, &z, 4);
            r = xz;
        } else {
            double x, y, z;
            memcpy(&x, &a, 8), memcpy(&y, &b, 8);
            z = op == 10 ? x + y : op == 11 ? x - y : op == 12 ? x * y : x / y;
            memcpy(&r, &z, 8);
        }
    }
    return r & m;
}

static bool compare(int cond, uint64_t a, uint64_t b) {
    switch (cond) {
    case 1: return a > b;
    case 2: return a >= b;
    case 3: return a < b;
    case 4: return a <= b;
    case 5: return a == b;
    default: return a != b;
    }
}

// From the word at pc (just after a conditional's begin): the matching End (or, when else_ok, Else), nested blocks
// skipped whole. -1: none before the entry ends.
static int skip_block(const Cheat *c, int pc, bool else_ok) {
    int depth = 0;
    while (pc < c->n) {
        const char *why;
        int len = insn_len(c->code + pc, c->n - pc, &why);
        uint32_t w = c->code[pc];
        if (!len) return -1;
        if (is_cond_begin(w)) depth++;
        else if (w >> 28 == 2) {
            if (nyb(w, 1) == 0) {
                if (!depth) return pc;
                depth--;
            } else if (!depth && else_ok) {
                return pc;
            }
        }
        pc += len;
    }
    return -1;
}

static int skip_loop(const Cheat *c, int pc) {  // the end of the loop that began just before pc
    int depth = 0;
    while (pc < c->n) {
        const char *why;
        int len = insn_len(c->code + pc, c->n - pc, &why);
        uint32_t w = c->code[pc];
        if (!len) return -1;
        if (w >> 28 == 3) {
            if (nyb(w, 1) == 0) depth++;
            else if (!depth) return pc;
            else depth--;
        }
        pc += len;
    }
    return -1;
}

#define FAIL(...) do { err = 1; snprintf(msg, sizeof msg, __VA_ARGS__); goto done; } while (0)

static void run_cheat(Cheat *c, const CheatHost *h) {
    Vm v;
    memset(&v, 0, sizeof v);
    static CheatWord code[CODE_TICK];  // (one entry runs at a time)
    v.c = c, v.h = h, v.code = code;
    for (int i = 0; i < 16; i++) v.lstart[i] = -1;
    int pc = 0, depth = 0, steps = 0, err = 0;
    char msg[160] = "";
    while (pc < c->n) {
        if (++steps > CV_STEPS) FAIL("ran more than %d instructions in a frame (a loop that does not end?)", CV_STEPS);
        const char *why;
        int len = insn_len(c->code + pc, c->n - pc, &why);
        const uint32_t *p = c->code + pc;
        uint32_t w = p[0], w1 = len > 1 ? p[1] : 0, w2 = len > 2 ? p[2] : 0, w3 = len > 3 ? p[3] : 0;
        int t = nyb(w, 1), at = pc;
        uint64_t base = 0, a, x;
        pc += len;
        switch (w >> 28) {
        case 0x0:
            if (!vm_base(&v, nyb(w, 2), &base)) FAIL("word %d: a memory region it can't map", at);
            a = base + v.r[nyb(w, 3)] + addr_hi(w, w1);
            x = t == 8 ? ((uint64_t)w2 << 32 | w3) : w2;
            if (!vm_write(&v, a, t, x)) FAIL("word %d: a write of %d bytes at %llx outside the game's memory", at, t, (unsigned long long)a);
            break;
        case 0x1: {
            if (!vm_base(&v, nyb(w, 2), &base)) FAIL("word %d: a memory region it can't map", at);
            a = base + (nyb(w, 4) == 1 ? v.r[nyb(w, 5)] : 0) + addr_hi(w, w1);
            if (!vm_read(&v, a, t, &x)) FAIL("word %d: a read of %d bytes at %llx outside the game's memory", at, t, (unsigned long long)a);
            uint64_t val = t == 8 ? ((uint64_t)w2 << 32 | w3) : w2;
            if (compare(nyb(w, 3), x, val & wmask(t))) depth++;
            else {
                int e = skip_block(c, pc, true);
                if (e < 0) goto done;
                pc = e + 1;
                if (nyb(c->code[e], 1) == 1) depth++;  // (an Else: its branch runs)
            }
            break;
        }
        case 0x2:
            if (nyb(w, 1) == 0) { if (depth) depth--; }
            else if (depth) {  // (Else reached by running the first branch: skip to its End)
                int e = skip_block(c, pc, false);
                if (e < 0) goto done;
                pc = e + 1, depth--;
            }
            break;
        case 0x3:
            if (t == 0) {
                int r = nyb(w, 3);
                if (!w1) {
                    int e = skip_loop(c, pc);
                    if (e < 0) goto done;
                    pc = e + 1;
                } else {
                    v.r[r] = 0, v.lstart[r] = pc, v.lcount[r] = w1;
                }
            } else {
                int r = nyb(w, 3);
                if (v.lstart[r] >= 0 && ++v.r[r] < v.lcount[r]) pc = v.lstart[r];
            }
            break;
        case 0x4: v.r[nyb(w, 3)] = (uint64_t)w1 << 32 | w2; break;
        case 0x5: {
            int mode = nyb(w, 4), rd = nyb(w, 3);
            if (mode == 0 || mode == 3) {
                if (!vm_base(&v, nyb(w, 2), &base)) FAIL("word %d: a memory region it can't map", at);
                a = base + (mode == 3 ? v.r[nyb(w, 5)] : 0) + addr_hi(w, w1);
            } else {
                a = v.r[mode == 1 ? rd : nyb(w, 5)] + addr_hi(w, w1);
            }
            if (!vm_read(&v, a, t, &x)) FAIL("word %d: a read of %d bytes at %llx outside the game's memory", at, t, (unsigned long long)a);
            v.r[rd] = x;
            break;
        }
        case 0x6: {
            int rb = nyb(w, 3);
            a = v.r[rb] + (nyb(w, 5) ? v.r[nyb(w, 6)] : 0);
            x = (uint64_t)w1 << 32 | w2;
            if (!vm_write(&v, a, t, x)) FAIL("word %d: a write of %d bytes at %llx outside the game's memory", at, t, (unsigned long long)a);
            if (nyb(w, 4)) v.r[rb] += (uint64_t)t;
            break;
        }
        case 0x7: v.r[nyb(w, 3)] = arith(t, nyb(w, 4), v.r[nyb(w, 3)], w1); break;
        case 0x8:
            if (((w & 0x0fffffff) & ~h->keys) == 0) depth++;
            else {
                int e = skip_block(c, pc, true);
                if (e < 0) goto done;
                pc = e + 1;
                if (nyb(c->code[e], 1) == 1) depth++;
            }
            break;
        case 0x9: {
            int op = nyb(w, 2), rd = nyb(w, 3), rs = nyb(w, 4);
            uint64_t rhs = nyb(w, 5) ? (t == 8 ? ((uint64_t)w1 << 32 | w2) : w1) : v.r[nyb(w, 6)];
            v.r[rd] = arith(t, op, v.r[rs], rhs);
            break;
        }
        case 0xa: {
            int rs = nyb(w, 2), rb = nyb(w, 3), o = nyb(w, 5), xr = nyb(w, 6);
            uint64_t fixed = ((uint64_t)nyb(w, 7) << 32) | w1;
            switch (o) {
            case 0: a = v.r[rb]; break;
            case 1: a = v.r[rb] + v.r[xr]; break;
            case 2: a = v.r[rb] + fixed; break;
            default:
                if (!vm_base(&v, xr, &base)) FAIL("word %d: a memory region it can't map", at);
                a = o == 3 ? base + v.r[rb] : o == 4 ? base + fixed : base + fixed + v.r[rb];
            }
            if (!vm_write(&v, a, t, v.r[rs])) FAIL("word %d: a write of %d bytes at %llx outside the game's memory", at, t, (unsigned long long)a);
            if (nyb(w, 4)) v.r[rb] += (uint64_t)t;
            break;
        }
        case 0xc:
            switch (w >> 24) {
            case 0xc0: {
                int tw = nyb(w, 2), cond = nyb(w, 3), rs = nyb(w, 4), xt = nyb(w, 5);
                uint64_t rhs = 0;
                bool ok = true;
                switch (xt) {
                case 0: case 1:
                    if (!vm_base(&v, nyb(w, 6), &base)) FAIL("word %d: a memory region it can't map", at);
                    a = base + (xt == 0 ? addr_hi4(w, w1) : v.r[nyb(w, 7)]);
                    ok = vm_read(&v, a, tw, &rhs);
                    break;
                case 2: case 3:
                    a = v.r[nyb(w, 6)] + (xt == 2 ? addr_hi4(w, w1) : v.r[nyb(w, 7)]);
                    ok = vm_read(&v, a, tw, &rhs);
                    break;
                case 4: rhs = tw == 8 ? ((uint64_t)w1 << 32 | w2) : w1; break;
                default: rhs = v.r[nyb(w, 6)]; break;
                }
                if (!ok) FAIL("word %d: a read of %d bytes at %llx outside the game's memory", at, tw, (unsigned long long)a);
                if (compare(cond, v.r[rs] & wmask(tw), rhs & wmask(tw))) depth++;
                else {
                    int e = skip_block(c, pc, true);
                    if (e < 0) goto done;
                    pc = e + 1;
                    if (nyb(c->code[e], 1) == 1) depth++;
                }
                break;
            }
            case 0xc1: {
                int d = nyb(w, 3), s = nyb(w, 5);
                switch (nyb(w, 6)) {
                case 0: v.r[d] = v.saved[s]; break;
                case 1: v.saved[d] = v.r[s]; break;
                case 2: v.saved[d] = 0; break;
                default: v.r[d] = 0;
                }
                break;
            }
            case 0xc2:
                for (int i = 0; i < 16; i++) {
                    if (!(w >> i & 1)) continue;
                    switch (nyb(w, 2)) {
                    case 0: v.r[i] = v.saved[i]; break;
                    case 1: v.saved[i] = v.r[i]; break;
                    case 2: v.saved[i] = 0; break;
                    default: v.r[i] = 0;
                    }
                }
                break;
            case 0xc3: {
                int sr = (int)(w >> 4 & 0xff), rr = nyb(w, 7);
                if (sr < CV_STATIC) v.r[rr] = g_sreg[sr];
                else if (sr - CV_STATIC < CV_STATIC) g_sreg[sr - CV_STATIC] = v.r[rr];
                break;
            }
            default: {  // C4: the keys, with auto-repeat
                uint64_t mask = (uint64_t)w1 << 32 | w2;
                bool held = (mask & ~h->keys) == 0 && mask, run;
                bool repeat = nyb(w, 2) != 0;
                uint8_t bit = (uint8_t)(1u << (at & 7));
                bool was = c->latch[at >> 3] & bit;
                run = held && (repeat || !was);
                if (held) c->latch[at >> 3] |= bit;
                else c->latch[at >> 3] &= (uint8_t)~bit;
                if (run) depth++;
                else {
                    int e = skip_block(c, pc, true);
                    if (e < 0) goto done;
                    pc = e + 1;
                    if (nyb(c->code[e], 1) == 1) depth++;
                }
            }
            }
            break;
        default:  // F: pause / resume (nothing to pause here) and the debug log
            if ((w >> 20) == 0xfff) {
                int tw = nyb(w, 3), id = nyb(w, 4), xt = nyb(w, 5);
                bool ok = true;
                a = 0;
                switch (xt) {
                case 0: case 1:
                    if (!vm_base(&v, nyb(w, 6), &base)) FAIL("word %d: a memory region it can't map", at);
                    a = base + (xt == 0 ? addr_hi4(w, w1) : v.r[nyb(w, 7)]);
                    ok = vm_read(&v, a, tw, &x);
                    break;
                case 2: case 3:
                    a = v.r[nyb(w, 6)] + (xt == 2 ? addr_hi4(w, w1) : v.r[nyb(w, 7)]);
                    ok = vm_read(&v, a, tw, &x);
                    break;
                default: x = v.r[nyb(w, 6)] & wmask(tw);
                }
                if (!ok) FAIL("word %d: a read of %d bytes at %llx outside the game's memory", at, tw, (unsigned long long)a);
                if (c->logs < CV_LOGS) {
                    c->logs++;
                    LOG("[cheatvm] %s: log %d = %llx (%d bytes%s)\n", c->name, id, (unsigned long long)x, tw, xt == 4 ? ", a register" : "");
                }
            } else if (!c->pause_logged) {
                c->pause_logged = true;
                LOG("[cheatvm] %s: pause / resume process: nothing to do here\n", c->name);
            }
            break;
        }
    }
done:
    if (v.code_why) snprintf(msg, sizeof msg, "%s", v.code_why);
    if (!err && !code_keep(&v)) err = 1, snprintf(msg, sizeof msg, "the cheats that are on change more instructions than this port keeps");
    memcpy(c->last_r, v.r, sizeof c->last_r);
    if (err && !c->err_logged) {
        c->err_logged = true;
        LOG("[cheatvm] %s: %s: stopped for this frame (logged once)\n", c->name, msg);
    }
}

static bool running(const Cheat *c) { return c->usable && (!c->in_text || CODE_OK()) && (c->master || atomic_load(&c->on)); }
void cheatvm_tick(const CheatHost *h) {
    int k = 0;
    for (int i = 0; i < g_nclaim; i++)  // (an entry turned off: what it changed goes)
        if (running(&g_c[g_claim[i].owner])) g_claim[k++] = g_claim[i];
    g_nclaim = k;
    for (int i = 0; i < g_n; i++)
        if (running(&g_c[i])) run_cheat(&g_c[i], h);
    if (g_nsite) code_commit(h, false);
}

uint64_t cheatvm_reg(int i, int r) {
    int k = i < 0 ? 0 : pub(i);
    return k < g_n && r >= 0 && r < 16 ? g_c[k].last_r[r] : 0;
}

// The build id a file's name starts with ("0123456789ABCDEF.txt", or a browser's "0123456789ABCDEF (1).txt"). false: it
// starts with no 16 to 64 hex digits that stand on their own.
bool cheatvm_name_build(const char *file_name, char out[17]) {
    out[0] = 0;
    size_t n = 0;
    while (isxdigit((unsigned char)file_name[n])) n++;
    if (n < 16 || n > 64 || isalnum((unsigned char)file_name[n])) return false;
    for (int i = 0; i < 16; i++) out[i] = (char)tolower((unsigned char)file_name[i]);
    out[16] = 0;
    return true;
}

// ---- the runtime's side: which file, and the game's memory
#ifndef CHEATVM_TEST
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static char g_folder[1100], g_file[1400], g_bid[17], g_moved_from[16];
static _Atomic bool g_loaded;
static pthread_mutex_t g_run = PTHREAD_MUTEX_INITIALIZER;  // (an entry running in cheatvm_frame / the file read again)
static void ensure_load(void);
#define CHEATVM_ENSURE() pthread_once(&g_once, ensure_load)

// The file for a build, found by name as the code mods' .ips are: the hex digits the same, case aside, with the
// zeros at the end off (other tools name them with 32 or 64 digits)
static bool name_matches(const char *file, const char *bid) {
    size_t l = strlen(file);
    if (l < 5 || file[l - 4] != '.' || tolower((unsigned char)file[l - 3]) != 't' || tolower((unsigned char)file[l - 2]) != 'x' ||
        tolower((unsigned char)file[l - 1]) != 't')
        return false;
    char a[80] = "", b[17];
    snprintf(a, sizeof a, "%.*s", (int)(l - 4), file);
    snprintf(b, sizeof b, "%s", bid);
    for (char *s = a; *s; s++) *s = (char)tolower((unsigned char)*s);
    for (size_t n = strlen(a); n && a[n - 1] == '0';) a[--n] = 0;
    for (size_t n = strlen(b); n && b[n - 1] == '0';) b[--n] = 0;
    return *a && !strcmp(a, b);
}

// The cheat file of a build in `folder`: its path in out, its text (malloc; free) - NULL when there is none or it can't be read
static char *read_cheat_file(const char *folder, const char *bid, char *out, size_t cap, size_t *len, bool quiet) {
    DIR *d = opendir(folder);
    if (!d) { if (!quiet) LOG("[cheatvm] no cheats folder (%s): looks for %s.txt there\n", folder, bid); return NULL; }
    char found[256] = "";
    struct dirent *e;
    while ((e = readdir(d)))
        if (name_matches(e->d_name, bid) && (!found[0] || strcmp(e->d_name, found) < 0)) snprintf(found, sizeof found, "%s", e->d_name);
    closedir(d);
    if (!found[0]) { if (!quiet) LOG("[cheatvm] no %s.txt in %s\n", bid, folder); return NULL; }
    snprintf(out, cap, "%s/%s", folder, found);
    FILE *f = fopen(out, "rb");
    long sz = 0;
    if (f && !fseek(f, 0, SEEK_END)) sz = ftell(f), fseek(f, 0, SEEK_SET);
    if (!f || sz < 0 || sz > (1 << 20)) {
        LOG("[cheatvm] %s: %s\n", out, f ? "bigger than 1 MB: left out" : "cannot be opened");
        if (f) fclose(f);
        return NULL;
    }
    char *buf = malloc((size_t)sz + 1);
    size_t got = buf ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (!buf) return NULL;
    buf[got] = 0;
    *len = got;
    return buf;
}

// ---- a file made for another game version (runtime/cheatreloc.h). Records live in <cheats>/.reloc/: <build>.sig (what
// the code around each main offset of a cheat file looks like: made while the file's own version is the one that runs,
// or from its main on this device) and <this build>-from-<that build>.map (where each offset is in this version, or why
// it isn't), both tied to a hash of the cheat file, so a changed file is looked up again.
#define RELOC_NEW_MAIN "extracted/exefs/main"

static void reloc_dir(const char *folder, char *out, size_t cap) {
    snprintf(out, cap, "%s/.reloc", folder);
    mkdir(out, 0755);
}

static bool bid_hex8(const uint8_t *id, char *out) {
    for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02x", id[i]);
    return true;
}

// The signatures of `offs` from the main at `main_path`, which must be the build `bid8`; NULL when it isn't there or isn't that build
static RelocSig *sigs_from_main(const char *main_path, const uint8_t *bid8, const uint64_t *offs, int n) {
    RelocImage im;
    if (!reloc_nso_load(main_path, &im)) return NULL;
    RelocSig *sg = NULL;
    if (!memcmp(im.build_id, bid8, 8) && (sg = calloc((size_t)(n ? n : 1), sizeof *sg))) {
        for (int i = 0; i < n; i++) sg[i].off = offs[i];
        reloc_signatures(&im, sg, n);
    }
    reloc_free(&im);
    return sg;
}

// A cheat file of this build that is read: its signatures are written down for a later update (the file's version may be
// gone from the device by then)
static void record_signatures(const char *text, size_t len) {
    uint64_t offs[2048];
    int no = cheatvm_main_offsets(offs, 2048);
    char dir[1200], path[1300];
    reloc_dir(g_folder, dir, sizeof dir);
    snprintf(path, sizeof path, "%s/%s.sig", dir, g_bid);
    uint64_t hash = reloc_hash(text, len);
    int ns = 0;
    RelocSig *have = reloc_sigs_read(path, hash, &ns);
    bool fresh = have && ns == no;
    for (int i = 0; fresh && i < no; i++) fresh = have[i].off == offs[i];
    free(have);
    if (fresh) return;
    RelocSig *sg = sigs_from_main(RELOC_NEW_MAIN, g_main_build_id, offs, no);
    if (!sg) { LOG("[cheatvm] signatures for %s not recorded: main isn't readable\n", g_bid); return; }
    int ok = 0;
    for (int i = 0; i < no; i++) ok += sg[i].nsites > 0;
    reloc_sigs_write(path, hash, sg, no);
    LOG("[cheatvm] signatures of %d main offsets recorded (%d with code to find them by)\n", no, ok);
    free(sg);
}

// This build has no file: one made for another version of the game, moved here. false: none could be.
static bool move_from_other_version(void) {
    static const int vers[] = {100, 160, 182, 190};
    int me = rt_game_version(), order[4], no = 0;
    for (int i = 0; i < 4; i++)
        if (vers[i] != me) order[no++] = vers[i];
    for (int a = 0; a < no; a++)  // (the nearest version first)
        for (int b = a + 1; b < no; b++)
            if (abs(order[b] - me) < abs(order[a] - me)) { int t = order[a]; order[a] = order[b], order[b] = t; }
    for (int vi = 0; vi < no; vi++) {
        int v = order[vi];
        uint8_t id8[8];
        char root[1100], folder[1200], bid[17], path[1400];
        if (!game_build_id_of_version(v, id8) || !rt_version_root(v, root, sizeof root)) continue;
        bid_hex8(id8, bid);
        snprintf(folder, sizeof folder, "%s/cheats", root);
        size_t len = 0;
        char *text = read_cheat_file(folder, bid, path, sizeof path, &len, true);
        if (!text) continue;
        int n = cheatvm_parse(text, len);
        uint64_t offs[2048];
        int no2 = cheatvm_main_offsets(offs, 2048);
        uint64_t hash = reloc_hash(text, len);
        char dir[1200], map[1400], sig[1400];
        reloc_dir(g_folder, dir, sizeof dir);
        snprintf(map, sizeof map, "%s/%s-from-%s.map", dir, g_bid, bid);
        int nm = 0;
        RelocMove *mv = reloc_moves_read(map, hash, &nm);
        bool good = mv && nm == no2;
        for (int i = 0; good && i < no2; i++) good = mv[i].from == offs[i];
        if (!good) {
            free(mv), mv = NULL;
            char odir[1200];
            reloc_dir(folder, odir, sizeof odir);
            snprintf(sig, sizeof sig, "%s/%s.sig", odir, bid);
            int ns = 0;
            RelocSig *sg = reloc_sigs_read(sig, hash, &ns);
            good = sg && ns == no2;
            for (int i = 0; good && i < no2; i++) good = sg[i].off == offs[i];
            if (!good) {
                free(sg);
                char oldmain[1300];
                snprintf(oldmain, sizeof oldmain, "%s/" RELOC_NEW_MAIN, root);  // (the other version's own main)
                sg = sigs_from_main(oldmain, id8, offs, no2);
                if (sg) reloc_sigs_write(sig, hash, sg, no2);
            }
            if (!sg) { LOG("[cheatvm] %s: neither its main nor recorded signatures are on this device\n", path); free(text); cheatvm_unload(); continue; }
            RelocImage nw;
            if (!reloc_nso_load(RELOC_NEW_MAIN, &nw) || memcmp(nw.build_id, g_main_build_id, 8)) {
                LOG("[cheatvm] this version's main isn't readable: nothing moved\n");
                if (nw.p) reloc_free(&nw);
                free(sg), free(text), cheatvm_unload();
                return false;
            }
            mv = calloc((size_t)(no2 ? no2 : 1), sizeof *mv);
            if (mv) reloc_resolve(&nw, sg, mv, no2), reloc_moves_write(map, hash, mv, no2);
            reloc_free(&nw);
            free(sg);
            if (!mv) { free(text), cheatvm_unload(); return false; }
        }
        CheatMove *cm = calloc((size_t)(no2 ? no2 : 1), sizeof *cm);
        if (!cm) { free(mv), free(text), cheatvm_unload(); return false; }
        int found = 0;
        for (int i = 0; i < no2; i++) cm[i] = (CheatMove){mv[i].from, mv[i].to, mv[i].ok, mv[i].why}, found += mv[i].ok;
        cheatvm_relocate(cm, no2);
        cheatvm_mark_code(g_nmodules ? g_modules[0].text_size : 0);
        int usable = 0, moved = 0;
        for (int i = 0; i < g_n; i++) usable += g_c[i].usable, moved += g_c[i].moved != 0;
        LOG("[cheatvm] %d entries of %s moved from %s: %d usable (%d of them moved), %d offsets found of %d\n", n, path, bid, usable, moved,
            found, no2);
        for (int i = 0; i < g_n; i++)
            if (!g_c[i].usable) LOG("[cheatvm] %s: unusable here: %s\n", g_c[i].name, g_c[i].why);
        snprintf(g_file, sizeof g_file, "%s", path);
        snprintf(g_moved_from, sizeof g_moved_from, "%d.%d.%d", v / 100, v / 10 % 10, v % 10);
        free(cm), free(mv), free(text);
        atomic_store(&g_loaded, true);
        return true;
    }
    return false;
}

static void ensure_load(void) {
    const char *root = rt_data_root();
    snprintf(g_folder, sizeof g_folder, "%s/cheats", root ? root : ".");
    bool known = false;
    for (int i = 0; i < 8; i++) known |= g_main_build_id[i] != 0;
    if (!known) { g_bid[0] = 0; return; }
    bid_hex8(g_main_build_id, g_bid);
    size_t len = 0;
    char *buf = read_cheat_file(g_folder, g_bid, g_file, sizeof g_file, &len, false);
    if (!buf) {
        g_file[0] = 0;
        if (!move_from_other_version()) g_file[0] = 0;
        return;
    }
    int n = cheatvm_parse(buf, len);
    cheatvm_mark_code(g_nmodules ? g_modules[0].text_size : 0);
    int code = 0;
    for (int i = 0; i < g_n; i++) code += g_c[i].in_text;
    LOG("[cheatvm] %d cheats from %s, %d of them change the game's code%s\n", n - cheatvm_has_master(), g_file, code,
        code && !native_on() ? " (Native game code is off: not run)" : "");
    atomic_store(&g_loaded, true);
    record_signatures(buf, len);
    free(buf);
}

// (#735, #728) The file was replaced (the Cheats tab's Import cheat file): read again, so the list updates without a restart.
// Taken with cheatvm_frame's lock: the game's thread never runs an entry while the old ones are freed. The menu's thread
// calls this and is the one that lists the entries, so what it lists never changes under it. Every toggle starts off.
void cheatvm_reload(void) {
    CHEATVM_ENSURE();
    pthread_mutex_lock(&g_run);
    cheatvm_unload();
    atomic_store(&g_loaded, false);
    g_file[0] = g_moved_from[0] = 0;
    ensure_load();
    pthread_mutex_unlock(&g_run);
}

bool cheatvm_loaded(void) { CHEATVM_ENSURE(); return atomic_load(&g_loaded); }
const char *cheatvm_folder(void) { CHEATVM_ENSURE(); return g_folder; }
const char *cheatvm_build_id(void) { CHEATVM_ENSURE(); return g_bid; }
const char *cheatvm_file(void) { CHEATVM_ENSURE(); return g_file; }
int cheatvm_other_version(const char *file_name) {
    CHEATVM_ENSURE();
    char bid[17];
    if (!g_bid[0] || !cheatvm_name_build(file_name, bid) || !strcmp(bid, g_bid)) return -1;
    uint8_t id[8];
    for (int i = 0; i < 8; i++) {
        unsigned b = 0;
        sscanf(bid + 2 * i, "%2x", &b);
        id[i] = (uint8_t)b;
    }
    return game_version_of_build(id);
}
const char *cheatvm_moved_from(void) { CHEATVM_ENSURE(); return g_moved_from; }
#else
bool cheatvm_loaded(void) { return g_n > 0; }
const char *cheatvm_moved_from(void) { return ""; }
#endif

int cheatvm_count(void) { CHEATVM_ENSURE(); return g_n - (g_n && g_c[0].master); }
const char *cheatvm_name(int i) { CHEATVM_ENSURE(); return i >= 0 && i < cheatvm_count() ? g_c[pub(i)].name : ""; }
bool cheatvm_on(int i) { CHEATVM_ENSURE(); return i >= 0 && i < cheatvm_count() && atomic_load(&g_c[pub(i)].on); }
int cheatvm_moved(int i) { CHEATVM_ENSURE(); return i >= 0 && i < cheatvm_count() ? g_c[pub(i)].moved : 0; }
bool cheatvm_usable(int i, const char **why) {
    CHEATVM_ENSURE();
    if (i < 0 || i >= cheatvm_count()) { if (why) *why = ""; return false; }
    const Cheat *c = &g_c[pub(i)];
    if (why) *why = c->why;
    if (c->usable && c->in_text && !CODE_OK()) {
        if (why) *why = "it changes the game's code, which works only with Native game code (Video), after the game restarts";
        return false;
    }
    return c->usable;
}
void cheatvm_set(int i, bool on) {
    CHEATVM_ENSURE();
    if (i < 0 || i >= cheatvm_count()) return;
    Cheat *c = &g_c[pub(i)];
    if ((on && !cheatvm_usable(i, NULL)) || atomic_exchange(&c->on, on) == on) return;
    if (on) c->err_logged = false, c->pause_logged = false, memset(c->latch, 0, sizeof c->latch);
    LOG("[cheatvm] %s %s\n", c->name, on ? "on" : "off");
}
bool cheatvm_any_on(void) {
    CHEATVM_ENSURE();
    for (int i = 0; i < g_n; i++)
        if (g_c[i].usable && (g_c[i].master || atomic_load(&g_c[i].on))) return true;
    return false;
}

#ifndef CHEATVM_TEST
extern uint64_t input_buttons_now(void);  // runtime/hle/input.c: held now, Switch HID bit order
int kernel_data_regions(uint64_t *addr, uint64_t *size, int max);

// The ranges the game's memory is mapped in, once a frame: its modules, the heap, and the writable regions the kernel
// knows (mapped memory, module data). A module's code and read-only data can be read, not written (Native mode has
// them read-only; and in Recompiled mode a change there would do nothing).
typedef struct { uint64_t lo, hi; bool wr; } Range;
static Range g_range[160];
static int g_nrange;
static bool range_ok(void *u, uint64_t a, uint64_t n, bool write) {
    (void)u;
    uint64_t e = a + n;
    for (int i = 0; i < g_nrange; i++)
        if (a >= g_range[i].lo && e <= g_range[i].hi && (!write || g_range[i].wr)) return true;
    return false;
}

static bool code_write(void *u, const CheatWord *w, int n) { (void)u; return native_code_write(w, n); }
static CheatHost host_now(uint64_t heap) {
    CheatHost h = {g_nmodules ? g_modules[0].base : 0, heap ? HEAP_BASE : 0, input_buttons_now(), NULL, range_ok, 0, 0, NULL};
    if (g_nmodules && native_on())
        h.code_lo = g_modules[0].base + g_modules[0].text_off, h.code_hi = h.code_lo + g_modules[0].text_size, h.code_write = code_write;
    return h;
}
static uint64_t g_boot;  // (native_boot_count: a game started anew has its code loaded anew)
static void new_boot(void) {
    if (g_boot != native_boot_count()) g_boot = native_boot_count(), cheatvm_code_forget();
}

void cheatvm_pause(void) {
    if (!g_nsite) return;
    pthread_mutex_lock(&g_run);
    new_boot();
    CheatHost h = host_now(0);
    cheatvm_code_restore(&h);
    pthread_mutex_unlock(&g_run);
}

void cheatvm_frame(void) {
    if (!cheatvm_any_on() && !g_nsite) return;
    g_nrange = 0;
    for (int i = 0; i < g_nmodules && g_nrange < 8; i++) {
        const Module *m = &g_modules[i];
        uint64_t data = m->base + m->data_off;
        g_range[g_nrange++] = (Range){m->base, m->base + m->size, false};
        if (data < m->base + m->size) g_range[g_nrange++] = (Range){data, m->base + m->size, true};
    }
    uint64_t heap = kernel_heap_size();
    if (heap) g_range[g_nrange++] = (Range){HEAP_BASE, HEAP_BASE + heap, true};
    uint64_t a[128], s[128];
    int n = kernel_data_regions(a, s, 128);
    for (int i = 0; i < n && g_nrange < (int)(sizeof g_range / sizeof *g_range); i++)
        if (a[i] >= GUEST_LO && s[i] <= GUEST_HI - a[i]) g_range[g_nrange++] = (Range){a[i], a[i] + s[i], true};
    CheatHost h = host_now(heap);
    pthread_mutex_lock(&g_run);
    new_boot();
    cheatvm_tick(&h);
    pthread_mutex_unlock(&g_run);
}
#endif
