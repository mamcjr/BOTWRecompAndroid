// Moving cheat addresses between versions of the game's main (runtime/cheatreloc.h). Written for this port: the
// instruction shapes are Arm's public A64 encodings.
#include "cheatreloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- reading an NSO (the module file: header, then text / rodata / data, each LZ4-compressed or not)
static size_t lz4_block(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (s >= se) return (size_t)(d - dst);
                b = *s++, lit += b;
            } while (b == 255);
        }
        if (d + lit > de || s + lit > se) break;
        memcpy(d, s, lit);
        d += lit, s += lit;
        if (s + 2 > se) break;
        size_t off = s[0] | (size_t)s[1] << 8, ml = tok & 15;
        s += 2;
        if (ml == 15) {
            uint8_t b;
            do {
                if (s >= se) return (size_t)(d - dst);
                b = *s++, ml += b;
            } while (b == 255);
        }
        ml += 4;
        if (!off || off > (size_t)(d - dst) || d + ml > de) break;
        const uint8_t *m = d - off;
        while (ml--) *d++ = *m++;
    }
    return (size_t)(d - dst);
}

static inline uint32_t u32at(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

bool reloc_nso_load(const char *path, RelocImage *im) {
    memset(im, 0, sizeof *im);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t h[0x100];
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "NSO0", 4)) { fclose(f); return false; }
    uint32_t flags = u32at(h + 0xC), seg[3][3], csize[3];
    for (int i = 0; i < 3; i++) memcpy(seg[i], h + 0x10 + i * 0x10, 12), csize[i] = u32at(h + 0x60 + i * 4);
    uint32_t bss = u32at(h + 0x3C);
    uint64_t len = (uint64_t)seg[2][1] + seg[2][2];
    if (seg[0][1] != 0 || seg[1][1] < seg[0][1] + seg[0][2] || seg[2][1] < seg[1][1] + seg[1][2] || len > (1u << 29)) { fclose(f); return false; }
    uint8_t *img = calloc(1, (size_t)len + 16);
    bool ok = img != NULL;
    for (int i = 0; ok && i < 3; i++) {
        bool lz = flags >> i & 1;
        size_t n = lz ? csize[i] : seg[i][2];
        uint8_t *raw = malloc(n ? n : 1);
        ok = raw && !fseek(f, seg[i][0], SEEK_SET) && fread(raw, 1, n, f) == n;
        if (ok) ok = lz ? lz4_block(raw, n, img + seg[i][1], seg[i][2]) == seg[i][2] : (memcpy(img + seg[i][1], raw, n), true);
        free(raw);
    }
    fclose(f);
    if (!ok) { free(img); return false; }
    im->p = img, im->len = len, im->text_size = seg[0][2];
    im->size = ((uint64_t)seg[2][1] + seg[2][2] + bss + 0xFFF) & ~0xFFFull;
    memcpy(im->build_id, h + 0x40, 32);
    return true;
}

void reloc_free(RelocImage *im) { free(im->p), memset(im, 0, sizeof *im); }

// ---- A64 shapes
static inline uint32_t ld(const RelocImage *im, uint64_t i) { return u32at(im->p + i * 4); }
static inline uint64_t ninstr(const RelocImage *im) { return (im->text_size < im->len ? im->text_size : im->len) / 4; }
static inline bool is_adrp(uint32_t w) { return (w & 0x9F000000) == 0x90000000; }

static uint64_t adrp_page(uint32_t w, uint64_t pc) {
    int64_t imm = (int64_t)((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3));
    if (imm & 0x100000) imm -= 0x200000;
    return (pc & ~0xFFFull) + (uint64_t)(imm * 0x1000);
}

// w uses register rd (loaded by an ADRP of `page`) as the base of an ADD or a load / store with an unsigned offset:
// the address it makes. *clobber: it overwrites rd (the page address is gone after it).
static bool use_of(uint32_t w, uint64_t page, int rd, uint64_t *t, bool *clobber) {
    int rn = (int)(w >> 5 & 31);
    if (rn != rd) return false;
    if ((w & 0xFF800000) == 0x91000000) {
        *t = page + ((uint64_t)(w >> 10 & 0xFFF) << ((w >> 22 & 1) ? 12 : 0));
        *clobber = (int)(w & 31) == rd;
        return true;
    }
    if ((w & 0x3B000000) == 0x39000000) {
        int size = (int)(w >> 30), v = (int)(w >> 26 & 1), opc = (int)(w >> 22 & 3), scale = size;
        if (v && size == 0 && (opc & 2)) scale = 4;
        *t = page + ((uint64_t)(w >> 10 & 0xFFF) << scale);
        *clobber = !v && opc != 0 && (int)(w & 31) == rd;
        return true;
    }
    return false;
}

