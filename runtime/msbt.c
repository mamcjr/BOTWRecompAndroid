// MSBT reader / writer: see msbt.h.
#include "msbt.h"

#include <stdlib.h>
#include <string.h>

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

void msbt_free(Msbt *m) {
    for (int i = 0; i < m->nlabels; i++) free(m->labels[i].label);
    for (int i = 0; i < m->ntexts; i++) free(m->texts[i].u);
    for (int i = 0; i < m->nsecs; i++) free(m->secs[i].body);
    free(m->labels), free(m->texts), free(m->secs), free(m->atr), free(m->atr_tail);
    memset(m, 0, sizeof *m);
}

static bool add_label(Msbt *m, const char *s, size_t len, uint32_t index) {
    if (m->nlabels >= m->cap_labels) {
        int c = m->cap_labels ? m->cap_labels * 2 : 64;
        void *p = realloc(m->labels, sizeof *m->labels * (size_t)c);
        if (!p) return false;
        m->labels = p, m->cap_labels = c;
    }
    char *l = malloc(len + 1);
    if (!l) return false;
    memcpy(l, s, len), l[len] = 0;
    m->labels[m->nlabels++] = (MsbtLabel){l, index};
    return true;
}

static bool add_text(Msbt *m, const uint16_t *u, size_t n) {  // n units, the terminator included
    if (m->ntexts >= m->cap_texts) {
        int c = m->cap_texts ? m->cap_texts * 2 : 64;
        void *p = realloc(m->texts, sizeof *m->texts * (size_t)c);
        if (!p) return false;
        m->texts = p, m->cap_texts = c;
    }
    uint16_t *c = malloc(sizeof *c * (n ? n : 1));
    if (!c) return false;
    memcpy(c, u, sizeof *c * n);
    m->texts[m->ntexts++] = (MsbtText){c, n};
    return true;
}

bool msbt_read(const uint8_t *d, size_t n, Msbt *m) {
    memset(m, 0, sizeof *m);
    if (n < 0x20 || memcmp(d, "MsgStdBn", 8) || rd16(d + 8) != 0xFEFF || d[0xC] != 1) return false;  // (LE, UTF-16)
    memcpy(m->header, d, 0x20);
    uint32_t nsec = rd16(d + 0xE);
    size_t o = 0x20;
    const uint8_t *lbl = NULL, *txt = NULL, *atr = NULL;
    size_t lbl_n = 0, txt_n = 0, atr_n = 0;
    m->secs = calloc(nsec ? nsec : 1, sizeof *m->secs);
    if (!m->secs) return false;
    for (uint32_t s = 0; s < nsec; s++) {
        if (o + 16 > n) goto bad;
        uint32_t sz = rd32(d + o + 4);
        if (sz > n - o - 16) goto bad;
        const uint8_t *body = d + o + 16;
        MsbtSection *sec = &m->secs[m->nsecs++];
        memcpy(sec->magic, d + o, 4);
        sec->body = malloc(sz ? sz : 1);
        if (!sec->body) goto bad;
        memcpy(sec->body, body, sz), sec->n = sz;
        if (!memcmp(d + o, "LBL1", 4)) lbl = body, lbl_n = sz;
        else if (!memcmp(d + o, "TXT2", 4)) txt = body, txt_n = sz;
        else if (!memcmp(d + o, "ATR1", 4)) atr = body, atr_n = sz;
        o = (o + 16 + sz + 15) & ~(size_t)15;
    }
    if (!lbl || !txt || lbl_n < 4 || txt_n < 4) goto bad;
    uint32_t cnt = rd32(txt);
    if ((uint64_t)cnt * 4 + 4 > txt_n) goto bad;
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t s = rd32(txt + 4 + 4 * i), e = i + 1 < cnt ? rd32(txt + 8 + 4 * i) : (uint32_t)txt_n;
        if (s > e || e > txt_n || (e - s) & 1) goto bad;
        uint16_t *u = malloc(e - s + 2);
        if (!u) goto bad;
        for (uint32_t k = 0; k < (e - s) / 2; k++) u[k] = rd16(txt + s + 2 * k);
        bool ok = add_text(m, u, (e - s) / 2);
        free(u);
        if (!ok) goto bad;
    }
    m->slots = rd32(lbl);
    if (!m->slots || (uint64_t)m->slots * 8 + 4 > lbl_n) goto bad;
    for (uint32_t s = 0; s < m->slots; s++) {
        uint32_t c = rd32(lbl + 4 + 8 * s), off = rd32(lbl + 8 + 8 * s);
        for (uint32_t k = 0; k < c; k++) {
            if (off >= lbl_n) goto bad;
            uint32_t len = lbl[off];
            if (off + 1 + len + 4 > lbl_n) goto bad;
            if (!add_label(m, (const char *)lbl + off + 1, len, rd32(lbl + off + 1 + len))) goto bad;
            off += 1 + len + 4;
        }
    }
    if (atr && atr_n >= 8) {
        uint32_t ac = rd32(atr), as = rd32(atr + 4);
        if ((uint64_t)ac * as > atr_n - 8) goto bad;
        m->atr_size = as;
        m->atr_n = (size_t)ac * as;
        m->atr = malloc(m->atr_n ? m->atr_n : 1);
        m->atr_tail_n = atr_n - 8 - m->atr_n;
        m->atr_tail = malloc(m->atr_tail_n ? m->atr_tail_n : 1);
        if (!m->atr || !m->atr_tail) goto bad;
        memcpy(m->atr, atr + 8, m->atr_n);
        memcpy(m->atr_tail, atr + 8 + m->atr_n, m->atr_tail_n);
    }
    return true;
