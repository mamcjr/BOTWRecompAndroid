// BOTW file formats in plain C11 - see botw_formats.h.
#include "botw_formats.h"

#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------------ helpers
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd32be(const uint8_t *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
static size_t align_up_z(size_t v, size_t a) { return (v + a - 1) / a * a; }

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static char *dup_mem(const uint8_t *s, size_t n) {  // n bytes + NUL
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n), p[n] = 0;
    return p;
}

// growable byte buffer; err sticks on allocation failure
typedef struct { uint8_t *p; size_t n, cap; bool err; } Buf;
static bool buf_reserve(Buf *b, size_t extra) {
    if (b->err) return false;
    if (extra > (size_t)-1 - b->n) return b->err = true, false;
    if (b->n + extra <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->n + extra) cap *= 2;
    uint8_t *p = realloc(b->p, cap);
    if (!p) return b->err = true, false;
    b->p = p, b->cap = cap;
    return true;
}
static void buf_put(Buf *b, const void *d, size_t n) {
    if (!n || !buf_reserve(b, n)) return;
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void buf_zero(Buf *b, size_t n) {
    if (!n || !buf_reserve(b, n)) return;
    memset(b->p + b->n, 0, n);
    b->n += n;
}
static void buf_u32(Buf *b, uint32_t v) {
    uint8_t t[4];
    wr32(t, v);
    buf_put(b, t, 4);
}
static void buf_pad(Buf *b, size_t a) { buf_zero(b, align_up_z(b->n, a) - b->n); }

#define GROW(arr, n, cap)                                                              \
    do {                                                                               \
        if ((n) >= (cap)) {                                                            \
            int nc_ = (cap) ? (cap) * 2 : 4;                                           \
            void *p_ = realloc((arr), sizeof *(arr) * (size_t)nc_);                    \
            if (!p_) return false;                                                     \
            (arr) = p_, (cap) = nc_;                                                   \
        }                                                                              \
    } while (0)

// ------------------------------------------------------------------ CRC32
uint32_t botw_crc32(const void *data, size_t n) {
    static uint32_t table[256];
    static bool ready;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ------------------------------------------------------------------ Yaz0
#define YAZ0_MAX_OUT ((size_t)1 << 30)

uint8_t *yaz0_decompress(const uint8_t *src, size_t n, size_t *out_n) {
    if (!src || n < 16 || memcmp(src, "Yaz0", 4)) return NULL;
    size_t size = rd32be(src + 4);
    if (size > YAZ0_MAX_OUT) return NULL;
    uint8_t *out = malloc(size ? size : 1);
    if (!out) return NULL;
    size_t i = 16, o = 0;
    while (o < size) {
        if (i >= n) goto bad;
        unsigned code = src[i++];
        for (int b = 0; b < 8 && o < size; b++, code <<= 1) {
            if (code & 0x80) {
                if (i >= n) goto bad;
                out[o++] = src[i++];
            } else {
                if (i + 2 > n) goto bad;
                unsigned b1 = src[i], b2 = src[i + 1];
                i += 2;
                size_t dist = ((b1 & 15u) << 8 | b2) + 1, len = b1 >> 4;
                if (len == 0) {
                    if (i >= n) goto bad;
                    len = (size_t)src[i++] + 0x12;
                } else {
                    len += 2;
                }
                if (dist > o || len > size - o) goto bad;
                for (size_t k = 0; k < len; k++, o++) out[o] = out[o - dist];
            }
        }
    }
    *out_n = size;
    return out;
bad:
    free(out);
    return NULL;
}

uint8_t *yaz0_store(const uint8_t *src, size_t n, size_t *out_n) {
    if (n > YAZ0_MAX_OUT) return NULL;
    size_t total = 16 + n + (n + 7) / 8;
    uint8_t *out = calloc(total ? total : 1, 1);
    if (!out) return NULL;
    memcpy(out, "Yaz0", 4);
    out[4] = (uint8_t)(n >> 24), out[5] = (uint8_t)(n >> 16), out[6] = (uint8_t)(n >> 8), out[7] = (uint8_t)n;
    size_t o = 16;
    for (size_t i = 0; i < n; i += 8) {
        size_t k = n - i < 8 ? n - i : 8;
        out[o++] = 0xFF;
        memcpy(out + o, src + i, k);
        o += k;
    }
    *out_n = o;
    return out;
}

// Greedy LZ77 over a 4 KiB window (matches 3..273 bytes), hash chains of 3-byte prefixes, 64 links tried per position.
uint8_t *yaz0_compress(const uint8_t *src, size_t n, size_t *out_n) {
    if (n > YAZ0_MAX_OUT) return NULL;
    enum { WIN = 0x1000, MAXM = 0x111, HBITS = 15, TRIES = 64 };
    size_t cap = 16 + n + (n + 7) / 8 + 16;  // (the worst case: every byte a literal)
    uint8_t *out = malloc(cap);
    int32_t *head = malloc(sizeof *head << HBITS), *prev = malloc(sizeof *prev * WIN);
    if (!out || !head || !prev) return free(out), free(head), free(prev), NULL;
    for (size_t i = 0; i < (size_t)1 << HBITS; i++) head[i] = -1;
    memset(out, 0, 16);
    memcpy(out, "Yaz0", 4);
    out[4] = (uint8_t)(n >> 24), out[5] = (uint8_t)(n >> 16), out[6] = (uint8_t)(n >> 8), out[7] = (uint8_t)n;
    size_t o = 16, i = 0, flag_at = 0;
    int bit = 8;
#define YH(p) ((uint32_t)((src[p] << 16 | src[(p) + 1] << 8 | src[(p) + 2]) * 2654435761u) >> (32 - HBITS))
#define YINSERT(p) do { if ((p) + 2 < n) { uint32_t h_ = YH(p); prev[(p) % WIN] = head[h_]; head[h_] = (int32_t)(p); } } while (0)
    while (i < n) {
        if (bit == 8) flag_at = o, out[o++] = 0, bit = 0;
        size_t best = 0, dist = 0;
        if (i + 2 < n) {
            size_t lim = n - i < MAXM ? n - i : MAXM;
            int32_t c = head[YH(i)];
            for (int t = 0; c >= 0 && t < TRIES && i - (size_t)c <= WIN; t++) {
                size_t l = 0;
                while (l < lim && src[c + l] == src[i + l]) l++;
                if (l > best) { best = l, dist = i - (size_t)c; if (l == lim) break; }
                int32_t nx = prev[c % WIN];
                if (nx >= c) break;  // (a slot reused by a newer position)
                c = nx;
            }
        }
        if (best >= 3) {
            size_t d = dist - 1;
            if (best >= 0x12) {
                out[o++] = (uint8_t)(d >> 8), out[o++] = (uint8_t)d, out[o++] = (uint8_t)(best - 0x12);
            } else {
                out[o++] = (uint8_t)((best - 2) << 4 | d >> 8), out[o++] = (uint8_t)d;
            }
            for (size_t k = 0; k < best; k++) YINSERT(i + k);
            i += best;
        } else {
            out[flag_at] |= (uint8_t)(0x80 >> bit);
            out[o++] = src[i];
            YINSERT(i);
            i++;
        }
        bit++;
    }
#undef YH
#undef YINSERT
    free(head), free(prev);
    *out_n = o;
    return out;
}

// ------------------------------------------------------------------ SARC
static uint32_t sarc_hash(const char *name, uint32_t mul) {
    uint32_t h = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = h * mul + *p;
    return h;
}

void sarc_init(SarcArchive *a) { memset(a, 0, sizeof *a); a->hash_mul = 0x65; }

void sarc_free(SarcArchive *a) {
    for (int i = 0; i < a->count; i++) {
        free(a->files[i].name);
        if (a->files[i].owned) free(a->files[i].data);
    }
    free(a->files);
    memset(a, 0, sizeof *a);
}

bool sarc_read(const uint8_t *d, size_t n, bool copy, SarcArchive *out) {
    sarc_init(out);
    if (!d || n < 0x20 || memcmp(d, "SARC", 4) || rd16(d + 4) != 0x14 || rd16(d + 6) != 0xFEFF) return false;
    size_t data_off = rd32(d + 12);
    if (data_off > n || memcmp(d + 0x14, "SFAT", 4) || rd16(d + 0x18) != 0xC) return false;
    uint32_t count = rd16(d + 0x1A);
    out->hash_mul = rd32(d + 0x1C);
    size_t sfnt = 0x20 + (size_t)count * 16;
    if (sfnt + 8 > data_off || memcmp(d + sfnt, "SFNT", 4)) return false;
    size_t names = sfnt + 8;
    out->files = calloc(count ? count : 1, sizeof *out->files);
    if (!out->files) return false;
    out->cap = (int)count;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *nd = d + 0x20 + (size_t)i * 16;
        uint32_t flags = rd32(nd + 4), s = rd32(nd + 8), e = rd32(nd + 12);
        if (!(flags >> 24 & 1) || s > e || data_off + e > n) goto bad;
        size_t no = names + (size_t)(flags & 0xFFFFFF) * 4;
        if (no >= data_off) goto bad;
        const uint8_t *z = memchr(d + no, 0, data_off - no);
        if (!z) goto bad;
        SarcFile *f = &out->files[out->count];
        f->name = dup_mem(d + no, (size_t)(z - (d + no)));
        if (!f->name) goto bad;
        out->count++;
        f->size = e - s;
        if (copy) {
            f->data = malloc(f->size ? f->size : 1);
            if (!f->data) goto bad;
            memcpy(f->data, d + data_off + s, f->size);
            f->owned = true;
        } else {
            f->data = (uint8_t *)(uintptr_t)(d + data_off + s);
        }
    }
    return true;
bad:
    sarc_free(out);
    return false;
}

SarcFile *sarc_find(SarcArchive *a, const char *name) {
    for (int i = 0; i < a->count; i++)
        if (!strcmp(a->files[i].name, name)) return &a->files[i];
    return NULL;
}

bool sarc_add(SarcArchive *a, const char *name, const uint8_t *data, size_t size, uint32_t align) {
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy) return false;
    if (size) memcpy(copy, data, size);
    SarcFile *f = sarc_find(a, name);
    if (f) {
        if (f->owned) free(f->data);
    } else {
        if (a->count >= a->cap) {
            int nc = a->cap ? a->cap * 2 : 8;
            void *p = realloc(a->files, sizeof *a->files * (size_t)nc);
            if (!p) return free(copy), false;
            a->files = p, a->cap = nc;
        }
        f = &a->files[a->count];
        f->name = dup_str(name);
        if (!f->name) return free(copy), false;
        a->count++;
    }
    f->data = copy, f->size = size, f->align = align, f->owned = true;
    return true;
}

