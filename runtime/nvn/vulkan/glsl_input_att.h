// Texture reads of a colour target rewritten as subpass input reads (exec.c get_program_fetch, LARECOMP_FEEDBACK_INPUT_ATT).
// The translator reads a texture as `layout(set = S, binding = B) uniform sampler2D tN;` and `texture(tN, <coordinate>)`
// (plus the helper `ivec3 tsizeN(int l) { ... }`); for a target the fragment's own pass writes - read at the fragment's own
// pixel - that becomes `layout(input_attachment_index = K, set = S, binding = B) uniform subpassInput tN;` and
// `subpassLoad(tN)`. Anything else that touches tN (textureLod, texelFetch, textureGather, textureSize...) is refused:
// the caller keeps the plain shader. Plain C, no dependencies: tools/test_glsl_input_att.c tests it on the host.
#pragma once
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *p; size_t n, cap; } GiaBuf;

static bool gia_put(GiaBuf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n + 1) c *= 2;
        char *q = realloc(b->p, c);
        if (!q) return false;
        b->p = q, b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return true;
}

static bool gia_ident(char c) { return isalnum((unsigned char)c) || c == '_'; }

// the identifier run [s, e) starting at s (s at the start of a token), or e == s when none starts there
static const char *gia_tok_end(const char *s) {
    while (gia_ident(*s)) s++;
    return s;
}

static const char *gia_ws(const char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    return s;
}

// the match of the bracket at s (one of ( {) - the position of its closing one, or NULL
static const char *gia_match(const char *s) {
    char open = *s, close = open == '(' ? ')' : '}';
    int depth = 0;
    for (; *s; s++) {
        if (*s == open) depth++;
        else if (*s == close && --depth == 0) return s;
    }
    return NULL;
}

static bool gia_tok_is(const char *s, const char *e, const char *word) {
    size_t n = strlen(word);
    return (size_t)(e - s) == n && !memcmp(s, word, n);
}

// How often the whole token name appears in src (t5 is not t50), and where the first one starts
static int gia_count(const char *src, const char *name, const char **first) {
    int n = 0;
    for (const char *s = src; *s;) {
        if (!gia_ident(*s)) { s++; continue; }
        const char *e = gia_tok_end(s);
        if (gia_tok_is(s, e, name)) {
            if (!n && first) *first = s;
            n++;
        }
        s = e;
    }
    return n;
}