bad:
    msbt_free(m);
    return false;
}

const MsbtText *msbt_get(const Msbt *m, const char *label) {
    for (int i = 0; i < m->nlabels; i++)
        if (!strcmp(m->labels[i].label, label)) return m->labels[i].index < (uint32_t)m->ntexts ? &m->texts[m->labels[i].index] : NULL;
    return NULL;
}

bool msbt_set(Msbt *m, const char *label, const uint16_t *u, size_t n) {
    uint16_t *c = malloc(sizeof *c * (n + 1));
    if (!c) return false;
    memcpy(c, u, sizeof *c * n);
    c[n] = 0;
    for (int i = 0; i < m->nlabels; i++) {
        if (strcmp(m->labels[i].label, label) || m->labels[i].index >= (uint32_t)m->ntexts) continue;
        MsbtText *t = &m->texts[m->labels[i].index];
        free(t->u);
        t->u = c, t->n = n + 1;
        return true;
    }
    if (m->atr_size && m->atr_tail_n) return free(c), false;  // (attribute strings after the entries: offsets would move)
    if (m->atr_size) {
        uint8_t *p = realloc(m->atr, m->atr_n + m->atr_size);
        if (!p) return free(c), false;
        memset(p + m->atr_n, 0, m->atr_size);
        m->atr = p, m->atr_n += m->atr_size;
    }
    bool ok = add_text(m, c, n + 1) && add_label(m, label, strlen(label), (uint32_t)(m->ntexts - 1));
    free(c);
    return ok;
}

static uint32_t label_slot(const char *s, uint32_t slots) {
    uint32_t h = 0;
    for (; *s; s++) h = h * 0x492 + (uint8_t)*s;
    return h % slots;
}

typedef struct { uint8_t *p; size_t n, cap; bool err; } Out;
static uint8_t *out_room(Out *o, size_t k) {
    if (o->err) return NULL;
    if (o->n + k > o->cap) {
        size_t c = o->cap ? o->cap : 4096;
        while (c < o->n + k) c *= 2;
        uint8_t *p = realloc(o->p, c);
        if (!p) return o->err = true, NULL;
        o->p = p, o->cap = c;
    }
    uint8_t *r = o->p + o->n;
    o->n += k;
    return r;
}