bool sarc_remove(SarcArchive *a, const char *name) {
    for (int i = 0; i < a->count; i++) {
        if (strcmp(a->files[i].name, name)) continue;
        free(a->files[i].name);
        if (a->files[i].owned) free(a->files[i].data);
        memmove(&a->files[i], &a->files[i + 1], sizeof *a->files * (size_t)(a->count - i - 1));
        a->count--;
        return true;
    }
    return false;
}

uint32_t sarc_default_align(const uint8_t *data, size_t size) {
    if (size >= 4 && (!memcmp(data, "BNTX", 4) || !memcmp(data, "BNSH", 4))) return 0x1000;
    return 4;
}

typedef struct { uint32_t hash; int idx; } SarcOrder;
static int sarc_order_cmp(const void *x, const void *y) {
    const SarcOrder *a = x, *b = y;
    return a->hash < b->hash ? -1 : a->hash > b->hash ? 1 : a->idx - b->idx;
}

uint8_t *sarc_write(const SarcArchive *a, size_t *out_n) {
    if (a->count < 0 || a->count > 0xFFFF) return NULL;
    uint32_t mul = a->hash_mul ? a->hash_mul : 0x65;
    size_t count = (size_t)a->count;
    SarcOrder *ord = malloc(sizeof *ord * (count ? count : 1));
    uint32_t *al = malloc(sizeof *al * (count ? count : 1));
    uint32_t *noff = malloc(sizeof *noff * (count ? count : 1));
    if (!ord || !al || !noff) { free(ord), free(al), free(noff); return NULL; }
    uint8_t *out = NULL;
    size_t names_total = 0;
    uint32_t max_align = 4;
    for (size_t i = 0; i < count; i++) {
        const SarcFile *f = &a->files[i];
        ord[i].hash = sarc_hash(f->name, mul), ord[i].idx = (int)i;
        al[i] = f->align ? f->align : sarc_default_align(f->data, f->size);
        if (al[i] & (al[i] - 1)) goto done;  // not a power of two
        if (al[i] > max_align) max_align = al[i];
    }
    qsort(ord, count, sizeof *ord, sarc_order_cmp);
    for (size_t k = 0; k < count; k++) {  // names in node order
        noff[k] = (uint32_t)names_total;
        names_total += align_up_z(strlen(a->files[ord[k].idx].name) + 1, 4);
    }
    size_t sfnt_end = 0x20 + count * 16 + 8 + names_total;
    size_t data_off = align_up_z(sfnt_end, max_align), pos = 0;
    size_t *start = malloc(sizeof *start * (count ? count : 1));
    if (!start) goto done;
    for (size_t k = 0; k < count; k++) {
        pos = align_up_z(pos, al[ord[k].idx]);
        start[k] = pos;
        pos += a->files[ord[k].idx].size;
    }
    size_t total = data_off + pos;
    if (total > 0xFFFFFFFFu) { free(start); goto done; }
    out = calloc(total ? total : 1, 1);
    if (!out) { free(start); goto done; }
    memcpy(out, "SARC", 4);
    wr16(out + 4, 0x14), wr16(out + 6, 0xFEFF), wr32(out + 8, (uint32_t)total), wr32(out + 12, (uint32_t)data_off);
    wr16(out + 16, 0x0100), wr16(out + 18, 0);
    memcpy(out + 0x14, "SFAT", 4);
    wr16(out + 0x18, 0xC), wr16(out + 0x1A, (uint32_t)count), wr32(out + 0x1C, mul);
    size_t sfnt = 0x20 + count * 16;
    memcpy(out + sfnt, "SFNT", 4);
    wr16(out + sfnt + 4, 8);
    for (size_t k = 0; k < count; k++) {
        const SarcFile *f = &a->files[ord[k].idx];
        uint8_t *nd = out + 0x20 + k * 16;
        wr32(nd, ord[k].hash), wr32(nd + 4, 0x01000000u | noff[k] / 4);
        wr32(nd + 8, (uint32_t)start[k]), wr32(nd + 12, (uint32_t)(start[k] + f->size));
        memcpy(out + sfnt + 8 + noff[k], f->name, strlen(f->name));
        if (f->size) memcpy(out + data_off + start[k], f->data, f->size);
    }
    free(start);
    *out_n = total;
done:
    free(ord), free(al), free(noff);
    return out;
}

// ------------------------------------------------------------------ AAMP
static int aamp_fixed_size(int t) {
    switch (t) {
    case AAMP_BOOL: case AAMP_F32: case AAMP_INT: case AAMP_U32: return 4;
    case AAMP_VEC2: return 8;
    case AAMP_VEC3: return 12;
    case AAMP_VEC4: case AAMP_COLOR: case AAMP_QUAT: return 16;
    case AAMP_CURVE1: return 128;
    case AAMP_CURVE2: return 256;
    case AAMP_CURVE3: return 384;
    case AAMP_CURVE4: return 512;
    default: return -1;
    }
}
static bool aamp_is_string(int t) { return t == AAMP_STRING32 || t == AAMP_STRING64 || t == AAMP_STRING256 || t == AAMP_STRING_REF; }
static bool aamp_is_buffer(int t) { return t == AAMP_BUFFER_INT || t == AAMP_BUFFER_F32 || t == AAMP_BUFFER_U32 || t == AAMP_BUFFER_BINARY; }
static size_t aamp_string_cap(int t) { return t == AAMP_STRING32 ? 32 : t == AAMP_STRING64 ? 64 : t == AAMP_STRING256 ? 256 : (size_t)-1; }