// The instruction i with the fields that move with the code or the data left out (the compared form)
static uint32_t mask_at(const RelocImage *im, uint64_t i) {
    uint32_t w = ld(im, i), m = w;
    if ((w & 0x1F000000) == 0x10000000) m &= ~0x60FFFFE0u;                                     // ADR, ADRP
    else if ((w & 0x7C000000) == 0x14000000) m &= ~0x03FFFFFFu;                                // B, BL
    else if ((w & 0xFF000010) == 0x54000000 || (w & 0x7E000000) == 0x34000000 || (w & 0x3B000000) == 0x18000000)
        m &= ~0x00FFFFE0u;                                                                     // B.cond, CBZ, CBNZ, LDR literal
    else if ((w & 0x7E000000) == 0x36000000) m &= ~0x0007FFE0u;                                // TBZ, TBNZ
    else if ((w & 0xFF800000) == 0x91000000 || (w & 0x3B000000) == 0x39000000) {               // the low part of an address
        uint32_t rn = w >> 5 & 31;
        for (uint64_t k = 1; k <= 4 && k <= i; k++) {
            uint32_t p = ld(im, i - k);
            if (is_adrp(p) && (p & 31) == rn) { m &= ~0x003FFC00u; break; }
        }
    }
    return m;
}

static int distinct_words(const uint32_t *w, int n) {
    int d = 0;
    for (int i = 0; i < n; i++) {
        bool seen = false;
        for (int j = 0; j < i && !seen; j++) seen = w[j] == w[i];
        d += !seen;
    }
    return d;
}

// ---- finding windows
typedef struct { const uint32_t *w; int len, anchor; uint32_t h; int count; uint64_t pos[2]; } Pat;

static uint32_t h3(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 0x9E3779B1u;
    h ^= h >> 15, h += b * 0x85EBCA77u, h ^= h >> 13, h += c * 0xC2B2AE3Du, h ^= h >> 16;
    return h;
}

static void pat_prepare(Pat *p, const uint32_t *w, int len) {
    int best = 0, bd = -1;
    for (int a = 0; a + 3 <= len; a++) {  // the most varied trio of instructions
        int d = distinct_words(w + a, 3);
        if (d > bd) bd = d, best = a;
    }
    *p = (Pat){.w = w, .len = len, .anchor = best, .h = h3(w[best], w[best + 1], w[best + 2])};
}

// One pass over the code: how many times each window is there (up to two places kept)
static void match_batch(const RelocImage *im, Pat *pats, int np) {
    uint64_t n = ninstr(im);
    if (!np || n < 4) return;
    uint32_t cap = 16;
    while (cap < (uint32_t)np * 4) cap <<= 1;
    int32_t *tab = calloc(cap, sizeof *tab);
    if (!tab) return;
    for (int i = 0; i < np; i++) {
        uint32_t s = pats[i].h & (cap - 1);
        while (tab[s]) s = (s + 1) & (cap - 1);
        tab[s] = i + 1;
    }
    uint32_t a0 = mask_at(im, 0), a1 = mask_at(im, 1), a2 = mask_at(im, 2);
    for (uint64_t i = 0; i + 3 <= n; i++) {
        uint32_t h = h3(a0, a1, a2);
        for (uint32_t s = h & (cap - 1); tab[s]; s = (s + 1) & (cap - 1)) {
            Pat *p = &pats[tab[s] - 1];
            if (p->h != h || i < (uint64_t)p->anchor) continue;
            uint64_t st = i - (uint64_t)p->anchor;
            if (st + (uint64_t)p->len > n) continue;
            int k = 0;
            while (k < p->len && mask_at(im, st + (uint64_t)k) == p->w[k]) k++;
            if (k < p->len) continue;
            if (p->count < 2) p->pos[p->count] = st;
            p->count++;
        }
        a0 = a1, a1 = a2;
        if (i + 3 < n) a2 = mask_at(im, i + 3);
    }
    free(tab);
}

static void window(const RelocImage *im, uint64_t start, uint32_t *w) {
    for (int k = 0; k < RELOC_WIN; k++) w[k] = mask_at(im, start + (uint64_t)k);
}