// src with the textures slot[i] (the shader's tN) read as input attachment att[i]. NULL, with a reason in why, when it
// can't be done: a sampler type other than sampler2D / isampler2D / usampler2D, tsizeN( used outside its helper, any
// other use of tN than texture(tN, ...). The result is malloc'd.
static char *glsl_input_att(const char *src, const uint8_t *slot, const uint8_t *att, int n, char *why, size_t whylen) {
#define GIA_FAIL(...) do { snprintf(why, whylen, __VA_ARGS__); free(cur); return NULL; } while (0)
    char *cur = strdup(src);
    if (!cur) { snprintf(why, whylen, "out of memory"); return NULL; }
    for (int i = 0; i < n; i++) {
        char name[16], tsize[24];
        snprintf(name, sizeof name, "t%u", (unsigned)slot[i]);
        snprintf(tsize, sizeof tsize, "tsize%u", (unsigned)slot[i]);
        GiaBuf o = {0};
        // ---- the helper: ivec3 tsizeN(int l) { ... } -> a constant (the shader no longer has a texture to ask)
        const char *ts = NULL;
        int nts = gia_count(cur, tsize, &ts);
        if (nts > 1) GIA_FAIL("%s( used outside its helper (%d times)", tsize, nts);
        if (nts == 1) {
            const char *lp = gia_ws(gia_tok_end(ts));
            const char *rp = *lp == '(' ? gia_match(lp) : NULL;
            const char *lb = rp ? gia_ws(rp + 1) : NULL;
            const char *rb = lb && *lb == '{' ? gia_match(lb) : NULL;
            if (!rb) GIA_FAIL("%s is not a function definition", tsize);
            if (!gia_put(&o, cur, (size_t)(lb - cur)) || !gia_put(&o, "{ return ivec3(1, 1, 1); }", 26) || !gia_put(&o, rb + 1, strlen(rb + 1))) {
                free(o.p);
                GIA_FAIL("out of memory");
            }
            free(cur);
            cur = o.p;
            memset(&o, 0, sizeof o);
        }
        // ---- the declaration: layout(...) uniform sampler2D tN;
        const char *d = NULL;
        int nt = gia_count(cur, name, &d);
        if (!nt) GIA_FAIL("%s is not in the shader", name);
        const char *decl = NULL;  // (the first token tN followed by ';')
        for (const char *s = cur; *s;) {
            if (!gia_ident(*s)) { s++; continue; }
            const char *e = gia_tok_end(s);
            if (gia_tok_is(s, e, name) && *gia_ws(e) == ';') { decl = s; break; }
            s = e;
        }
        if (!decl) GIA_FAIL("no declaration of %s", name);
        // backwards: the type, then uniform, then layout( ... )
        const char *q = decl;
        while (q > cur && isspace((unsigned char)q[-1])) q--;
        const char *te = q;
        while (q > cur && gia_ident(q[-1])) q--;
        const char *ty = q;
        const char *rep = NULL;
        if (gia_tok_is(ty, te, "sampler2D")) rep = "subpassInput";
        else if (gia_tok_is(ty, te, "isampler2D")) rep = "isubpassInput";
        else if (gia_tok_is(ty, te, "usampler2D")) rep = "usubpassInput";
        else GIA_FAIL("%s has a sampler type that is not 2D (%.*s)", name, (int)(te - ty), ty);
        while (q > cur && isspace((unsigned char)q[-1])) q--;
        const char *ue = q;
        while (q > cur && gia_ident(q[-1])) q--;
        if (!gia_tok_is(q, ue, "uniform")) GIA_FAIL("%s declaration has no 'uniform'", name);
        while (q > cur && isspace((unsigned char)q[-1])) q--;
        if (q == cur || q[-1] != ')') GIA_FAIL("%s declaration has no layout(...)", name);
        const char *rpar = q - 1, *lpar = rpar;
        for (int depth = 0; lpar >= cur; lpar--) {
            if (*lpar == ')') depth++;
            else if (*lpar == '(' && --depth == 0) break;
        }
        if (lpar < cur) GIA_FAIL("%s declaration: unbalanced layout(", name);
        const char *lw = lpar;
        while (lw > cur && isspace((unsigned char)lw[-1])) lw--;
        if (lw - cur < 6 || memcmp(lw - 6, "layout", 6) != 0) GIA_FAIL("%s declaration has no layout(...)", name);
        char ins[48];
        snprintf(ins, sizeof ins, "input_attachment_index = %u, ", (unsigned)att[i]);
        if (!gia_put(&o, cur, (size_t)(lpar + 1 - cur)) || !gia_put(&o, ins, strlen(ins)) ||
            !gia_put(&o, lpar + 1, (size_t)(ty - lpar - 1)) || !gia_put(&o, rep, strlen(rep)) || !gia_put(&o, te, strlen(te))) {
            free(o.p);
            GIA_FAIL("out of memory");
        }
        free(cur);
        cur = o.p;
        memset(&o, 0, sizeof o);
        // ---- every texture(tN, ...) -> subpassLoad(tN); any other token tN is a use this can't take
        char call[40];
        snprintf(call, sizeof call, "subpassLoad(%s)", name);
        const char *s = cur, *copied = cur;
        int ncalls = 0;
        while (*s) {
            if (!gia_ident(*s)) { s++; continue; }
            const char *e = gia_tok_end(s);
            if (gia_tok_is(s, e, "texture")) {
                const char *lp = gia_ws(e);
                if (*lp == '(') {
                    const char *a = gia_ws(lp + 1), *ae = gia_tok_end(a);
                    if (gia_tok_is(a, ae, name) && *gia_ws(ae) == ',') {
                        const char *rp = gia_match(lp);
                        if (!rp) { free(o.p); GIA_FAIL("%s: unbalanced texture(", name); }
                        if (!gia_put(&o, copied, (size_t)(s - copied)) || !gia_put(&o, call, strlen(call))) { free(o.p); GIA_FAIL("out of memory"); }
                        copied = s = rp + 1;
                        ncalls++;
                        continue;
                    }
                }
            } else if (gia_tok_is(s, e, name)) {
                // only the declaration is left: its type is a subpass input now
                const char *b = s;
                while (b > cur && isspace((unsigned char)b[-1])) b--;
                const char *bs = b;
                while (bs > cur && gia_ident(bs[-1])) bs--;
                if (!(gia_tok_is(bs, b, "subpassInput") || gia_tok_is(bs, b, "isubpassInput") || gia_tok_is(bs, b, "usubpassInput"))) {
                    free(o.p);
                    GIA_FAIL("%s is used other than as texture(%s, ...)", name, name);
                }
            }
            s = e;
        }
        if (!gia_put(&o, copied, strlen(copied))) { free(o.p); GIA_FAIL("out of memory"); }
        if (!ncalls) { free(o.p); GIA_FAIL("%s is never read with texture()", name); }
        free(cur);
        cur = o.p;
    }
    return cur;
#undef GIA_FAIL
}