static void aamp_param_free(AampParam *p) { free(p->data), free(p->str); }
static void aamp_obj_free(AampObj *o) {
    for (int i = 0; i < o->n; i++) aamp_param_free(&o->params[i]);
    free(o->params);
    memset(o, 0, sizeof *o);
}
void aamp_list_free_contents(AampList *l) {
    for (int i = 0; i < l->nlists; i++) aamp_list_free_contents(&l->lists[i]);
    for (int i = 0; i < l->nobjs; i++) aamp_obj_free(&l->objs[i]);
    free(l->lists), free(l->objs);
    l->lists = NULL, l->objs = NULL, l->nlists = l->cap_lists = l->nobjs = l->cap_objs = 0;
}
void aamp_free(Aamp *a) {
    aamp_list_free_contents(&a->root);
    free(a->pio_type), free(a->tail);
    memset(a, 0, sizeof *a);
}

typedef struct {
    const uint8_t *d;
    size_t n;
    int lists_left, objs_left, params_left;  // node budget (header counts, with slack)
} AampRd;

static bool aamp_rd_list(AampRd *r, size_t off, AampList *l, int depth) {
    if (depth > 64 || off > r->n || r->n - off < 12 || (off & 3)) return false;
    const uint8_t *p = r->d + off;
    l->name = rd32(p);
    size_t lo = off + (size_t)rd16(p + 4) * 4, nl = rd16(p + 6), oo = off + (size_t)rd16(p + 8) * 4, no = rd16(p + 10);
    if ((nl && (lo > r->n || r->n - lo < nl * 12)) || (no && (oo > r->n || r->n - oo < no * 8))) return false;
    if ((int)nl > r->lists_left || (int)no > r->objs_left) return false;
    r->lists_left -= (int)nl, r->objs_left -= (int)no;
    if (nl) {
        l->lists = calloc(nl, sizeof *l->lists);
        if (!l->lists) return false;
        l->cap_lists = (int)nl;
        for (size_t i = 0; i < nl; i++) {
            l->nlists++;
            if (!aamp_rd_list(r, lo + i * 12, &l->lists[i], depth + 1)) return false;
        }
    }
    if (no) {
        l->objs = calloc(no, sizeof *l->objs);
        if (!l->objs) return false;
        l->cap_objs = (int)no;
    }
    for (size_t i = 0; i < no; i++) {
        AampObj *o = &l->objs[i];
        l->nobjs++;
        const uint8_t *q = r->d + oo + i * 8;
        size_t po = oo + i * 8 + (size_t)rd16(q + 4) * 4, np = rd16(q + 6);
        o->name = rd32(q);
        if (np && (po > r->n || r->n - po < np * 8)) return false;
        if ((int)np > r->params_left) return false;
        r->params_left -= (int)np;
        if (!np) continue;
        o->params = calloc(np, sizeof *o->params);
        if (!o->params) return false;
        o->cap = (int)np;
        for (size_t k = 0; k < np; k++) {
            AampParam *pp = &o->params[k];
            o->n++;
            size_t at = po + k * 8;
            uint32_t w = rd32(r->d + at + 4);
            pp->name = rd32(r->d + at);
            pp->type = (uint8_t)(w >> 24);
            size_t dof = at + (size_t)(w & 0xFFFFFF) * 4;
            if (pp->type > AAMP_STRING_REF || dof > r->n) return false;
            if (aamp_is_string(pp->type)) {
                const uint8_t *z = memchr(r->d + dof, 0, r->n - dof);
                if (!z) return false;
                pp->str = dup_mem(r->d + dof, (size_t)(z - (r->d + dof)));
                if (!pp->str) return false;
            } else if (aamp_is_buffer(pp->type)) {
                if (dof < 0x34 || dof - 4 > r->n || r->n - (dof - 4) < 4) return false;
                size_t cnt = rd32(r->d + dof - 4);
                size_t bytes = pp->type == AAMP_BUFFER_BINARY ? cnt : cnt * 4;
                if (cnt > r->n || bytes > r->n - dof) return false;
                pp->size = (uint32_t)bytes;
                pp->data = malloc(bytes ? bytes : 1);
                if (!pp->data) return false;
                memcpy(pp->data, r->d + dof, bytes);
            } else {
                size_t sz = (size_t)aamp_fixed_size(pp->type);
                if (r->n - dof < sz) return false;
                pp->size = (uint32_t)sz;
                pp->data = malloc(sz);
                if (!pp->data) return false;
                memcpy(pp->data, r->d + dof, sz);
            }
        }
    }
    return true;
}

bool aamp_read(const uint8_t *d, size_t n, Aamp *out) {
    memset(out, 0, sizeof *out);
    if (!d || n < 0x34 || memcmp(d, "AAMP", 4)) return false;
    uint32_t version = rd32(d + 4), flags = rd32(d + 8), fsz = rd32(d + 12);
    if (version != 2 || !(flags & 1) || fsz > n || fsz < 0x34) return false;
    out->version = version, out->flags = flags, out->pio_version = rd32(d + 16);
    uint32_t pio = rd32(d + 20), nl = rd32(d + 24), no = rd32(d + 28), np = rd32(d + 32);
    uint32_t dsz = rd32(d + 36), ssz = rd32(d + 40), usz = rd32(d + 44);
    if (pio > fsz - 0x30 || (pio & 3) || nl < 1 || nl > 0x100000 || no > 0x100000 || np > 0x400000) return false;
    n = fsz;
    AampRd r = {d, n, (int)nl * 2 + 16, (int)no * 2 + 16, (int)np * 2 + 16};
    r.lists_left--;  // (the root)
    size_t root = 0x30 + pio;
    out->pio_type_len = pio;
    out->pio_type = malloc(pio ? pio : 1);
    if (!out->pio_type) return false;
    memcpy(out->pio_type, d + 0x30, pio);
    if (!aamp_rd_list(&r, root, &out->root, 0)) goto bad;
    {
        size_t used = root + (size_t)nl * 12 + (size_t)no * 8 + (size_t)np * 8 + dsz + ssz;
        if (usz && used <= n) {
            out->tail_len = (uint32_t)(n - used);
            out->tail = malloc(out->tail_len ? out->tail_len : 1);
            if (!out->tail) goto bad;
            memcpy(out->tail, d + used, out->tail_len);
        }
    }
    return true;
bad:
    aamp_free(out);
    return false;
}

// -- tree queries / edits
AampList *aamp_list_get(AampList *l, uint32_t name) {
    for (int i = 0; i < l->nlists; i++)
        if (l->lists[i].name == name) return &l->lists[i];
    return NULL;
}
AampObj *aamp_obj_get(AampList *l, uint32_t name) {
    for (int i = 0; i < l->nobjs; i++)
        if (l->objs[i].name == name) return &l->objs[i];
    return NULL;
}
AampParam *aamp_param_get(AampObj *o, uint32_t name) {
    for (int i = 0; i < o->n; i++)
        if (o->params[i].name == name) return &o->params[i];
    return NULL;
}
bool aamp_param_set_string(AampParam *p, const char *s) {
    if (!aamp_is_string(p->type) || strlen(s) >= aamp_string_cap(p->type)) return false;
    char *c = dup_str(s);
    if (!c) return false;
    free(p->str);
    p->str = c;
    return true;
}
static bool aamp_set_word(AampParam *p, uint32_t v, int t1, int t2) {
    if ((p->type != t1 && p->type != t2) || !p->data || p->size < 4) return false;
    wr32(p->data, v);
    return true;
}
bool aamp_param_set_bool(AampParam *p, bool v) { return aamp_set_word(p, v ? 1 : 0, AAMP_BOOL, AAMP_BOOL); }
bool aamp_param_set_int(AampParam *p, int32_t v) { return aamp_set_word(p, (uint32_t)v, AAMP_INT, AAMP_U32); }
bool aamp_param_set_f32(AampParam *p, float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    return aamp_set_word(p, u, AAMP_F32, AAMP_F32);
}