// ---- the signatures of the old version
typedef struct { int sig; uint64_t adrp; int d; } Cand;
typedef struct { uint64_t off; int sig; } Key;

static int by_off(const void *a, const void *b) {
    uint64_t x = ((const Key *)a)->off, y = ((const Key *)b)->off;
    return x < y ? -1 : x > y;
}
static int by_cand(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->sig != y->sig) return x->sig < y->sig ? -1 : 1;
    return x->adrp != y->adrp ? (x->adrp < y->adrp ? -1 : 1) : x->d - y->d;
}

static void why_set(RelocSig *s, const char *why) { s->kind = 0, s->nsites = 0, snprintf(s->why, sizeof s->why, "%s", why); }

#define PER_OFFSET_TRIES 16

void reloc_signatures(const RelocImage *old, RelocSig *sigs, int n) {
    uint64_t ni = ninstr(old);
    Key *keys = malloc(sizeof *keys * (size_t)(n ? n : 1));
    int nk = 0;
    for (int i = 0; i < n; i++) {
        RelocSig *s = &sigs[i];
        s->kind = 0, s->nsites = 0, s->why[0] = 0;
        if (s->off >= old->size) { why_set(s, "outside the old version's main"); continue; }
        if (s->off < old->text_size) {
            if (s->off & 3 || s->off / 4 + RELOC_WIN > ni) { why_set(s, "an odd place in the old version's code"); continue; }
            s->kind = 1;
            continue;
        }
        keys[nk++] = (Key){s->off, i};
    }
    qsort(keys, (size_t)nk, sizeof *keys, by_off);
    // the places in the code that compute one of these addresses
    Cand *cands = NULL;
    size_t ncand = 0, capc = 0;
    for (uint64_t i = RELOC_PRE; nk && i + 10 <= ni; i++) {
        uint32_t w = ld(old, i);
        if (!is_adrp(w)) continue;
        uint64_t page = adrp_page(w, i * 4);
        int lo = 0, hi = nk;
        while (lo < hi) {  // the first key at or past the page
            int mid = (lo + hi) / 2;
            if (keys[mid].off < page) lo = mid + 1; else hi = mid;
        }
        if (lo == nk || keys[lo].off >= page + 0x1000) continue;
        int rd = (int)(w & 31);
        for (int d = 1; d <= RELOC_PRE; d++) {
            uint32_t u = ld(old, i + (uint64_t)d);
            if (is_adrp(u) && (int)(u & 31) == rd) break;
            uint64_t t;
            bool clob = false;
            if (!use_of(u, page, rd, &t, &clob)) continue;
            int a = lo, b = nk;
            while (a < b) {
                int mid = (a + b) / 2;
                if (keys[mid].off < t) a = mid + 1; else b = mid;
            }
            if (a < nk && keys[a].off == t) {
                if (ncand == capc) { capc = capc ? capc * 2 : 256; cands = realloc(cands, capc * sizeof *cands); }
                if (!cands) { ncand = capc = 0; break; }
                cands[ncand++] = (Cand){keys[a].sig, i, d};
            }
            if (clob) break;
        }
    }
    if (ncand) qsort(cands, ncand, sizeof *cands, by_cand);
    // the windows to try: a code offset's own, and for each other offset up to PER_OFFSET_TRIES evenly spread, with
    // enough different instructions in them to tell them from other code
    size_t cap = (size_t)n * PER_OFFSET_TRIES + 1, np = 0;
    uint32_t (*words)[RELOC_WIN] = malloc(cap * sizeof *words);
    Pat *pats = malloc(cap * sizeof *pats);
    struct { int sig; uint8_t d; } *owner = malloc(cap * sizeof *owner);
    if (!words || !pats || !owner) { free(words), free(pats), free(owner), free(cands), free(keys); return; }
    for (int i = 0; i < n; i++)
        if (sigs[i].kind == 1) {
            window(old, sigs[i].off / 4, words[np]);
            owner[np].sig = i, owner[np].d = 0;
            np++;
        }
    for (size_t c = 0; c < ncand;) {
        size_t e = c;
        while (e < ncand && cands[e].sig == cands[c].sig) e++;
        size_t cnt = e - c, step = cnt > PER_OFFSET_TRIES ? cnt / PER_OFFSET_TRIES : 1;
        int kept = 0;
        for (size_t k = c; k < e && kept < PER_OFFSET_TRIES; k += step) {
            window(old, cands[k].adrp - RELOC_PRE, words[np]);
            if (distinct_words(words[np], RELOC_WIN) < 6) continue;
            owner[np].sig = cands[k].sig, owner[np].d = (uint8_t)cands[k].d;
            np++, kept++;
        }
        c = e;
    }
    for (size_t i = 0; i < np; i++) pat_prepare(&pats[i], words[i], RELOC_WIN);
    match_batch(old, pats, (int)np);  // (a window found twice in the old code can't say where it is in the new)
    for (size_t i = 0; i < np; i++) {
        RelocSig *s = &sigs[owner[i].sig];
        if (pats[i].count != 1 || s->nsites >= RELOC_SITES) continue;
        s->site[s->nsites].d = owner[i].d;
        memcpy(s->site[s->nsites].w, words[i], sizeof words[i]);
        s->nsites++;
        if (!s->kind) s->kind = 2;
    }
    for (int i = 0; i < n; i++) {
        RelocSig *s = &sigs[i];
        if (s->kind && s->nsites) continue;
        if (s->why[0]) continue;
        bool any = false;
        for (size_t c = 0; c < ncand && !any; c++) any = cands[c].sig == i;
        why_set(s, s->off < old->text_size ? "its code in the old version isn't unique" :
                   any ? "the code that uses it in the old version isn't unique" : "no code that uses it was found in the old version");
    }
    free(words), free(pats), free(owner), free(cands), free(keys);
}