static void put_section(Out *o, const char *magic, const uint8_t *body, size_t n) {
    uint8_t *h = out_room(o, 16);
    if (!h) return;
    memcpy(h, magic, 4), wr32(h + 4, (uint32_t)n), memset(h + 8, 0, 8);
    uint8_t *b = out_room(o, n);
    if (b && n) memcpy(b, body, n);
    size_t pad = (16 - o->n % 16) % 16;
    uint8_t *q = out_room(o, pad);
    if (q) memset(q, 0xAB, pad);
}

uint8_t *msbt_write(const Msbt *m, size_t *out_n) {
    Out o = {0};
    uint8_t *h = out_room(&o, 0x20);
    if (!h) return NULL;
    memcpy(h, m->header, 0x20);
    wr16(h + 0xE, (uint32_t)m->nsecs);
    for (int s = 0; s < m->nsecs && !o.err; s++) {
        const MsbtSection *sec = &m->secs[s];
        if (!memcmp(sec->magic, "LBL1", 4)) {
            uint32_t slots = m->slots;
            size_t n = 4 + (size_t)slots * 8;
            for (int i = 0; i < m->nlabels; i++) n += 1 + strlen(m->labels[i].label) + 4;
            uint8_t *b = calloc(n, 1);
            if (!b) { o.err = true; break; }
            wr32(b, slots);
            size_t off = 4 + (size_t)slots * 8;
            for (uint32_t k = 0; k < slots; k++) {  // each slot's labels in the order they were read / added
                uint32_t c = 0;
                wr32(b + 8 + 8 * k, (uint32_t)off);
                for (int i = 0; i < m->nlabels; i++) {
                    if (label_slot(m->labels[i].label, slots) != k) continue;
                    size_t len = strlen(m->labels[i].label);
                    if (len > 255) len = 255;
                    b[off] = (uint8_t)len;
                    memcpy(b + off + 1, m->labels[i].label, len);
                    wr32(b + off + 1 + len, m->labels[i].index);
                    off += 1 + len + 4;
                    c++;
                }
                wr32(b + 4 + 8 * k, c);
            }
            put_section(&o, "LBL1", b, off);
            free(b);
        } else if (!memcmp(sec->magic, "ATR1", 4)) {
            size_t n = 8 + m->atr_n + m->atr_tail_n;
            uint8_t *b = malloc(n);
            if (!b) { o.err = true; break; }
            wr32(b, (uint32_t)m->ntexts), wr32(b + 4, m->atr_size);
            if (m->atr_n) memcpy(b + 8, m->atr, m->atr_n);
            if (m->atr_tail_n) memcpy(b + 8 + m->atr_n, m->atr_tail, m->atr_tail_n);
            put_section(&o, "ATR1", b, n);
            free(b);
        } else if (!memcmp(sec->magic, "TXT2", 4)) {
            size_t n = 4 + (size_t)m->ntexts * 4;
            for (int i = 0; i < m->ntexts; i++) n += m->texts[i].n * 2;
            uint8_t *b = malloc(n);
            if (!b) { o.err = true; break; }
            wr32(b, (uint32_t)m->ntexts);
            size_t off = 4 + (size_t)m->ntexts * 4;
            for (int i = 0; i < m->ntexts; i++) {
                wr32(b + 4 + 4 * i, (uint32_t)off);
                for (size_t k = 0; k < m->texts[i].n; k++) wr16(b + off + 2 * k, m->texts[i].u[k]);
                off += m->texts[i].n * 2;
            }
            put_section(&o, "TXT2", b, n);
            free(b);
        } else if (!memcmp(sec->magic, "TSY1", 4) && sec->n % 4 == 0 && sec->n / 4 <= (size_t)m->ntexts) {
            size_t n = (size_t)m->ntexts * 4;  // (one style index per text: the new ones 0)
            uint8_t *b = calloc(n ? n : 1, 1);
            if (!b) { o.err = true; break; }
            memcpy(b, sec->body, sec->n);
            put_section(&o, "TSY1", b, n);
            free(b);
        } else {
            put_section(&o, sec->magic, sec->body, sec->n);
        }
    }
    if (o.err) return free(o.p), NULL;
    wr32(o.p + 0x12, (uint32_t)o.n);
    *out_n = o.n;
    return o.p;
}