AampObj *aamp_list_add_obj(AampList *l, uint32_t name) {
    GROW(l->objs, l->nobjs, l->cap_objs);
    AampObj *o = &l->objs[l->nobjs++];
    memset(o, 0, sizeof *o);
    o->name = name;
    return o;
}
AampList *aamp_list_add_list(AampList *l, uint32_t name) {
    GROW(l->lists, l->nlists, l->cap_lists);
    AampList *c = &l->lists[l->nlists++];
    memset(c, 0, sizeof *c);
    c->name = name;
    return c;
}
bool aamp_list_remove_obj(AampList *l, uint32_t name) {
    for (int i = 0; i < l->nobjs; i++) {
        if (l->objs[i].name != name) continue;
        aamp_obj_free(&l->objs[i]);
        memmove(&l->objs[i], &l->objs[i + 1], sizeof *l->objs * (size_t)(l->nobjs - i - 1));
        l->nobjs--;
        return true;
    }
    return false;
}
void aamp_list_clear_objs(AampList *l) {
    for (int i = 0; i < l->nobjs; i++) aamp_obj_free(&l->objs[i]);
    l->nobjs = 0;
}
AampParam *aamp_obj_add_param(AampObj *o, uint32_t name, AampType type) {
    if ((int)type < 0 || type > AAMP_STRING_REF) return NULL;
    GROW(o->params, o->n, o->cap);
    AampParam *p = &o->params[o->n];
    memset(p, 0, sizeof *p);
    p->name = name, p->type = (uint8_t)type;
    if (aamp_is_string(type)) {
        p->str = dup_str("");
        if (!p->str) return NULL;
    } else if (!aamp_is_buffer(type)) {
        p->size = (uint32_t)aamp_fixed_size(type);
        p->data = calloc(1, p->size);
        if (!p->data) return NULL;
    }
    o->n++;
    return p;
}
AampParam *aamp_obj_add_string(AampObj *o, uint32_t name, AampType type, const char *s) {
    if (!aamp_is_string(type)) return NULL;
    AampParam *p = aamp_obj_add_param(o, name, type);
    if (p && !aamp_param_set_string(p, s)) {
        o->n--;
        aamp_param_free(p);
        return NULL;
    }
    return p;
}
bool aamp_obj_remove_param(AampObj *o, uint32_t name) {
    for (int i = 0; i < o->n; i++) {
        if (o->params[i].name != name) continue;
        aamp_param_free(&o->params[i]);
        memmove(&o->params[i], &o->params[i + 1], sizeof *o->params * (size_t)(o->n - i - 1));
        o->n--;
        return true;
    }
    return false;
}
bool aamp_obj_clone(AampObj *dst, const AampObj *src) {
    memset(dst, 0, sizeof *dst);
    dst->name = src->name;
    if (!src->n) return true;
    dst->params = calloc((size_t)src->n, sizeof *dst->params);
    if (!dst->params) return false;
    dst->cap = src->n;
    for (int i = 0; i < src->n; i++) {
        const AampParam *s = &src->params[i];
        AampParam *p = &dst->params[i];
        dst->n++;
        *p = *s;
        p->data = NULL, p->str = NULL;
        if (s->str && !(p->str = dup_str(s->str))) return false;
        if (s->data) {
            p->data = malloc(s->size ? s->size : 1);
            if (!p->data) return false;
            memcpy(p->data, s->data, s->size);
        }
    }
    return true;
}
bool aamp_list_clone(AampList *dst, const AampList *src) {
    memset(dst, 0, sizeof *dst);
    dst->name = src->name;
    if (src->nlists) {
        dst->lists = calloc((size_t)src->nlists, sizeof *dst->lists);
        if (!dst->lists) return false;
        dst->cap_lists = src->nlists;
        for (int i = 0; i < src->nlists; i++) {
            dst->nlists++;
            if (!aamp_list_clone(&dst->lists[i], &src->lists[i])) return false;
        }
    }
    if (src->nobjs) {
        dst->objs = calloc((size_t)src->nobjs, sizeof *dst->objs);
        if (!dst->objs) return false;
        dst->cap_objs = src->nobjs;
        for (int i = 0; i < src->nobjs; i++) {
            dst->nobjs++;
            if (!aamp_obj_clone(&dst->objs[i], &src->objs[i])) return false;
        }
    }
    return true;
}

static bool aamp_param_equal(const AampParam *a, const AampParam *b) {
    if (a->name != b->name || a->type != b->type) return false;
    if (aamp_is_string(a->type)) return !strcmp(a->str ? a->str : "", b->str ? b->str : "");
    return a->size == b->size && (!a->size || !memcmp(a->data, b->data, a->size));
}
static bool aamp_list_equal(const AampList *a, const AampList *b) {
    if (a->name != b->name || a->nlists != b->nlists || a->nobjs != b->nobjs) return false;
    for (int i = 0; i < a->nobjs; i++) {
        const AampObj *x = &a->objs[i], *y = &b->objs[i];
        if (x->name != y->name || x->n != y->n) return false;
        for (int k = 0; k < x->n; k++)
            if (!aamp_param_equal(&x->params[k], &y->params[k])) return false;
    }
    for (int i = 0; i < a->nlists; i++)
        if (!aamp_list_equal(&a->lists[i], &b->lists[i])) return false;
    return true;
}
bool aamp_equal(const Aamp *a, const Aamp *b) {
    return a->version == b->version && a->flags == b->flags && a->pio_version == b->pio_version &&
           a->pio_type_len == b->pio_type_len && !memcmp(a->pio_type, b->pio_type, a->pio_type_len) &&
           aamp_list_equal(&a->root, &b->root);
}

// -- writer
typedef struct {
    Buf data, str;
    char **sname;  // distinct strings of the string section, and their offsets in it
    uint32_t *soff;
    size_t sn, scap;
    uint32_t lc, oc, pc;  // next free list / object / param slot (absolute offsets)
    uint32_t data_base, str_base;
    bool err, big;
} AampWr;

static void aamp_count(const AampList *l, uint32_t *nl, uint32_t *no, uint32_t *np) {
    (*nl) += 1, *no += (uint32_t)l->nobjs;
    for (int i = 0; i < l->nobjs; i++) *np += (uint32_t)l->objs[i].n;
    for (int i = 0; i < l->nlists; i++) aamp_count(&l->lists[i], nl, no, np);
}

static uint32_t aamp_wr_string(AampWr *w, const char *s) {
    for (size_t i = 0; i < w->sn; i++)
        if (!strcmp(w->sname[i], s)) return w->soff[i];
    if (w->sn == w->scap) {
        size_t nc = w->scap ? w->scap * 2 : 64;
        char **a = realloc(w->sname, nc * sizeof *a);
        if (a) w->sname = a;
        uint32_t *b = realloc(w->soff, nc * sizeof *b);
        if (b) w->soff = b;
        if (!a || !b) return w->err = true, 0;
        w->scap = nc;
    }
    uint32_t off = (uint32_t)w->str.n;
    buf_put(&w->str, s, strlen(s) + 1);
    buf_pad(&w->str, 4);
    w->sname[w->sn] = (char *)(uintptr_t)s;  // (the tree outlives the writer)
    w->soff[w->sn++] = off;
    return off;
}

// finds block (len bytes, 4-aligned position) in the data section or appends it; returns its offset
static uint32_t aamp_wr_data(AampWr *w, const uint8_t *blk, size_t len) {
    if (w->data.n >= len) {
        for (size_t o = 0; o + len <= w->data.n; o += 4)
            if (!memcmp(w->data.p + o, blk, len)) return (uint32_t)o;
    }
    uint32_t off = (uint32_t)w->data.n;
    buf_put(&w->data, blk, len);
    return off;
}