// ---- the new version
void reloc_resolve(const RelocImage *nw, const RelocSig *sigs, RelocMove *moves, int n) {
    size_t total = 0;
    for (int i = 0; i < n; i++) total += (size_t)sigs[i].nsites;
    Pat *pats = malloc((total ? total : 1) * sizeof *pats);
    if (!pats) return;
    size_t np = 0;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < sigs[i].nsites; k++) pat_prepare(&pats[np++], sigs[i].site[k].w, RELOC_WIN);
    match_batch(nw, pats, (int)np);
    uint64_t ni = ninstr(nw);
    np = 0;
    for (int i = 0; i < n; i++) {
        const RelocSig *s = &sigs[i];
        RelocMove *m = &moves[i];
        *m = (RelocMove){.from = s->off};
        if (!s->nsites || !s->kind) { snprintf(m->why, sizeof m->why, "%s", s->why[0] ? s->why : "nothing to look it up by"); continue; }
        int found = 0, many = 0, bad = 0;
        uint64_t to = 0;
        bool agree = true;
        for (int k = 0; k < s->nsites; k++, np++) {
            const Pat *p = &pats[np];
            if (p->count > 1) many++;
            if (p->count != 1) continue;
            uint64_t t;
            if (s->kind == 1) t = p->pos[0] * 4;
            else {
                uint64_t a = p->pos[0] + RELOC_PRE;
                uint32_t w = ld(nw, a);
                bool clob;
                if (a + s->site[k].d >= ni || !is_adrp(w) ||
                    !use_of(ld(nw, a + s->site[k].d), adrp_page(w, a * 4), (int)(w & 31), &t, &clob) || t < nw->text_size || t >= nw->size) {
                    bad++;
                    continue;
                }
            }
            if (found && t != to) agree = false;
            to = t, found++;
        }
        if (!found) snprintf(m->why, sizeof m->why, "%s", many ? "its code is in several places in this version" : "its code isn't in this version");
        else if (!agree) snprintf(m->why, sizeof m->why, "the places that use it point at different addresses here");
        else if (found < 2 && s->nsites > 1) snprintf(m->why, sizeof m->why, "only one of the places that use it is in this version");
        else m->to = to, m->ok = true;
        (void)bad;
    }
    free(pats);
}

// ---- records
uint64_t reloc_hash(const void *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001b3ull;
    return h;
}

bool reloc_sigs_write(const char *path, uint64_t fh, const RelocSig *sigs, int n) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fprintf(f, "reloc-sigs 1 %016llx\n", (unsigned long long)fh);
    for (int i = 0; i < n; i++) {
        const RelocSig *s = &sigs[i];
        if (!s->nsites || !s->kind) { fprintf(f, "N %llx %s\n", (unsigned long long)s->off, s->why[0] ? s->why : "no signature"); continue; }
        fprintf(f, "S %llx %d %d\n", (unsigned long long)s->off, s->kind, s->nsites);
        for (int k = 0; k < s->nsites; k++) {
            fprintf(f, "s %d", s->site[k].d);
            for (int j = 0; j < RELOC_WIN; j++) fprintf(f, " %x", s->site[k].w[j]);
            fputc('\n', f);
        }
    }
    return fclose(f) == 0;
}