// pass 1, in the order the data and string sections are laid out: a list's objects' parameters, then its child lists
static void aamp_prepass(AampWr *w, const AampList *l) {
    for (int i = 0; i < l->nobjs; i++) {
        AampObj *o = &l->objs[i];
        for (int k = 0; k < o->n; k++) {
            AampParam *p = &o->params[k];
            if (aamp_is_string(p->type)) {
                p->scratch = aamp_wr_string(w, p->str ? p->str : "");
            } else if (aamp_is_buffer(p->type)) {
                size_t padded = align_up_z(p->size, 4), cnt = p->type == AAMP_BUFFER_BINARY ? p->size : p->size / 4;
                uint8_t *blk = calloc(1, 4 + padded);
                if (!blk) { w->err = true; return; }
                wr32(blk, (uint32_t)cnt);
                if (p->size) memcpy(blk + 4, p->data, p->size);
                p->scratch = aamp_wr_data(w, blk, 4 + padded) + 4;
                free(blk);
            } else {
                p->scratch = aamp_wr_data(w, p->data, p->size);
            }
        }
    }
    for (int i = 0; i < l->nlists; i++) aamp_prepass(w, &l->lists[i]);
}

// pass 2: the structures. Child list arrays and object arrays are reserved depth-first in the order lists are
// visited; parameter arrays after the children (so the deepest lists' parameters come first).
static void aamp_place(AampWr *w, uint8_t *out, const AampList *l, uint32_t self) {
    uint32_t my_lc = w->lc, my_oc = w->oc;
    w->lc += (uint32_t)l->nlists * 12, w->oc += (uint32_t)l->nobjs * 8;
    uint32_t rl = (my_lc - self) / 4, ro = (my_oc - self) / 4;
    if (rl > 0xFFFF || ro > 0xFFFF || l->nlists > 0xFFFF || l->nobjs > 0xFFFF) w->big = true;
    wr32(out + self, l->name), wr16(out + self + 4, rl), wr16(out + self + 6, (uint32_t)l->nlists);
    wr16(out + self + 8, ro), wr16(out + self + 10, (uint32_t)l->nobjs);
    for (int i = 0; i < l->nlists; i++) aamp_place(w, out, &l->lists[i], my_lc + 12u * (uint32_t)i);
    for (int j = 0; j < l->nobjs; j++) {
        const AampObj *o = &l->objs[j];
        uint32_t oself = my_oc + 8u * (uint32_t)j, pbase = w->pc;
        w->pc += (uint32_t)o->n * 8;
        if ((pbase - oself) / 4 > 0xFFFF || o->n > 0xFFFF) w->big = true;
        wr32(out + oself, o->name), wr16(out + oself + 4, (pbase - oself) / 4), wr16(out + oself + 6, (uint32_t)o->n);
        for (int k = 0; k < o->n; k++) {
            const AampParam *p = &o->params[k];
            uint32_t at = pbase + 8u * (uint32_t)k;
            uint32_t target = (aamp_is_string(p->type) ? w->str_base : w->data_base) + p->scratch;
            if ((target - at) / 4 > 0xFFFFFF) w->big = true;
            wr32(out + at, p->name), wr32(out + at + 4, (uint32_t)p->type << 24 | ((target - at) / 4 & 0xFFFFFF));
        }
    }
}

uint8_t *aamp_write(Aamp *a, size_t *out_n) {
    uint32_t nl = 0, no = 0, np = 0;
    aamp_count(&a->root, &nl, &no, &np);
    AampWr w;
    memset(&w, 0, sizeof w);
    aamp_prepass(&w, &a->root);
    uint8_t *out = NULL;
    if (w.err || w.data.err || w.str.err) goto done;
    {
        uint32_t root = 0x30 + a->pio_type_len;
        uint32_t params_end = root + nl * 12 + no * 8 + np * 8;
        w.data_base = params_end, w.str_base = params_end + (uint32_t)w.data.n;
        size_t total = (size_t)w.str_base + w.str.n + a->tail_len;
        if (total > 0xFFFFFFF0u) goto done;
        out = calloc(total, 1);
        if (!out) goto done;
        memcpy(out, "AAMP", 4);
        wr32(out + 4, a->version), wr32(out + 8, a->flags), wr32(out + 12, (uint32_t)total), wr32(out + 16, a->pio_version);
        wr32(out + 20, a->pio_type_len), wr32(out + 24, nl), wr32(out + 28, no), wr32(out + 32, np);
        wr32(out + 36, (uint32_t)w.data.n), wr32(out + 40, (uint32_t)w.str.n), wr32(out + 44, a->tail_len ? 1u : 0u);
        // (the unknown section size is not known: the tail is kept, its length is the file's remainder)
        if (a->tail_len) wr32(out + 44, a->tail_len);
        memcpy(out + 0x30, a->pio_type, a->pio_type_len);
        w.lc = root + 12, w.oc = root + nl * 12, w.pc = root + nl * 12 + no * 8;
        aamp_place(&w, out, &a->root, root);
        if (w.big) { free(out); out = NULL; goto done; }
        if (w.data.n) memcpy(out + w.data_base, w.data.p, w.data.n);
        if (w.str.n) memcpy(out + w.str_base, w.str.p, w.str.n);
        if (a->tail_len) memcpy(out + w.str_base + w.str.n, a->tail, a->tail_len);
        *out_n = total;
    }
done:
    free(w.data.p), free(w.str.p), free(w.sname), free(w.soff);
    return out;
}

// ------------------------------------------------------------------ BYML
void byml_node_free(BymlNode *n) {
    switch (n->type) {
    case BYML_STRING: free(n->v.str); break;
    case BYML_ARRAY:
        for (int i = 0; i < n->v.arr.n; i++) byml_node_free(&n->v.arr.items[i]);
        free(n->v.arr.items);
        break;
    case BYML_HASH:
        for (int i = 0; i < n->v.hash.n; i++) free(n->v.hash.items[i].key), byml_node_free(&n->v.hash.items[i].val);
        free(n->v.hash.items);
        break;
    default: break;
    }
    memset(n, 0, sizeof *n);
    n->type = BYML_NULL;
}
void byml_free(Byml *b) {
    byml_node_free(&b->root);
    b->version = 0;
}

typedef struct {
    const uint8_t *d;
    size_t n;
    const char **keys, **strs;
    uint32_t nkeys, nstrs;
    size_t budget;
} BymlRd;

static bool byml_rd_table(const uint8_t *d, size_t n, size_t off, const char ***out, uint32_t *cnt) {
    *out = NULL, *cnt = 0;
    if (!off) return true;
    if (off > n || n - off < 4 || (off & 3) || d[off] != 0xC2) return false;
    uint32_t c = rd32(d + off) >> 8;
    if (c > (n - off) / 4) return false;
    if (n - off < 4 + ((size_t)c + 1) * 4) return false;
    const char **t = malloc(sizeof *t * (c ? c : 1));
    if (!t) return false;
    for (uint32_t i = 0; i < c; i++) {
        size_t so = off + rd32(d + off + 4 + 4 * (size_t)i);
        if (so >= n || !memchr(d + so, 0, n - so)) return free(t), false;
        t[i] = (const char *)d + so;
    }
    *out = t, *cnt = c;
    return true;
}

static bool byml_rd_node(BymlRd *r, uint8_t type, uint32_t v, BymlNode *out, int depth) {
    if (depth > 64 || r->budget == 0) return false;
    r->budget--;
    out->type = type;
    switch (type) {
    case BYML_STRING:
        if (v >= r->nstrs) return false;
        out->v.str = dup_str(r->strs[v]);
        return out->v.str != NULL;
    case BYML_BOOL: out->v.b = v != 0; return true;
    case BYML_INT: out->v.i = (int32_t)v; return true;
    case BYML_UINT: out->v.u = v; return true;
    case BYML_FLOAT: memcpy(&out->v.f, &v, 4); return true;
    case BYML_NULL: return true;
    case BYML_INT64: case BYML_UINT64: case BYML_DOUBLE: {
        if (v > r->n || r->n - v < 8) return false;
        uint64_t x = (uint64_t)rd32(r->d + v) | (uint64_t)rd32(r->d + v + 4) << 32;
        memcpy(&out->v, &x, 8);
        return true;
    }
    case BYML_ARRAY: {
        if ((v & 3) || v > r->n || r->n - v < 4 || r->d[v] != BYML_ARRAY) return false;
        size_t cnt = rd32(r->d + v) >> 8, vo = (size_t)v + 4 + align_up_z(cnt, 4);
        if (cnt > r->n || r->n - v < 4 + align_up_z(cnt, 4) + cnt * 4) return false;
        if (cnt) {
            out->v.arr.items = calloc(cnt, sizeof *out->v.arr.items);
            if (!out->v.arr.items) return false;
            out->v.arr.cap = (int)cnt;
        }
        for (size_t i = 0; i < cnt; i++) {
            out->v.arr.n++;
            out->v.arr.items[i].type = BYML_NULL;
            if (!byml_rd_node(r, r->d[v + 4 + i], rd32(r->d + vo + 4 * i), &out->v.arr.items[i], depth + 1)) return false;
        }
        return true;
    }
    case BYML_HASH: {
        if ((v & 3) || v > r->n || r->n - v < 4 || r->d[v] != BYML_HASH) return false;
        size_t cnt = rd32(r->d + v) >> 8;
        if (cnt > r->n || r->n - v < 4 + cnt * 8) return false;
        if (cnt) {
            out->v.hash.items = calloc(cnt, sizeof *out->v.hash.items);
            if (!out->v.hash.items) return false;
            out->v.hash.cap = (int)cnt;
        }
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t *e = r->d + v + 4 + i * 8;
            BymlEntry *en = &out->v.hash.items[i];
            en->val.type = BYML_NULL;
            out->v.hash.n++;
            uint32_t ki = rd32(e) & 0xFFFFFF;
            if (ki >= r->nkeys) return false;
            en->key = dup_str(r->keys[ki]);
            if (!en->key) return false;
            if (!byml_rd_node(r, e[3], rd32(e + 4), &en->val, depth + 1)) return false;
        }
        return true;
    }
    default: return false;
    }
}

bool byml_read(const uint8_t *d, size_t n, Byml *out) {
    memset(out, 0, sizeof *out);
    out->root.type = BYML_NULL;
    if (!d || n < 16 || memcmp(d, "YB", 2)) return false;
    uint16_t ver = rd16(d + 2);
    if (ver < 1 || ver > 3) return false;
    BymlRd r = {d, n, NULL, NULL, 0, 0, 8 * n + 4096};
    size_t root = rd32(d + 12);
    bool ok = byml_rd_table(d, n, rd32(d + 4), &r.keys, &r.nkeys) && byml_rd_table(d, n, rd32(d + 8), &r.strs, &r.nstrs) &&
              root + 4 <= n && (d[root] == BYML_HASH || d[root] == BYML_ARRAY) &&
              byml_rd_node(&r, d[root], (uint32_t)root, &out->root, 0);
    free(r.keys), free(r.strs);
    if (!ok) {
        byml_node_free(&out->root);
        return false;
    }
    out->version = ver;
    return true;
}

bool byml_equal(const BymlNode *a, const BymlNode *b) {
    if (a->type != b->type) return false;
    switch (a->type) {
    case BYML_STRING: return !strcmp(a->v.str, b->v.str);
    case BYML_BOOL: return a->v.b == b->v.b;
    case BYML_INT: return a->v.i == b->v.i;
    case BYML_UINT: case BYML_FLOAT: return a->v.u == b->v.u;  // (a float by its bits)
    case BYML_INT64: case BYML_UINT64: case BYML_DOUBLE: return a->v.u64 == b->v.u64;
    case BYML_NULL: return true;
    case BYML_ARRAY:
        if (a->v.arr.n != b->v.arr.n) return false;
        for (int i = 0; i < a->v.arr.n; i++)
            if (!byml_equal(&a->v.arr.items[i], &b->v.arr.items[i])) return false;
        return true;
    case BYML_HASH:
        if (a->v.hash.n != b->v.hash.n) return false;
        for (int i = 0; i < a->v.hash.n; i++) {  // (entries are matched by key: their order is not part of the tree)
            const BymlEntry *x = &a->v.hash.items[i], *y = NULL;
            for (int k = 0; k < b->v.hash.n && !y; k++) {
                const BymlEntry *c = &b->v.hash.items[(i + k) % b->v.hash.n];
                if (!strcmp(c->key, x->key)) y = c;
            }
            if (!y || !byml_equal(&x->val, &y->val)) return false;
        }
        return true;
    default: return false;
    }
}

bool byml_node_clone(BymlNode *dst, const BymlNode *src) {
    memset(dst, 0, sizeof *dst);
    dst->type = src->type;
    switch (src->type) {
    case BYML_STRING:
        dst->v.str = dup_str(src->v.str);
        return dst->v.str != NULL;
    case BYML_ARRAY:
        if (src->v.arr.n) {
            dst->v.arr.items = calloc((size_t)src->v.arr.n, sizeof *dst->v.arr.items);
            if (!dst->v.arr.items) return false;
            dst->v.arr.cap = src->v.arr.n;
        }
        for (int i = 0; i < src->v.arr.n; i++) {
            dst->v.arr.items[i].type = BYML_NULL;
            dst->v.arr.n++;
            if (!byml_node_clone(&dst->v.arr.items[i], &src->v.arr.items[i])) return false;
        }
        return true;
    case BYML_HASH:
        if (src->v.hash.n) {
            dst->v.hash.items = calloc((size_t)src->v.hash.n, sizeof *dst->v.hash.items);
            if (!dst->v.hash.items) return false;
            dst->v.hash.cap = src->v.hash.n;
        }
        for (int i = 0; i < src->v.hash.n; i++) {
            BymlEntry *e = &dst->v.hash.items[i];
            e->val.type = BYML_NULL;
            dst->v.hash.n++;
            e->key = dup_str(src->v.hash.items[i].key);
            if (!e->key || !byml_node_clone(&e->val, &src->v.hash.items[i].val)) return false;
        }
        return true;
    default: dst->v = src->v; return true;
    }
}

BymlNode *byml_hash_get(BymlNode *h, const char *key) {
    if (!h || h->type != BYML_HASH) return NULL;
    for (int i = 0; i < h->v.hash.n; i++)
        if (!strcmp(h->v.hash.items[i].key, key)) return &h->v.hash.items[i].val;
    return NULL;
}
BymlNode *byml_arr_at(BymlNode *a, int i) { return a && a->type == BYML_ARRAY && i >= 0 && i < a->v.arr.n ? &a->v.arr.items[i] : NULL; }