RelocSig *reloc_sigs_read(const char *path, uint64_t fh, int *count) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char line[512];
    unsigned long long h = 0;
    int ver = 0;
    if (!fgets(line, sizeof line, f) || sscanf(line, "reloc-sigs %d %llx", &ver, &h) != 2 || ver != 1 || h != fh) { fclose(f); return NULL; }
    int cap = 64, n = 0;
    RelocSig *out = calloc((size_t)cap, sizeof *out);
    bool ok = out != NULL;
    while (ok && fgets(line, sizeof line, f)) {
        unsigned long long off;
        int kind, ns;
        if (line[0] == 'N' || line[0] == 'S') {
            if (n == cap) {
                RelocSig *r = realloc(out, (size_t)cap * 2 * sizeof *out);
                if (!r) { ok = false; break; }
                out = r, cap *= 2, memset(out + n, 0, (size_t)(cap - n) * sizeof *out);
            }
            RelocSig *s = &out[n++];
            if (line[0] == 'N') {
                int at = 0;
                if (sscanf(line, "N %llx %n", &off, &at) < 1) { ok = false; break; }
                s->off = off, line[strcspn(line, "\r\n")] = 0;
                snprintf(s->why, sizeof s->why, "%s", line + at);
            } else {
                if (sscanf(line, "S %llx %d %d", &off, &kind, &ns) != 3 || ns < 1 || ns > RELOC_SITES || kind < 1 || kind > 2) { ok = false; break; }
                s->off = off, s->kind = kind, s->nsites = ns;
                for (int k = 0; ok && k < ns; k++) {
                    int d = -1, at = 0;
                    ok = fgets(line, sizeof line, f) && sscanf(line, "s %d%n", &d, &at) == 1 && d >= 0 && d <= RELOC_PRE;
                    s->site[k].d = (uint8_t)d;
                    for (int j = 0; ok && j < RELOC_WIN; j++) {
                        unsigned v;
                        int used = 0;
                        ok = sscanf(line + at, " %x%n", &v, &used) == 1;
                        s->site[k].w[j] = v, at += used;
                    }
                }
            }
        }
    }
    fclose(f);
    if (!ok) { free(out); return NULL; }
    *count = n;
    return out;
}

bool reloc_moves_write(const char *path, uint64_t fh, const RelocMove *m, int n) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fprintf(f, "reloc-moves 1 %016llx\n", (unsigned long long)fh);
    for (int i = 0; i < n; i++) {
        if (m[i].ok) fprintf(f, "M %llx %llx\n", (unsigned long long)m[i].from, (unsigned long long)m[i].to);
        else fprintf(f, "N %llx %s\n", (unsigned long long)m[i].from, m[i].why);
    }
    return fclose(f) == 0;
}

RelocMove *reloc_moves_read(const char *path, uint64_t fh, int *count) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char line[256];
    unsigned long long h = 0;
    int ver = 0, cap = 64, n = 0;
    if (!fgets(line, sizeof line, f) || sscanf(line, "reloc-moves %d %llx", &ver, &h) != 2 || ver != 1 || h != fh) { fclose(f); return NULL; }
    RelocMove *out = calloc((size_t)cap, sizeof *out);
    bool ok = out != NULL;
    while (ok && fgets(line, sizeof line, f)) {
        unsigned long long a = 0, b = 0;
        int at = 0;
        if (line[0] != 'M' && line[0] != 'N') continue;
        if (n == cap) {
            RelocMove *r = realloc(out, (size_t)cap * 2 * sizeof *out);
            if (!r) { ok = false; break; }
            out = r, cap *= 2;
        }
        RelocMove *m = &out[n];
        memset(m, 0, sizeof *m);
        if (line[0] == 'M') ok = sscanf(line, "M %llx %llx", &a, &b) == 2, m->ok = true, m->to = b;
        else {
            ok = sscanf(line, "N %llx %n", &a, &at) >= 1;
            if (ok) line[strcspn(line, "\r\n")] = 0, snprintf(m->why, sizeof m->why, "%s", line + at);
        }
        m->from = a;
        n++;
    }
    fclose(f);
    if (!ok) { free(out); return NULL; }
    *count = n;
    return out;
}