// the node of key (made, as null, when absent); its previous content is freed
static BymlNode *byml_hash_slot(BymlNode *h, const char *key) {
    if (!h || h->type != BYML_HASH) return NULL;
    BymlNode *n = byml_hash_get(h, key);
    if (n) return byml_node_free(n), n;
    if (h->v.hash.n >= h->v.hash.cap) {
        int nc = h->v.hash.cap ? h->v.hash.cap * 2 : 4;
        void *p = realloc(h->v.hash.items, sizeof *h->v.hash.items * (size_t)nc);
        if (!p) return NULL;
        h->v.hash.items = p, h->v.hash.cap = nc;
    }
    BymlEntry *e = &h->v.hash.items[h->v.hash.n];
    e->key = dup_str(key);
    if (!e->key) return NULL;
    h->v.hash.n++;
    memset(&e->val, 0, sizeof e->val);
    e->val.type = BYML_NULL;
    return &e->val;
}
bool byml_hash_set_string(BymlNode *h, const char *key, const char *s) {
    char *c = dup_str(s);
    BymlNode *n = c ? byml_hash_slot(h, key) : NULL;
    if (!n) return free(c), false;
    n->type = BYML_STRING, n->v.str = c;
    return true;
}
bool byml_hash_set_int(BymlNode *h, const char *key, int64_t v) {
    BymlNode *old = byml_hash_get(h, key);
    bool as_uint = old && old->type == BYML_UINT;
    BymlNode *n = byml_hash_slot(h, key);
    if (!n) return false;
    if (as_uint) n->type = BYML_UINT, n->v.u = (uint32_t)v;
    else n->type = BYML_INT, n->v.i = (int32_t)v;
    return true;
}
bool byml_hash_set_float(BymlNode *h, const char *key, float v) {
    BymlNode *n = byml_hash_slot(h, key);
    if (!n) return false;
    n->type = BYML_FLOAT, n->v.f = v;
    return true;
}
bool byml_hash_set_bool(BymlNode *h, const char *key, bool v) {
    BymlNode *n = byml_hash_slot(h, key);
    if (!n) return false;
    n->type = BYML_BOOL, n->v.b = v;
    return true;
}
bool byml_hash_put(BymlNode *h, const char *key, BymlNode *val) {
    BymlNode *n = byml_hash_slot(h, key);
    if (!n) return false;
    *n = *val;
    memset(val, 0, sizeof *val);
    val->type = BYML_NULL;
    return true;
}
bool byml_hash_remove(BymlNode *h, const char *key) {
    if (!h || h->type != BYML_HASH) return false;
    for (int i = 0; i < h->v.hash.n; i++) {
        if (strcmp(h->v.hash.items[i].key, key)) continue;
        free(h->v.hash.items[i].key);
        byml_node_free(&h->v.hash.items[i].val);
        memmove(&h->v.hash.items[i], &h->v.hash.items[i + 1], sizeof *h->v.hash.items * (size_t)(h->v.hash.n - i - 1));
        h->v.hash.n--;
        return true;
    }
    return false;
}
bool byml_arr_insert(BymlNode *a, int idx, BymlNode *item) {
    if (!a || a->type != BYML_ARRAY || idx < 0 || idx > a->v.arr.n) return false;
    GROW(a->v.arr.items, a->v.arr.n, a->v.arr.cap);
    memmove(&a->v.arr.items[idx + 1], &a->v.arr.items[idx], sizeof *a->v.arr.items * (size_t)(a->v.arr.n - idx));
    a->v.arr.items[idx] = *item;
    a->v.arr.n++;
    memset(item, 0, sizeof *item);
    item->type = BYML_NULL;
    return true;
}
bool byml_arr_remove(BymlNode *a, int idx) {
    if (!a || a->type != BYML_ARRAY || idx < 0 || idx >= a->v.arr.n) return false;
    byml_node_free(&a->v.arr.items[idx]);
    memmove(&a->v.arr.items[idx], &a->v.arr.items[idx + 1], sizeof *a->v.arr.items * (size_t)(a->v.arr.n - idx - 1));
    a->v.arr.n--;
    return true;
}
void byml_node_set_uint(BymlNode *n, uint32_t v) {
    byml_node_free(n);
    n->type = BYML_UINT, n->v.u = v;
}

// -- writer
typedef struct { char **v; size_t n, cap; } StrSet;
static bool strset_add(StrSet *s, char *x) {
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 256;
        void *p = realloc(s->v, nc * sizeof *s->v);
        if (!p) return false;
        s->v = p, s->cap = nc;
    }
    s->v[s->n++] = x;
    return true;
}
static int str_ptr_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void strset_finish(StrSet *s) {  // sort by byte order, drop duplicates
    if (s->n > 1) qsort(s->v, s->n, sizeof *s->v, str_ptr_cmp);
    size_t k = 0;
    for (size_t i = 0; i < s->n; i++)
        if (!k || strcmp(s->v[k - 1], s->v[i])) s->v[k++] = s->v[i];
    s->n = k;
}
static bool byml_collect(const BymlNode *n, StrSet *keys, StrSet *strs) {
    if (n->type == BYML_STRING) return strset_add(strs, n->v.str);
    if (n->type == BYML_ARRAY) {
        for (int i = 0; i < n->v.arr.n; i++)
            if (!byml_collect(&n->v.arr.items[i], keys, strs)) return false;
    } else if (n->type == BYML_HASH) {
        for (int i = 0; i < n->v.hash.n; i++)
            if (!strset_add(keys, n->v.hash.items[i].key) || !byml_collect(&n->v.hash.items[i].val, keys, strs)) return false;
    }
    return true;
}
static uint32_t strset_index(const StrSet *s, const char *x) {
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(s->v[mid], x);
        if (!c) return (uint32_t)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0xFFFFFFFFu;
}
static void byml_put_table(Buf *b, const StrSet *s) {
    size_t base = b->n;
    buf_u32(b, 0xC2u | (uint32_t)s->n << 8);
    size_t offs = b->n;
    buf_zero(b, (s->n + 1) * 4);
    for (size_t i = 0; i < s->n; i++) {
        if (b->err) return;
        wr32(b->p + offs + 4 * i, (uint32_t)(b->n - base));
        buf_put(b, s->v[i], strlen(s->v[i]) + 1);
    }
    wr32(b->p + offs + 4 * s->n, (uint32_t)(b->n - base));
    buf_pad(b, 4);
}

typedef struct { uint64_t h; uint32_t off, len; } DedupSlot;
typedef struct {
    Buf out;
    StrSet keys, strs;
    DedupSlot *tab;
    size_t tab_cap, tab_n;
    bool err;
} BymlWr;

static uint64_t fnv64(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h | 1;
}
// returns the offset of an identical container already written, or appends this one
static uint32_t byml_emit(BymlWr *w, const Buf *blk) {
    if (w->tab_n * 2 >= w->tab_cap) {
        size_t nc = w->tab_cap ? w->tab_cap * 2 : 1024;
        DedupSlot *t = calloc(nc, sizeof *t);
        if (!t) return w->err = true, 0;
        for (size_t i = 0; i < w->tab_cap; i++)
            if (w->tab[i].h)
                for (size_t k = w->tab[i].h & (nc - 1);; k = (k + 1) & (nc - 1))
                    if (!t[k].h) { t[k] = w->tab[i]; break; }
        free(w->tab);
        w->tab = t, w->tab_cap = nc;
    }
    uint64_t h = fnv64(blk->p, blk->n);
    size_t k = h & (w->tab_cap - 1);
    for (; w->tab[k].h; k = (k + 1) & (w->tab_cap - 1))
        if (w->tab[k].h == h && w->tab[k].len == blk->n && !memcmp(w->out.p + w->tab[k].off, blk->p, blk->n)) return w->tab[k].off;
    uint32_t off = (uint32_t)w->out.n;
    buf_put(&w->out, blk->p, blk->n);
    w->tab[k].h = h, w->tab[k].off = off, w->tab[k].len = (uint32_t)blk->n;
    w->tab_n++;
    return off;
}

static uint32_t byml_wr_node(BymlWr *w, const BymlNode *n);

static uint32_t byml_wr_container(BymlWr *w, const BymlNode *n) {
    Buf blk = {0};
    uint32_t off = 0;
    if (n->type == BYML_ARRAY) {
        size_t cnt = (size_t)n->v.arr.n;
        uint32_t *vals = malloc(sizeof *vals * (cnt ? cnt : 1));
        if (!vals || cnt > 0xFFFFFF) { free(vals); return w->err = true, 0; }
        for (size_t i = 0; i < cnt; i++) vals[i] = byml_wr_node(w, &n->v.arr.items[i]);
        buf_u32(&blk, BYML_ARRAY | (uint32_t)cnt << 8);
        for (size_t i = 0; i < cnt; i++) buf_put(&blk, &n->v.arr.items[i].type, 1);
        buf_pad(&blk, 4);
        for (size_t i = 0; i < cnt; i++) buf_u32(&blk, vals[i]);
        free(vals);
    } else {
        size_t cnt = (size_t)n->v.hash.n;
        if (cnt > 0xFFFFFF) return w->err = true, 0;
        typedef struct { uint32_t key, val; uint8_t type; } Ent;
        Ent *es = malloc(sizeof *es * (cnt ? cnt : 1));
        if (!es) return w->err = true, 0;
        for (size_t i = 0; i < cnt; i++) {
            const BymlEntry *e = &n->v.hash.items[i];
            es[i].key = strset_index(&w->keys, e->key);
            es[i].type = e->val.type;
            es[i].val = byml_wr_node(w, &e->val);
        }
        for (size_t i = 1; i < cnt; i++) {  // insertion sort by key index (entries are few)
            Ent t = es[i];
            size_t k = i;
            while (k && es[k - 1].key > t.key) es[k] = es[k - 1], k--;
            es[k] = t;
        }
        buf_u32(&blk, BYML_HASH | (uint32_t)cnt << 8);
        for (size_t i = 0; i < cnt; i++) buf_u32(&blk, es[i].key | (uint32_t)es[i].type << 24), buf_u32(&blk, es[i].val);
        free(es);
    }
    if (blk.err || w->err) { free(blk.p); return w->err = true, 0; }
    off = byml_emit(w, &blk);
    free(blk.p);
    return off;
}

static uint32_t byml_wr_node(BymlWr *w, const BymlNode *n) {
    switch (n->type) {
    case BYML_STRING: return strset_index(&w->strs, n->v.str);
    case BYML_BOOL: return n->v.b ? 1 : 0;
    case BYML_INT: return (uint32_t)n->v.i;
    case BYML_UINT: return n->v.u;
    case BYML_FLOAT: { uint32_t u; memcpy(&u, &n->v.f, 4); return u; }
    case BYML_NULL: return 0;
    case BYML_INT64: case BYML_UINT64: case BYML_DOUBLE: {
        buf_pad(&w->out, 8);
        uint32_t off = (uint32_t)w->out.n;
        uint64_t x;
        memcpy(&x, &n->v, 8);
        buf_u32(&w->out, (uint32_t)x), buf_u32(&w->out, (uint32_t)(x >> 32));
        return off;
    }
    case BYML_ARRAY: case BYML_HASH: return byml_wr_container(w, n);
    default: return w->err = true, 0;
    }
}

uint8_t *byml_write(const Byml *b, size_t *out_n) {
    if (b->root.type != BYML_ARRAY && b->root.type != BYML_HASH) return NULL;
    BymlWr w;
    memset(&w, 0, sizeof w);
    uint8_t *ret = NULL;
    if (!byml_collect(&b->root, &w.keys, &w.strs)) goto done;
    strset_finish(&w.keys), strset_finish(&w.strs);
    Buf *o = &w.out;
    buf_zero(o, 16);
    uint32_t key_off = 0, str_off = 0;
    if (w.keys.n) key_off = (uint32_t)o->n, byml_put_table(o, &w.keys);
    if (w.strs.n) str_off = (uint32_t)o->n, byml_put_table(o, &w.strs);
    uint32_t root = byml_wr_node(&w, &b->root);
    if (w.err || o->err || o->n > 0xFFFFFFF0u) goto done;
    memcpy(o->p, "YB", 2);
    wr16(o->p + 2, b->version), wr32(o->p + 4, key_off), wr32(o->p + 8, str_off), wr32(o->p + 12, root);
    *out_n = o->n;
    ret = o->p;
    o->p = NULL;
done:
    free(w.out.p), free(w.keys.v), free(w.strs.v), free(w.tab);
    return ret;
}

// ------------------------------------------------------------------ RSTB (adapted from SavageWind-Coop, MIT)
void rstb_free(Rstb *t) {
    free(t->crc), free(t->names);
    memset(t, 0, sizeof *t);
}

bool rstb_read(const uint8_t *d, size_t n, Rstb *out) {
    memset(out, 0, sizeof *out);
    if (!d || n < 12 || memcmp(d, "RSTB", 4)) return false;
    uint32_t nc = rd32(d + 4), nn = rd32(d + 8);
    if ((uint64_t)nc * 8 + (uint64_t)nn * 132 > n - 12) return false;
    out->crc = malloc(sizeof *out->crc * (nc ? nc : 1));
    out->names = malloc(sizeof *out->names * (nn ? nn : 1));
    if (!out->crc || !out->names) return rstb_free(out), false;
    out->ncrc = out->cap_crc = nc, out->nname = nn;
    for (uint32_t i = 0; i < nc; i++) out->crc[i].crc = rd32(d + 12 + 8 * (size_t)i), out->crc[i].size = rd32(d + 16 + 8 * (size_t)i);
    const uint8_t *np = d + 12 + (size_t)nc * 8;
    for (uint32_t i = 0; i < nn; i++) {
        memcpy(out->names[i].name, np + 132 * (size_t)i, 128);
        out->names[i].name[127] = 0;  // (always terminated in the table: 128 bytes hold at most 127 chars + NUL)
        out->names[i].size = rd32(np + 132 * (size_t)i + 128);
    }
    return true;
}

uint8_t *rstb_write(const Rstb *t, size_t *out_n) {
    size_t total = 12 + (size_t)t->ncrc * 8 + (size_t)t->nname * 132;
    uint8_t *out = calloc(total, 1);
    if (!out) return NULL;
    memcpy(out, "RSTB", 4);
    wr32(out + 4, t->ncrc), wr32(out + 8, t->nname);
    for (uint32_t i = 0; i < t->ncrc; i++) wr32(out + 12 + 8 * (size_t)i, t->crc[i].crc), wr32(out + 16 + 8 * (size_t)i, t->crc[i].size);
    uint8_t *np = out + 12 + (size_t)t->ncrc * 8;
    for (uint32_t i = 0; i < t->nname; i++) {
        memcpy(np + 132 * (size_t)i, t->names[i].name, 128);
        wr32(np + 132 * (size_t)i + 128, t->names[i].size);
    }
    *out_n = total;
    return out;
}

void rstb_name_from_path(const char *path, char *out, size_t cap) {
    size_t n = strlen(path);
    if (!cap) return;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
    char *dot = strrchr(out, '.');
    if (dot && dot[1] == 's' && strcmp(dot, ".sarc") && !strchr(dot, '/')) memmove(dot + 1, dot + 2, strlen(dot + 2) + 1);
}

static RstbNameEntry *rstb_find_name(const Rstb *t, const char *name) {
    for (uint32_t i = 0; i < t->nname; i++)
        if (!strncmp(t->names[i].name, name, 128)) return &t->names[i];
    return NULL;
}
// the index of the first crc entry >= crc
static uint32_t rstb_lower_bound(const Rstb *t, uint32_t crc) {
    uint32_t lo = 0, hi = t->ncrc;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (t->crc[mid].crc < crc) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool rstb_get(const Rstb *t, const char *name, uint32_t *size) {
    const RstbNameEntry *ne = rstb_find_name(t, name);
    if (ne) return *size = ne->size, true;
    uint32_t crc = botw_name_hash(name), i = rstb_lower_bound(t, crc);
    if (i < t->ncrc && t->crc[i].crc == crc) return *size = t->crc[i].size, true;
    return false;
}

bool rstb_set(Rstb *t, const char *name, uint32_t size) {
    RstbNameEntry *ne = rstb_find_name(t, name);
    if (ne) return ne->size = size, true;
    uint32_t crc = botw_name_hash(name), i = rstb_lower_bound(t, crc);
    if (i < t->ncrc && t->crc[i].crc == crc) return t->crc[i].size = size, true;
    if (t->ncrc >= t->cap_crc) {
        uint32_t nc = t->cap_crc ? t->cap_crc * 2 : 16;
        void *p = realloc(t->crc, sizeof *t->crc * nc);
        if (!p) return false;
        t->crc = p, t->cap_crc = nc;
    }
    memmove(&t->crc[i + 1], &t->crc[i], sizeof *t->crc * (t->ncrc - i));
    t->crc[i].crc = crc, t->crc[i].size = size;
    t->ncrc++;
    return true;
}

bool rstb_remove(Rstb *t, const char *name) {
    RstbNameEntry *ne = rstb_find_name(t, name);
    if (ne) {
        uint32_t k = (uint32_t)(ne - t->names);
        memmove(&t->names[k], &t->names[k + 1], sizeof *t->names * (t->nname - k - 1));
        t->nname--;
        return true;
    }
    uint32_t crc = botw_name_hash(name), i = rstb_lower_bound(t, crc);
    if (i >= t->ncrc || t->crc[i].crc != crc) return false;
    memmove(&t->crc[i], &t->crc[i + 1], sizeof *t->crc * (t->ncrc - i - 1));
    t->ncrc--;
    return true;
}
