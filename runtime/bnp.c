// BCML mods (.bnp): the merge at the game's start. See bnp.h; the 7z import is in bnp_7z.c.
#include "bnp.h"

#include "bnp_parse.h"
#include "botw_formats.h"
#include "msbt.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

void (*bnp_log)(const char *line);

static void logf_(const char *fmt, ...) {
    if (!bnp_log) return;
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    bnp_log(line);
}

// ------------------------------------------------------------------ files
static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *d = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0 && (d = malloc(sz ? (size_t)sz + 1 : 1)) &&
            fread(d, 1, (size_t)sz, f) != (size_t)sz)
            free(d), d = NULL;
        if (d) d[sz] = 0, *n = (size_t)sz;  // (NUL-terminated: texts)
    }
    fclose(f);
    return d;
}

static bool mkdir_p(const char *dir) {
    char p[1200];
    snprintf(p, sizeof p, "%s", dir);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0755) && errno != EEXIST) return false;
        *s = '/';
    }
    return !mkdir(p, 0755) || errno == EEXIST;
}

static bool write_file(const char *path, const uint8_t *d, size_t n) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0, mkdir_p(dir);
    char tmp[1250];
    snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(d, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok) remove(tmp);
    return ok;
}

static void rm_rf(const char *path) {
    struct stat sb;
    if (lstat(path, &sb)) return;
    if (S_ISDIR(sb.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char c[1200];
                snprintf(c, sizeof c, "%s/%s", path, e->d_name);
                rm_rf(c);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        remove(path);
    }
}

static bool is_dir(const char *p) {
    struct stat sb;
    return !stat(p, &sb) && S_ISDIR(sb.st_mode);
}

bool bnp_is_mod(const char *mod_dir) {
    char p[1200];
    struct stat sb;
    snprintf(p, sizeof p, "%s/bnp/info.json", mod_dir);
    return !stat(p, &sb) && S_ISREG(sb.st_mode);
}

// A copy of d, Yaz0 undone when it is Yaz0 (*was: it was)
static uint8_t *unyaz(const uint8_t *d, size_t n, size_t *out_n, bool *was) {
    if (was) *was = false;
    if (n >= 16 && !memcmp(d, "Yaz0", 4)) {
        if (was) *was = true;
        return yaz0_decompress(d, n, out_n);
    }
    uint8_t *c = malloc(n ? n : 1);
    if (c) memcpy(c, d, n), *out_n = n;
    return c;
}

// The alignment a file inside an archive needs: its type's, and what its offset in the archive shows (the game's
// tools place GPU data, Yaz0 streams and the like at 0x80..0x2000) - kept when the archive is written again
static uint32_t align_at(const uint8_t *base, const uint8_t *data, size_t size) {
    uint32_t a = sarc_default_align(data, size), g = 4;
    size_t off = (size_t)(data - base);
    while (g < 0x2000 && off && off % ((size_t)g * 2) == 0) g *= 2;
    return g > a ? g : a;
}

// sarc_read without copies, each file's alignment as it was (d stays alive meanwhile)
static bool sarc_open(const uint8_t *d, size_t n, SarcArchive *a) {
    if (!sarc_read(d, n, false, a)) return false;
    for (int i = 0; i < a->count; i++) a->files[i].align = align_at(d, a->files[i].data, a->files[i].size);
    return true;
}

static uint32_t hash_of(const char *s) { return botw_name_hash(s); }

// ------------------------------------------------------------------ context
typedef struct { char *path; size_t size; } Written;
typedef struct { char name[192]; size_t old_n, new_n; } Touched;  // a nested file whose size changed (RSTB)
typedef struct {
    BnpRead read;
    void *ud;
    bool dlc;
    char root[1100];  // out_dir/romfs
    Written *w; int nw, capw;
    Touched *t; int nt, capt;
    Touched *in; int nin, capin;           // archives merged inside a pack: the game's size (0: only mods have it), the merged one
    char **rstb_drop; int ndrop, capdrop;  // RSTB entries to take out (the texts' message archives)
    char *why; size_t why_size;
} Ctx;

typedef struct {
    const char *dir;
    char content[1100];  // its romfs (the game's or the DLC's)
} Mod;

static bool fail(Ctx *C, const char *fmt, ...) {
    if (C->why && C->why_size) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(C->why, C->why_size, fmt, ap);
        va_end(ap);
    }
    return false;
}

static int written_find(Ctx *C, const char *rel) {
    for (int i = 0; i < C->nw; i++)
        if (!strcmp(C->w[i].path, rel)) return i;
    return -1;
}

// A file of the game as the merge has it so far (its merged copy, else the game's), Yaz0 undone; NULL when absent.
static uint8_t *get_file(Ctx *C, const char *rel, size_t *n, bool *was_yaz0) {
    size_t rn = 0;
    uint8_t *raw;
    if (written_find(C, rel) >= 0) {
        char p[1300];
        snprintf(p, sizeof p, "%s/%s", C->root, rel);
        raw = slurp(p, &rn);
    } else {
        raw = C->read(C->ud, rel, &rn);
    }
    if (!raw) return NULL;
    uint8_t *d = unyaz(raw, rn, n, was_yaz0);
    free(raw);
    return d;
}

// Yaz0 for a path: X.s<ext> is compressed, except .sarc (BCML's rule)
static bool wants_yaz0(const char *rel) {
    const char *dot = strrchr(rel, '.');
    return dot && dot[1] == 's' && strcmp(dot, ".sarc") != 0;
}

static bool put_file(Ctx *C, const char *rel, const uint8_t *d, size_t n) {
    char p[1300];
    snprintf(p, sizeof p, "%s/%s", C->root, rel);
    size_t cn = n;
    uint8_t *comp = NULL;
    if (wants_yaz0(rel)) {
        comp = yaz0_compress(d, n, &cn);
        if (!comp) return fail(C, "out of memory compressing %s", rel);
    }
    bool ok = write_file(p, comp ? comp : d, cn);
    free(comp);
    if (!ok) return fail(C, "cannot write %s", p);
    int i = written_find(C, rel);
    if (i < 0) {
        if (C->nw == C->capw) {
            int c = C->capw ? C->capw * 2 : 32;
            void *q = realloc(C->w, sizeof *C->w * (size_t)c);
            if (!q) return fail(C, "out of memory");
            C->w = q, C->capw = c;
        }
        C->w[C->nw].path = strdup(rel);
        i = C->nw++;
    }
    C->w[i].size = n;
    return true;
}

static void touch(Ctx *C, const char *name, size_t old_n, size_t new_n) {
    if (C->dlc) return;  // (the DLC's entries: in the game's table, written by then)
    for (int i = 0; i < C->nt; i++)
        if (!strcmp(C->t[i].name, name)) { C->t[i].new_n = new_n; return; }
    if (C->nt == C->capt) {
        int c = C->capt ? C->capt * 2 : 16;
        void *q = realloc(C->t, sizeof *C->t * (size_t)c);
        if (!q) return;
        C->t = q, C->capt = c;
    }
    Touched *t = &C->t[C->nt++];
    snprintf(t->name, sizeof t->name, "%s", name);
    t->old_n = old_n, t->new_n = new_n;
}

// An archive merged inside a pack ("Layout/Common.sblarc" in Pack/Bootup.pack). The same one may be in several packs: the
// most it grew counts.
static void merged_inside(Ctx *C, const char *path, size_t game_n, size_t new_n) {
    if (C->dlc) return;  // (as touch)
    char name[192];
    rstb_name_from_path(path, name, sizeof name);
    int i = 0;
    while (i < C->nin && strcmp(C->in[i].name, name)) i++;
    if (i == C->nin) {
        if (C->nin == C->capin) {
            int c = C->capin ? C->capin * 2 : 64;
            void *q = realloc(C->in, sizeof *C->in * (size_t)c);
            if (!q) return;
            C->in = q, C->capin = c;
        }
        snprintf(C->in[C->nin++].name, sizeof name, "%s", name);
    } else if ((int64_t)new_n - (int64_t)game_n <= (int64_t)C->in[i].new_n - (int64_t)C->in[i].old_n) return;
    C->in[i].old_n = game_n, C->in[i].new_n = new_n;
}

// A path in a log ("01007EF00011E000\\romfs\\Actor\\Pack\\X.sbactorpack", or a mod-relative one): its RomFS path in
// out (slashes), when it belongs to this image (the game's or, dlc, the DLC's)
static bool log_rel(Ctx *C, const char *p, char *out, size_t cap) {
    char n[1024];
    snprintf(n, sizeof n, "%s", p);
    for (char *c = n; *c; c++)
        if (*c == '\\') *c = '/';
    const char *r = strstr(n, "romfs/");
    if (!r) return false;
    bool dlc = strstr(n, "01007EF00011F001") != NULL && strstr(n, "01007EF00011F001") < r;
    if (dlc != C->dlc) return false;
    snprintf(out, cap, "%s", r + 6);
    return out[0] != 0;
}

static uint8_t *read_log(const Mod *m, const char *name, size_t *n) {
    char p[1200];
    snprintf(p, sizeof p, "%s/bnp/logs/%s", m->dir, name);
    return slurp(p, n);
}

// ------------------------------------------------------------------ packs
// BCML leaves these whole (no merge inside): the game/save data archives (merged from their logs), the DLC's main field
// and shrine packs, the language packs, events
static bool no_nested_merge(const char *name) {
    static const char *const special[] = {"gamedata", "savedataformat", "tera_resource.Nin_NX_NVN", "Dungeon", "Bootup_", "AocMainField"};
    for (size_t i = 0; i < sizeof special / sizeof *special; i++)
        if (strstr(name, special[i])) return true;
    const char *dot = strrchr(name, '.');
    return dot && (!strcmp(dot, ".sbeventpack") || !strcmp(dot, ".beventpack"));
}

typedef struct { const uint8_t *d; size_t n; } Blob;

// layers[0] the lowest (the game's), layers[n-1] the highest: every file of every layer, the highest one's copy; a nested
// archive more than one layer has is merged the same way (Yaz0 kept as the highest layer had it). game: layers[0] is the
// game's own.
static uint8_t *merge_sarcs(Ctx *C, const Blob *L, int n, bool game, size_t *out_n, int depth) {
    SarcArchive *A = calloc((size_t)n, sizeof *A);
    bool *ok = calloc((size_t)n, sizeof *ok);
    uint8_t *ret = NULL;
    SarcArchive out;
    sarc_init(&out);
    if (!A || !ok) goto done;
    int valid = 0;
    for (int i = 0; i < n; i++) valid += ok[i] = sarc_open(L[i].d, L[i].n, &A[i]);
    if (!valid) goto done;
    for (int t = n - 1; t >= 0; t--) {
        if (!ok[t]) continue;
        if (out.count == 0) out.hash_mul = A[t].hash_mul;
        for (int k = 0; k < A[t].count; k++) {
            SarcFile *f = &A[t].files[k];
            if (sarc_find(&out, f->name)) continue;  // (a higher layer's)
            int has[64], nh = 0;
            for (int i = 0; i <= t && nh < 64; i++)
                if (ok[i] && sarc_find(&A[i], f->name)) has[nh++] = i;
            if (nh > 1 && depth < 8 && !no_nested_merge(f->name)) {
                Blob sub[64];
                uint8_t *dec[64] = {0};
                bool all = true, top_yaz0 = false;
                for (int j = 0; j < nh && all; j++) {
                    SarcFile *g = sarc_find(&A[has[j]], f->name);
                    bool was;
                    dec[j] = unyaz(g->data, g->size, &sub[j].n, &was);
                    sub[j].d = dec[j];
                    if (j == nh - 1) top_yaz0 = was;
                    all = dec[j] && sub[j].n >= 4 && !memcmp(dec[j], "SARC", 4);
                }
                uint8_t *m = NULL;
                size_t mn = 0;
                bool sub_game = game && has[0] == 0;
                if (all) m = merge_sarcs(C, sub, nh, sub_game, &mn, depth + 1);
                if (m) merged_inside(C, f->name, sub_game ? sub[0].n : 0, mn);
                for (int j = 0; j < nh; j++) free(dec[j]);
                if (m) {
                    bool added;
                    if (top_yaz0) {
                        size_t cn;
                        uint8_t *c = yaz0_compress(m, mn, &cn);
                        added = c && sarc_add(&out, f->name, c, cn, f->align);
                        free(c);
                    } else {
                        added = sarc_add(&out, f->name, m, mn, f->align);
                    }
                    free(m);
                    if (!added) goto done;
                    continue;
                }
            }
            if (!sarc_add(&out, f->name, f->data, f->size, f->align)) goto done;
        }
    }
    ret = sarc_write(&out, out_n);
done:
    for (int i = 0; A && i < n; i++)
        if (ok[i]) sarc_free(&A[i]);
    free(A), free(ok);
    sarc_free(&out);
    return ret;
}

static bool merge_packs(Ctx *C, const Mod *mods, int nm) {
    // every pack a mod lists, with the mods that have it (low priority first: the last mod in the menu's order first)
    char **packs = NULL;
    int np = 0, capp = 0;
    for (int mi = nm - 1; mi >= 0; mi--) {
        size_t n;
        uint8_t *j = read_log(&mods[mi], "packs.json", &n);
        if (!j) continue;
        BymlNode root;
        bool parsed = bnp_json_parse((const char *)j, n, &root);
        free(j);
        if (!parsed) return fail(C, "%s: packs.json is not valid", mods[mi].dir);
        for (int k = 0; root.type == BYML_HASH && k < root.v.hash.n; k++) {
            BymlNode *v = &root.v.hash.items[k].val;
            char rel[1024];
            if (v->type != BYML_STRING || !log_rel(C, v->v.str, rel, sizeof rel)) continue;
            bool dup = false;
            for (int i = 0; i < np && !dup; i++) dup = !strcmp(packs[i], rel);
            if (dup) continue;
            if (np == capp) {
                capp = capp ? capp * 2 : 32;
                packs = realloc(packs, sizeof *packs * (size_t)capp);
            }
            packs[np++] = strdup(rel);
        }
        byml_node_free(&root);
    }
    bool ok = true;
    int merged = 0;
    for (int i = 0; i < np && ok; i++) {
        Blob L[33];
        uint8_t *own[33] = {0};
        int nl = 0;
        size_t gn;
        own[0] = get_file(C, packs[i], &gn, NULL);
        bool game = own[0] != NULL;
        if (game) L[nl].d = own[0], L[nl].n = gn, nl++;
        for (int mi = nm - 1; mi >= 0 && nl < 33; mi--) {
            char p[1300];
            size_t rn, dn;
            snprintf(p, sizeof p, "%s/%s", mods[mi].content, packs[i]);
            uint8_t *raw = slurp(p, &rn);
            if (!raw) continue;
            own[nl] = unyaz(raw, rn, &dn, NULL);
            free(raw);
            if (!own[nl]) continue;
            L[nl].d = own[nl], L[nl].n = dn, nl++;
        }
        if (nl >= 2 || (game && nl >= 1)) {  // (a new pack only one mod has: served from the mod as it is)
            size_t mn;
            uint8_t *m = nl >= 2 ? merge_sarcs(C, L, nl, game, &mn, 0) : NULL;
            if (m) ok = put_file(C, packs[i], m, mn), merged++;
            else logf_("[bnp] %s: not merged (not an archive?)", packs[i]);
            free(m);
        }
        for (int k = 0; k < nl; k++) free(own[k]);
    }
    for (int i = 0; i < np; i++) free(packs[i]);
    free(packs);
    if (np) logf_("[bnp] packs: %d listed, %d merged with the game's", np, merged);
    return ok;
}

// ------------------------------------------------------------------ AAMP edits inside packs (shop.aamp, deepmerge.aamp)
typedef bool (*AampEdit)(Aamp *file, const AampList *diff);

static bool param_put(AampObj *o, const AampParam *src) {
    AampParam *p = aamp_param_get(o, src->name);
    if (!p) p = aamp_obj_add_param(o, src->name, (AampType)src->type);
    if (!p) return false;
    free(p->data), free(p->str);
    p->type = src->type, p->size = src->size, p->data = NULL, p->str = NULL;
    if (src->str && !(p->str = strdup(src->str))) return false;
    if (src->data) {
        p->data = malloc(src->size ? src->size : 1);
        if (!p->data) return false;
        memcpy(p->data, src->data, src->size);
    }
    return true;
}

// BCML's merge_plists: lists and objects added or merged, parameters set
static bool aamp_merge_list(AampList *dst, const AampList *src) {
    for (int i = 0; i < src->nlists; i++) {
        AampList *d = aamp_list_get(dst, src->lists[i].name);
        if (d) {
            if (!aamp_merge_list(d, &src->lists[i])) return false;
            continue;
        }
        AampList c;
        if (!aamp_list_clone(&c, &src->lists[i])) return aamp_list_free_contents(&c), false;
        AampList *slot = aamp_list_add_list(dst, c.name);
        if (!slot) return aamp_list_free_contents(&c), false;
        *slot = c;
    }
    for (int i = 0; i < src->nobjs; i++) {
        AampObj *d = aamp_obj_get(dst, src->objs[i].name);
        if (!d && !(d = aamp_list_add_obj(dst, src->objs[i].name))) return false;
        for (int k = 0; k < src->objs[i].n; k++)
            if (!param_put(d, &src->objs[i].params[k])) return false;
    }
    return true;
}

static bool deep_edit(Aamp *file, const AampList *diff) { return aamp_merge_list(&file->root, diff); }

// ---- shops (bshop): BCML's named form - each table a list of items by name, each item ItemName/Num/AdjustPrice/
// LookGetFlg/Amount - the diff's Removals taken out, its Additions merged in, the file written again as the game's
#define SHOP_KEYS 5
static const char *const shop_keys[SHOP_KEYS] = {"ItemName", "ItemNum", "ItemAdjustPrice", "ItemLookGetFlg", "ItemAmount"};
typedef struct { char *name; AampParam p[SHOP_KEYS]; } ShopItem;
typedef struct { char *name; ShopItem *it; int n, cap; } ShopTable;

static void shop_item_free(ShopItem *s) {
    free(s->name);
    for (int k = 0; k < SHOP_KEYS; k++) free(s->p[k].data), free(s->p[k].str);
    memset(s, 0, sizeof *s);
}

static bool param_copy(AampParam *dst, const AampParam *src) {
    *dst = *src;
    dst->data = NULL, dst->str = NULL;
    if (src->str && !(dst->str = strdup(src->str))) return false;
    if (src->data) {
        if (!(dst->data = malloc(src->size ? src->size : 1))) return false;
        memcpy(dst->data, src->data, src->size);
    }
    return true;
}

static bool is_str_param(const AampParam *p) {
    return p->str && (p->type == AAMP_STRING32 || p->type == AAMP_STRING64 || p->type == AAMP_STRING256 || p->type == AAMP_STRING_REF);
}

static ShopItem *shop_find(ShopTable *t, uint32_t hash) {
    for (int i = 0; i < t->n; i++)
        if (hash_of(t->it[i].name) == hash) return &t->it[i];
    return NULL;
}

static ShopItem *shop_add(ShopTable *t, const char *name) {
    if (t->n == t->cap) {
        int c = t->cap ? t->cap * 2 : 16;
        void *q = realloc(t->it, sizeof *t->it * (size_t)c);
        if (!q) return NULL;
        t->it = q, t->cap = c;
    }
    ShopItem *s = &t->it[t->n];
    memset(s, 0, sizeof *s);
    if (!(s->name = strdup(name))) return NULL;
    t->n++;
    return s;
}

static uint32_t numbered_hash(const char *key, int num) {
    char b[48];
    snprintf(b, sizeof b, "%s%03d", key, num);
    return hash_of(b);
}

static bool shop_edit(Aamp *file, const AampList *diff) {
    static uint32_t item_name_hash[1000];
    if (!item_name_hash[1])
        for (int i = 1; i < 1000; i++) item_name_hash[i] = numbered_hash("ItemName", i);
    AampList *root = &file->root;
    AampObj *hdr = aamp_obj_get(root, hash_of("Header"));
    if (!hdr) return false;
    ShopTable *T = NULL;
    int nt = 0;
    bool ok = false;
    T = calloc((size_t)hdr->n + 64, sizeof *T);
    if (!T) return false;
    int cap_t = hdr->n + 64;
    for (int i = 0; i < hdr->n; i++) {  // the tables, in the header's order
        if (!is_str_param(&hdr->params[i])) continue;
        ShopTable *t = &T[nt++];
        t->name = strdup(hdr->params[i].str);
        AampObj *o = aamp_obj_get(root, hash_of(t->name));
        for (int k = 0; o && k < o->n; k++) {
            if (!is_str_param(&o->params[k])) continue;
            int num = 0;
            for (int j = 1; j < 1000 && !num; j++)
                if (item_name_hash[j] == o->params[k].name) num = j;
            if (!num) continue;
            ShopItem *s = shop_find(t, hash_of(o->params[k].str));
            if (s) shop_item_free(s), s->name = strdup(o->params[k].str);
            else if (!(s = shop_add(t, o->params[k].str))) goto done;
            for (int q = 0; q < SHOP_KEYS; q++) {
                AampParam *p = aamp_param_get(o, numbered_hash(shop_keys[q], num));
                if (!p) goto done;  // (an item without one of its keys: the file left as it was)
                if (!param_copy(&s->p[q], p)) goto done;
            }
        }
    }
    const AampList *rem = NULL, *add = NULL;
    for (int i = 0; i < diff->nlists; i++) {
        if (diff->lists[i].name == hash_of("Removals")) rem = &diff->lists[i];
        if (diff->lists[i].name == hash_of("Additions")) add = &diff->lists[i];
    }
    for (int i = 0; rem && i < rem->nlists; i++)
        for (int t = 0; t < nt; t++) {
            if (hash_of(T[t].name) != rem->lists[i].name) continue;
            for (int k = 0; k < rem->lists[i].nobjs; k++) {
                ShopItem *s = shop_find(&T[t], rem->lists[i].objs[k].name);
                if (!s) continue;
                int at = (int)(s - T[t].it);
                shop_item_free(s);
                memmove(&T[t].it[at], &T[t].it[at + 1], sizeof *s * (size_t)(T[t].n - at - 1));
                T[t].n--;
            }
        }
    if (add) {
        AampObj *names = NULL;
        for (int i = 0; i < add->nobjs; i++)
            if (add->objs[i].name == hash_of("TableNames")) names = &add->objs[i];
        for (int i = 0; names && i < names->n; i++) {  // tables the game's shop doesn't have
            if (!is_str_param(&names->params[i])) continue;
            bool have = false;
            for (int t = 0; t < nt && !have; t++) have = !strcmp(T[t].name, names->params[i].str);
            if (have || nt >= cap_t) continue;
            T[nt++].name = strdup(names->params[i].str);
        }
        for (int i = 0; i < add->nlists; i++) {
            ShopTable *t = NULL;
            for (int k = 0; k < nt && !t; k++)
                if (hash_of(T[k].name) == add->lists[i].name) t = &T[k];
            if (!t) continue;
            for (int k = 0; k < add->lists[i].nobjs; k++) {
                const AampObj *o = &add->lists[i].objs[k];
                ShopItem *s = shop_find(t, o->name);
                if (!s) {
                    const AampParam *nm = aamp_param_get((AampObj *)o, hash_of("ItemName"));
                    if (!nm || !is_str_param(nm)) continue;
                    if (!(s = shop_add(t, nm->str))) goto done;
                }
                for (int q = 0; q < SHOP_KEYS; q++) {
                    const AampParam *p = aamp_param_get((AampObj *)o, hash_of(shop_keys[q]));
                    if (!p) continue;
                    free(s->p[q].data), free(s->p[q].str);
                    if (!param_copy(&s->p[q], p)) goto done;
                }
            }
        }
    }
    // the file again: Header (TableNum, TableNN) and one object per table that has items (BCML's make_bshop)
    aamp_list_remove_obj(root, hash_of("Header"));
    for (int t = 0; t < nt; t++) aamp_list_remove_obj(root, hash_of(T[t].name));
    AampObj *h = aamp_list_add_obj(root, hash_of("Header"));
    if (!h) goto done;
    int used = 0;
    for (int t = 0; t < nt; t++) used += T[t].n > 0;
    AampParam *tn = aamp_obj_add_param(h, hash_of("TableNum"), AAMP_INT);
    if (!tn || !aamp_param_set_int(tn, used)) goto done;
    for (int t = 0, k = 0; t < nt; t++) {
        if (!T[t].n) continue;
        char key[16];
        snprintf(key, sizeof key, "Table%02d", ++k);
        if (!aamp_obj_add_string(h, hash_of(key), AAMP_STRING64, T[t].name)) goto done;
    }
    for (int t = 0; t < nt; t++) {
        if (!T[t].n) continue;
        AampObj *o = aamp_list_add_obj(root, hash_of(T[t].name));
        if (!o) goto done;
        AampParam *cn = aamp_obj_add_param(o, hash_of("ColumnNum"), AAMP_INT);
        if (!cn || !aamp_param_set_int(cn, T[t].n)) goto done;
        for (int j = 0; j < T[t].n; j++) {
            AampParam *so = aamp_obj_add_param(o, numbered_hash("ItemSort", j + 1), AAMP_INT);
            if (!so || !aamp_param_set_int(so, j)) goto done;
            for (int q = 0; q < SHOP_KEYS; q++) {
                AampParam p = T[t].it[j].p[q];
                if (!p.data && !p.str) goto done;  // (an item the diff added without all its keys)
                p.name = numbered_hash(shop_keys[q], j + 1);
                if (!param_put(o, &p)) goto done;
            }
        }
    }
    ok = true;
done:
    for (int t = 0; t < nt; t++) {
        for (int j = 0; j < T[t].n; j++) shop_item_free(&T[t].it[j]);
        free(T[t].it), free(T[t].name);
    }
    free(T);
    return ok;
}

// edits the AAMP at parts[k..np-1] inside the archive (d, n): the archive again, or NULL
static uint8_t *edit_in_sarc(Ctx *C, const uint8_t *d, size_t n, char **parts, int np, int k, AampEdit fn,
                             const AampList *diff, size_t *out_n) {
    SarcArchive a;
    if (!sarc_open(d, n, &a)) return NULL;
    uint8_t *ret = NULL, *nd = NULL;
    size_t nn = 0;
    SarcFile *f = sarc_find(&a, parts[k]);
    if (!f) goto done;
    uint32_t align = f->align;
    if (k == np - 1) {
        Aamp p;
        if (!aamp_read(f->data, f->size, &p)) goto done;
        if (fn(&p, diff)) nd = aamp_write(&p, &nn);
        aamp_free(&p);
        if (!nd) goto done;
        char name[192];
        rstb_name_from_path(parts[k], name, sizeof name);
        touch(C, name, f->size, nn);
    } else {
        bool was;
        size_t sn;
        uint8_t *sub = unyaz(f->data, f->size, &sn, &was), *e = NULL;
        size_t en = 0;
        if (sub) e = edit_in_sarc(C, sub, sn, parts, np, k + 1, fn, diff, &en);
        free(sub);
        if (!e) goto done;
        // the archive between (an actor pack) grows too: past its RSTB size the game can't load it and waits
        // on the loading screen for good (Stasis No Cooldown: GameROMPlayer 2861708 -> 2867852, RSTB 2862240)
        char name[192];
        rstb_name_from_path(parts[k], name, sizeof name);
        touch(C, name, sn, en);
        if (was) {
            nd = yaz0_compress(e, en, &nn);
            free(e);
        } else {
            nd = e, nn = en;
        }
        if (!nd) goto done;
    }
    if (sarc_add(&a, parts[k], nd, nn, align)) ret = sarc_write(&a, out_n);
done:
    free(nd);
    sarc_free(&a);
    return ret;
}

// one log (shop.aamp: its files in the root object Filenames; deepmerge.aamp: FileTable) of every mod
static bool aamp_edits(Ctx *C, const Mod *mods, int nm, const char *log, const char *table, AampEdit fn) {
    int edited = 0;
    for (int mi = nm - 1; mi >= 0; mi--) {
        size_t n;
        uint8_t *d = read_log(&mods[mi], log, &n);
        if (!d) continue;
        Aamp diffs;
        bool parsed = aamp_read(d, n, &diffs);
        free(d);
        if (!parsed) return fail(C, "%s: %s is not valid", mods[mi].dir, log);
        AampObj *files = aamp_obj_get(&diffs.root, hash_of(table));
        for (int i = 0; files && i < files->n; i++) {
            const char *path = files->params[i].str;
            if (!path) continue;
            const AampList *diff = aamp_list_get(&diffs.root, hash_of(path));
            if (!diff) continue;
            // "<mod path of a pack>//<file in it>//..."
            char buf[1024], rel[1024], *parts[16];
            int np = 0;
            snprintf(buf, sizeof buf, "%s", path);
            for (char *s = buf; s && np < 16;) {
                parts[np++] = s;
                char *e = strstr(s, "//");
                if (e) *e = 0, s = e + 2;
                else s = NULL;
            }
            if (np < 2 || !log_rel(C, parts[0], rel, sizeof rel)) continue;
            size_t pn;
            uint8_t *pack = get_file(C, rel, &pn, NULL);
            if (!pack) { logf_("[bnp] %s: %s not in the game, edit left out", log, rel); continue; }
            size_t en;
            uint8_t *e = edit_in_sarc(C, pack, pn, parts, np, 1, fn, diff, &en);
            free(pack);
            if (!e) { logf_("[bnp] %s: %s could not be edited", log, path); continue; }
            bool ok = put_file(C, rel, e, en);
            free(e);
            if (!ok) return aamp_free(&diffs), false;
            edited++;
        }
        aamp_free(&diffs);
    }
    if (edited) logf_("[bnp] %s: %d files edited", log, edited);
    return true;
}

// ------------------------------------------------------------------ BYML trees
static bool dict_merge(BymlNode *dst, const BymlNode *src) {  // hashes merged key by key, anything else replaced
    for (int i = 0; i < src->v.hash.n; i++) {
        const BymlEntry *e = &src->v.hash.items[i];
        BymlNode *d = byml_hash_get(dst, e->key);
        if (d && d->type == BYML_HASH && e->val.type == BYML_HASH) {
            if (!dict_merge(d, &e->val)) return false;
            continue;
        }
        BymlNode c;
        if (!byml_node_clone(&c, &e->val) || !byml_hash_put(dst, e->key, &c)) return byml_node_free(&c), false;
    }
    return true;
}

static int64_t node_i(const BymlNode *n) {
    switch (n ? n->type : BYML_NULL) {
    case BYML_INT: return n->v.i;
    case BYML_UINT: return n->v.u;
    case BYML_INT64: return n->v.i64;
    case BYML_UINT64: return (int64_t)n->v.u64;
    default: return 0;
    }
}

static const char *node_s(BymlNode *h, const char *key) {
    BymlNode *n = byml_hash_get(h, key);
    return n && n->type == BYML_STRING ? n->v.str : NULL;
}

// a YAML log of every mod (low priority first), each parsed; NULL entries for mods without it
static BymlNode *yaml_logs(Ctx *C, const Mod *mods, int nm, const char *log, bool *any) {
    BymlNode *v = calloc((size_t)nm, sizeof *v);
    *any = false;
    if (!v) return NULL;
    for (int mi = 0; mi < nm; mi++) {
        v[mi].type = BYML_NULL;
        size_t n;
        uint8_t *d = read_log(&mods[mi], log, &n);
        if (!d) continue;
        bool ok = bnp_yaml_parse((const char *)d, n, &v[mi]);
        free(d);
        if (!ok) {
            logf_("[bnp] %s: %s could not be read, left out", mods[mi].dir, log);
            v[mi].type = BYML_NULL;
            continue;
        }
        *any = true;
    }
    (void)C;
    return v;
}
static void nodes_free(BymlNode *v, int n) {
    for (int i = 0; v && i < n; i++) byml_node_free(&v[i]);
    free(v);
}

// ------------------------------------------------------------------ ActorInfo
static bool merge_actorinfo(Ctx *C, const Mod *mods, int nm, bool *changed) {
    bool any;
    *changed = false;
    BymlNode *logs = yaml_logs(C, mods, nm, "actorinfo.yml", &any);
    if (!logs) return fail(C, "out of memory");
    if (!any) return nodes_free(logs, nm), true;
    // the mods' entries by hash: merged (low priority first), the largest instSize
    BymlNode all;
    memset(&all, 0, sizeof all), all.type = BYML_HASH;
    bool ok = true;
    for (int mi = nm - 1; mi >= 0 && ok; mi--) {
        BymlNode *l = &logs[mi];
        for (int k = 0; l->type == BYML_HASH && k < l->v.hash.n && ok; k++) {
            BymlEntry *e = &l->v.hash.items[k];
            if (e->val.type != BYML_HASH) continue;
            BymlNode *have = byml_hash_get(&all, e->key);
            int64_t inst = have ? node_i(byml_hash_get(have, "instSize")) : 0;
            if (have) ok = dict_merge(have, &e->val);
            else {
                BymlNode c;
                ok = byml_node_clone(&c, &e->val) && byml_hash_put(&all, e->key, &c);
            }
            BymlNode *now = byml_hash_get(&all, e->key), *is = now ? byml_hash_get(now, "instSize") : NULL;
            if (is && node_i(is) < inst) byml_hash_set_int(now, "instSize", inst);
        }
    }
    nodes_free(logs, nm);
    size_t n;
    uint8_t *raw = ok ? get_file(C, "Actor/ActorInfo.product.sbyml", &n, NULL) : NULL;
    Byml info;
    if (!raw || !byml_read(raw, n, &info)) {
        free(raw), byml_node_free(&all);
        return ok ? fail(C, "the game's ActorInfo could not be read") : fail(C, "out of memory");
    }
    free(raw);
    BymlNode *acts = byml_hash_get(&info.root, "Actors"), *hashes = byml_hash_get(&info.root, "Hashes");
    if (!acts || !hashes || acts->type != BYML_ARRAY || hashes->type != BYML_ARRAY || acts->v.arr.n != hashes->v.arr.n) {
        byml_free(&info), byml_node_free(&all);
        return fail(C, "the game's ActorInfo is not as expected");
    }
    int added = 0, edited = 0;
    for (int k = 0; k < all.v.hash.n && ok; k++) {
        BymlEntry *e = &all.v.hash.items[k];
        char *end;
        unsigned long long hv = strtoull(e->key, &end, 10);
        if (*end || hv > 0xFFFFFFFFull) continue;
        uint32_t crc = (uint32_t)hv;
        int lo = 0, hi = hashes->v.arr.n;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if ((uint32_t)node_i(&hashes->v.arr.items[mid]) < crc) lo = mid + 1;
            else hi = mid;
        }
        if (lo < hashes->v.arr.n && (uint32_t)node_i(&hashes->v.arr.items[lo]) == crc) {
            ok = dict_merge(&acts->v.arr.items[lo], &e->val);
            edited++;
            continue;
        }
        BymlNode h, entry;
        memset(&h, 0, sizeof h);
        if (crc > 0x7FFFFFFFu) h.type = BYML_UINT, h.v.u = crc;
        else h.type = BYML_INT, h.v.i = (int32_t)crc;
        ok = byml_node_clone(&entry, &e->val) && byml_arr_insert(hashes, lo, &h) && byml_arr_insert(acts, lo, &entry);
        added++;
    }
    byml_node_free(&all);
    size_t on = 0;
    uint8_t *out = ok ? byml_write(&info, &on) : NULL;
    byml_free(&info);
    if (!out) return fail(C, "ActorInfo could not be written");
    ok = put_file(C, "Actor/ActorInfo.product.sbyml", out, on);
    free(out);
    logf_("[bnp] ActorInfo: %d actors added, %d changed", added, edited);
    *changed = true;
    return ok;
}

// ------------------------------------------------------------------ game data / save data flags (Bootup.pack)
typedef struct { char type[64]; BymlNode items; } FlagType;  // items: an ARRAY of flag entries

static int name_num_cmp(const void *a, const void *b) {
    const SarcFile *x = *(SarcFile *const *)a, *y = *(SarcFile *const *)b;
    // "/bool_data_10.bgdata" after "/bool_data_9.bgdata": by the name before the last '_', then the number
    const char *ux = strrchr(x->name, '_'), *uy = strrchr(y->name, '_');
    size_t lx = ux ? (size_t)(ux - x->name) : strlen(x->name), ly = uy ? (size_t)(uy - y->name) : strlen(y->name);
    int c = strncmp(x->name, y->name, lx < ly ? lx : ly);
    if (c || lx != ly) return c ? c : (lx < ly ? -1 : 1);
    return atoi(ux ? ux + 1 : "") - atoi(uy ? uy + 1 : "");
}

static SarcFile **sorted_files(SarcArchive *a) {
    SarcFile **v = malloc(sizeof *v * (size_t)(a->count ? a->count : 1));
    if (!v) return NULL;
    for (int i = 0; i < a->count; i++) v[i] = &a->files[i];
    qsort(v, (size_t)a->count, sizeof *v, name_num_cmp);
    return v;
}

static int find_flag(BymlNode *arr, const char *name) {
    for (int i = 0; i < arr->v.arr.n; i++) {
        const char *s = node_s(&arr->v.arr.items[i], "DataName");
        if (s && !strcmp(s, name)) return i;
    }
    return -1;
}

// gamedata.ssarc: every flag type's entries (the files in order), the diffs applied, written again in files of 4096
static uint8_t *gamedata_apply(const uint8_t *d, size_t n, BymlNode *diff, size_t *out_n, int *changes) {
    SarcArchive a;
    if (!sarc_read(d, n, false, &a)) return NULL;
    SarcFile **files = sorted_files(&a);
    FlagType *T = calloc(64, sizeof *T);
    int nt = 0;
    uint16_t version = 2;
    uint8_t *ret = NULL;
    SarcArchive out;
    sarc_init(&out);
    out.hash_mul = a.hash_mul;
    if (!files || !T) goto done;
    for (int i = 0; i < a.count; i++) {
        Byml b;
        if (!byml_read(files[i]->data, files[i]->size, &b)) goto done;
        version = b.version;
        for (int k = 0; b.root.type == BYML_HASH && k < b.root.v.hash.n; k++) {
            BymlEntry *e = &b.root.v.hash.items[k];
            if (e->val.type != BYML_ARRAY) continue;
            FlagType *t = NULL;
            for (int j = 0; j < nt && !t; j++)
                if (!strcmp(T[j].type, e->key)) t = &T[j];
            if (!t) {
                if (nt == 64) continue;
                t = &T[nt++];
                snprintf(t->type, sizeof t->type, "%s", e->key);
                t->items.type = BYML_ARRAY;
            }
            for (int j = 0; j < e->val.v.arr.n; j++) {
                BymlNode moved = e->val.v.arr.items[j];
                memset(&e->val.v.arr.items[j], 0, sizeof moved), e->val.v.arr.items[j].type = BYML_NULL;
                if (!byml_arr_insert(&t->items, t->items.v.arr.n, &moved)) { byml_node_free(&moved), byml_free(&b); goto done; }
            }
        }
        byml_free(&b);
    }
    for (int j = 0; j < nt; j++) {
        BymlNode *dt = byml_hash_get(diff, T[j].type);
        if (!dt || dt->type != BYML_HASH) continue;
        BymlNode *add = byml_hash_get(dt, "add"), *del = byml_hash_get(dt, "del");
        for (int k = 0; add && add->type == BYML_HASH && k < add->v.hash.n; k++) {
            BymlNode c;
            if (!byml_node_clone(&c, &add->v.hash.items[k].val)) goto done;
            const char *name = node_s(&c, "DataName");
            int at = name ? find_flag(&T[j].items, name) : -1;
            if (at >= 0) byml_node_free(&T[j].items.v.arr.items[at]), T[j].items.v.arr.items[at] = c;
            else if (!byml_arr_insert(&T[j].items, T[j].items.v.arr.n, &c)) { byml_node_free(&c); goto done; }
            (*changes)++;
        }
        for (int k = 0; del && del->type == BYML_ARRAY && k < del->v.arr.n; k++) {
            if (del->v.arr.items[k].type != BYML_STRING) continue;
            int at = find_flag(&T[j].items, del->v.arr.items[k].v.str);
            if (at >= 0) byml_arr_remove(&T[j].items, at), (*changes)++;
        }
    }
    for (int j = 0; j < nt; j++) {
        int total = T[j].items.v.arr.n;
        for (int f = 0; f * 4096 < total || (f == 0 && total == 0); f++) {
            int s = f * 4096, e = s + 4096 < total ? s + 4096 : total;
            Byml b;
            memset(&b, 0, sizeof b);
            b.version = version;
            b.root.type = BYML_HASH;
            BymlNode arr;
            memset(&arr, 0, sizeof arr), arr.type = BYML_ARRAY;
            // (the entries are borrowed for the write: the array is let go without freeing them)
            arr.v.arr.items = T[j].items.v.arr.items + s, arr.v.arr.n = arr.v.arr.cap = e - s;
            BymlEntry ent = {T[j].type, arr};
            b.root.v.hash.items = &ent, b.root.v.hash.n = b.root.v.hash.cap = 1;
            size_t bn;
            uint8_t *bd = byml_write(&b, &bn);
            if (!bd) goto done;
            char name[96];
            snprintf(name, sizeof name, "/%s_%d.bgdata", T[j].type, f);
            bool added = sarc_add(&out, name, bd, bn, 0);
            free(bd);
            if (!added) goto done;
        }
    }
    ret = sarc_write(&out, out_n);
done:
    for (int j = 0; T && j < nt; j++) byml_node_free(&T[j].items);
    free(T), free(files);
    sarc_free(&a), sarc_free(&out);
    return ret;
}

static int hash_value_cmp(const void *a, const void *b) {
    int64_t x = node_i(byml_hash_get((BymlNode *)a, "HashValue")), y = node_i(byml_hash_get((BymlNode *)b, "HashValue"));
    return (int32_t)x < (int32_t)y ? -1 : (int32_t)x > (int32_t)y;
}

// savedataformat.ssarc: game_data.sav's entries (every file but the last two), the adds and dels by HashValue, sorted by
// it, in files of 8192 (each a copy of the first file's tree), then the last two as they were
static uint8_t *savedata_apply(const uint8_t *d, size_t n, BymlNode *adds, BymlNode *dels, size_t *out_n, int *changes) {
    SarcArchive a;
    if (!sarc_read(d, n, false, &a)) return NULL;
    SarcFile **files = sorted_files(&a);
    uint8_t *ret = NULL;
    Byml first;
    memset(&first, 0, sizeof first);
    BymlNode all;
    memset(&all, 0, sizeof all), all.type = BYML_ARRAY;
    SarcArchive out;
    sarc_init(&out);
    out.hash_mul = a.hash_mul;
    if (!files || a.count < 3) goto done;
    for (int i = 0; i < a.count - 2; i++) {
        Byml b;
        if (!byml_read(files[i]->data, files[i]->size, &b)) goto done;
        BymlNode *fl = byml_hash_get(&b.root, "file_list"), *ents = byml_arr_at(fl, 1);
        if (!ents || ents->type != BYML_ARRAY) { byml_free(&b); goto done; }
        for (int k = 0; k < ents->v.arr.n; k++) {
            BymlNode moved = ents->v.arr.items[k];
            memset(&ents->v.arr.items[k], 0, sizeof moved), ents->v.arr.items[k].type = BYML_NULL;
            if (!byml_arr_insert(&all, all.v.arr.n, &moved)) { byml_node_free(&moved), byml_free(&b); goto done; }
        }
        if (i == 0) {
            first = b;
            byml_node_free(ents);
            ents->type = BYML_ARRAY;
        } else {
            byml_free(&b);
        }
    }
    for (int k = 0; adds && k < adds->v.arr.n; k++) {
        int64_t h = node_i(byml_hash_get(&adds->v.arr.items[k], "HashValue"));
        int at = -1;
        for (int i = 0; i < all.v.arr.n && at < 0; i++)
            if ((int32_t)node_i(byml_hash_get(&all.v.arr.items[i], "HashValue")) == (int32_t)h) at = i;
        BymlNode c;
        if (!byml_node_clone(&c, &adds->v.arr.items[k])) goto done;
        if (at >= 0) byml_node_free(&all.v.arr.items[at]), all.v.arr.items[at] = c;
        else if (!byml_arr_insert(&all, all.v.arr.n, &c)) { byml_node_free(&c); goto done; }
        (*changes)++;
    }
    for (int k = 0; dels && k < dels->v.arr.n; k++)
        for (int i = 0; i < all.v.arr.n; i++)
            if ((int32_t)node_i(byml_hash_get(&all.v.arr.items[i], "HashValue")) == (int32_t)node_i(&dels->v.arr.items[k])) {
                byml_arr_remove(&all, i), (*changes)++;
                break;
            }
    qsort(all.v.arr.items, (size_t)all.v.arr.n, sizeof *all.v.arr.items, hash_value_cmp);
    int nf = (all.v.arr.n + 8191) / 8192;
    for (int f = 0; f < nf; f++) {
        int s = f * 8192, e = s + 8192 < all.v.arr.n ? s + 8192 : all.v.arr.n;
        BymlNode *ents = byml_arr_at(byml_hash_get(&first.root, "file_list"), 1);
        if (!ents) goto done;
        ents->v.arr.items = all.v.arr.items + s, ents->v.arr.n = ents->v.arr.cap = e - s;  // (borrowed for the write)
        size_t bn;
        uint8_t *bd = byml_write(&first, &bn);
        ents->v.arr.items = NULL, ents->v.arr.n = ents->v.arr.cap = 0;
        if (!bd) goto done;
        char name[64];
        snprintf(name, sizeof name, "/saveformat_%d.bgsvdata", f);
        bool added = sarc_add(&out, name, bd, bn, 0);
        free(bd);
        if (!added) goto done;
    }
    for (int k = 0; k < 2; k++) {
        char name[64];
        snprintf(name, sizeof name, "/saveformat_%d.bgsvdata", nf + k);
        SarcFile *f = files[a.count - 2 + k];
        if (!sarc_add(&out, name, f->data, f->size, 0)) goto done;
    }
    ret = sarc_write(&out, out_n);
done:
    byml_node_free(&all);
    byml_free(&first);
    free(files);
    sarc_free(&a), sarc_free(&out);
    return ret;
}

// replaces the Yaz0 archive `name` in the (uncompressed) archive *pack by fn's result
typedef uint8_t *(*ArchiveFn)(const uint8_t *d, size_t n, void *arg, size_t *out_n, int *changes);
static bool edit_nested_archive(Ctx *C, SarcArchive *pack, const char *name, const char *rstb_name, ArchiveFn fn, void *arg) {
    SarcFile *f = sarc_find(pack, name);
    if (!f) return fail(C, "Bootup.pack has no %s", name);
    size_t dn, nn;
    uint8_t *dec = unyaz(f->data, f->size, &dn, NULL);
    int changes = 0;
    uint8_t *nd = dec ? fn(dec, dn, arg, &nn, &changes) : NULL;
    free(dec);
    if (!nd) return fail(C, "%s could not be merged", name);
    size_t cn;
    uint8_t *c = yaz0_compress(nd, nn, &cn);
    free(nd);
    bool ok = c && sarc_add(pack, name, c, cn, f->align);
    free(c);
    if (ok) touch(C, rstb_name, dn, nn);
    logf_("[bnp] %s: %d flags added or changed", name, changes);
    return ok ? true : fail(C, "out of memory");
}

static uint8_t *gd_fn(const uint8_t *d, size_t n, void *arg, size_t *out_n, int *changes) {
    return gamedata_apply(d, n, (BymlNode *)arg, out_n, changes);
}
typedef struct { BymlNode *adds, *dels; } SaveArg;
static uint8_t *sd_fn(const uint8_t *d, size_t n, void *arg, size_t *out_n, int *changes) {
    SaveArg *s = arg;
    return savedata_apply(d, n, s->adds, s->dels, out_n, changes);
}

static bool merge_flags(Ctx *C, const Mod *mods, int nm) {
    bool any_g, any_s;
    BymlNode *g = yaml_logs(C, mods, nm, "gamedata.yml", &any_g), *s = yaml_logs(C, mods, nm, "savedata.yml", &any_s);
    bool ok = g && s;
    if (!ok) fail(C, "out of memory");
    // gamedata: per type, the adds by name (the higher mod's last) and the dels; savedata: the adds (by HashValue: the
    // higher mod's) and the dels
    BymlNode gd, sadd, sdel;
    memset(&gd, 0, sizeof gd), gd.type = BYML_HASH;
    memset(&sadd, 0, sizeof sadd), sadd.type = BYML_ARRAY;
    memset(&sdel, 0, sizeof sdel), sdel.type = BYML_ARRAY;
    for (int mi = nm - 1; ok && mi >= 0; mi--) {
        for (int k = 0; g[mi].type == BYML_HASH && k < g[mi].v.hash.n && ok; k++) {
            BymlEntry *e = &g[mi].v.hash.items[k];
            if (e->val.type != BYML_HASH) continue;
            BymlNode *t = byml_hash_get(&gd, e->key);
            if (!t) {
                BymlNode nt;
                memset(&nt, 0, sizeof nt), nt.type = BYML_HASH;
                BymlNode a, d;
                memset(&a, 0, sizeof a), a.type = BYML_HASH;
                memset(&d, 0, sizeof d), d.type = BYML_ARRAY;
                ok = byml_hash_put(&nt, "add", &a) && byml_hash_put(&nt, "del", &d) && byml_hash_put(&gd, e->key, &nt);
                t = byml_hash_get(&gd, e->key);
                if (!ok || !t) break;
            }
            BymlNode *add = byml_hash_get(&e->val, "add"), *del = byml_hash_get(&e->val, "del");
            if (add && add->type == BYML_HASH) ok = dict_merge(byml_hash_get(t, "add"), add);
            for (int j = 0; ok && del && del->type == BYML_ARRAY && j < del->v.arr.n; j++) {
                BymlNode c;
                ok = byml_node_clone(&c, &del->v.arr.items[j]) && byml_arr_insert(byml_hash_get(t, "del"), 0, &c);
            }
        }
        BymlNode *add = byml_hash_get(&s[mi], "add"), *del = byml_hash_get(&s[mi], "del");
        for (int j = 0; ok && add && add->type == BYML_ARRAY && j < add->v.arr.n; j++) {
            BymlNode c;
            ok = byml_node_clone(&c, &add->v.arr.items[j]) && byml_arr_insert(&sadd, sadd.v.arr.n, &c);
        }
        for (int j = 0; ok && del && del->type == BYML_ARRAY && j < del->v.arr.n; j++) {
            BymlNode c;
            ok = byml_node_clone(&c, &del->v.arr.items[j]) && byml_arr_insert(&sdel, sdel.v.arr.n, &c);
        }
    }
    bool want_g = gd.v.hash.n > 0, want_s = sadd.v.arr.n > 0 || sdel.v.arr.n > 0;
    if (ok && (want_g || want_s)) {
        size_t n;
        uint8_t *boot = get_file(C, "Pack/Bootup.pack", &n, NULL);
        SarcArchive pack;
        if (!boot || !sarc_open(boot, n, &pack)) {
            ok = fail(C, "the game's Bootup.pack could not be read");
        } else {
            SaveArg sa = {&sadd, &sdel};
            if (want_g) ok = edit_nested_archive(C, &pack, "GameData/gamedata.ssarc", "GameData/gamedata.sarc", gd_fn, &gd);
            if (ok && want_s)
                ok = edit_nested_archive(C, &pack, "GameData/savedataformat.ssarc", "GameData/savedataformat.sarc", sd_fn, &sa);
            size_t on;
            uint8_t *o = ok ? sarc_write(&pack, &on) : NULL;
            if (ok) ok = o ? put_file(C, "Pack/Bootup.pack", o, on) : fail(C, "Bootup.pack could not be written");
            free(o);
            sarc_free(&pack);
        }
        free(boot);
    }
    byml_node_free(&gd), byml_node_free(&sadd), byml_node_free(&sdel);
    nodes_free(g, nm), nodes_free(s, nm);
    return ok;
}

// ------------------------------------------------------------------ texts (texts.json: MSYT-like, per language)
static const char *const langs[] = {"USen", "EUen", "USfr", "USes", "EUde", "EUes", "EUfr", "EUit", "EUnl", "EUru",
                                    "CNzh", "JPja", "KRko", "TWzh", "USpt"};

// UTF-8 -> UTF-16 units appended to *u
static bool utf16_put(uint16_t **u, size_t *n, size_t *cap, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        uint32_t cp;
        int len = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 1;
        cp = len == 1 ? *p : len == 2 ? *p & 0x1F : len == 3 ? *p & 0x0F : *p & 0x07;
        for (int k = 1; k < len; k++) {
            if ((p[k] & 0xC0) != 0x80) { len = 1, cp = 0xFFFD; break; }
            cp = cp << 6 | (p[k] & 0x3F);
        }
        p += len;
        if (*n + 2 > *cap) {
            size_t c = *cap ? *cap * 2 : 64;
            void *q = realloc(*u, sizeof **u * c);
            if (!q) return false;
            *u = q, *cap = c;
        }
        if (cp >= 0x10000) cp -= 0x10000, (*u)[(*n)++] = (uint16_t)(0xD800 + (cp >> 10)), (*u)[(*n)++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        else (*u)[(*n)++] = (uint16_t)cp;
    }
    return true;
}

// an empty MSBT (for a message file the game doesn't have): LBL1 of 101 slots, ATR1, TXT2
static bool msbt_empty(Msbt *m) {
    uint8_t d[0x20 + 16 + 4 + 101 * 8 + 16 + 16 + 8 + 16 + 4 + 16];
    memset(d, 0, sizeof d);
    size_t o = 0x20;
    memcpy(d, "MsgStdBn", 8);
    d[8] = 0xFF, d[9] = 0xFE, d[0xC] = 1, d[0xD] = 3, d[0xE] = 3;
#define SEC(m, sz)                                       \
    do {                                                 \
        memcpy(d + o, m, 4);                             \
        d[o + 4] = (uint8_t)(sz), d[o + 5] = (uint8_t)((sz) >> 8); \
        o += 16;                                         \
    } while (0)
    SEC("LBL1", 4 + 101 * 8);
    d[o] = 101;
    for (int i = 0; i < 101; i++) d[o + 8 + 8 * i] = (uint8_t)(4 + 101 * 8), d[o + 9 + 8 * i] = (uint8_t)((4 + 101 * 8) >> 8);
    o += 4 + 101 * 8;
    o = (o + 15) & ~(size_t)15;
    SEC("ATR1", 8);
    o += 8;
    o = (o + 15) & ~(size_t)15;
    SEC("TXT2", 4);
    o += 4;
#undef SEC
    return msbt_read(d, o, m);
}

// the mod's language for a game language (BCML's map_languages): the same, the same language of another region, an
// English one, else the first it has
static const char *map_lang(BymlNode *texts, const char *lang) {
    if (byml_hash_get(texts, lang)) return lang;
    for (int k = 0; k < texts->v.hash.n; k++)
        if (strlen(texts->v.hash.items[k].key) == 4 && !strncmp(texts->v.hash.items[k].key + 2, lang + 2, 2)) return texts->v.hash.items[k].key;
    for (int k = 0; k < texts->v.hash.n; k++)
        if (strlen(texts->v.hash.items[k].key) == 4 && !strncmp(texts->v.hash.items[k].key + 2, "en", 2)) return texts->v.hash.items[k].key;
    return texts->v.hash.n ? texts->v.hash.items[0].key : NULL;
}

static bool merge_texts(Ctx *C, const Mod *mods, int nm) {
    BymlNode *tx = calloc((size_t)nm, sizeof *tx);
    if (!tx) return fail(C, "out of memory");
    bool any = false, ok = true;
    for (int mi = 0; mi < nm; mi++) {
        tx[mi].type = BYML_NULL;
        size_t n;
        uint8_t *d = read_log(&mods[mi], "texts.json", &n);
        if (!d) continue;
        if (bnp_json_parse((const char *)d, n, &tx[mi]) && tx[mi].type == BYML_HASH && tx[mi].v.hash.n) any = true;
        else byml_node_free(&tx[mi]), tx[mi].type = BYML_NULL, logf_("[bnp] %s: texts.json could not be read, left out", mods[mi].dir);
        free(d);
    }
    int langs_done = 0, entries = 0, skipped = 0;
    for (size_t li = 0; any && ok && li < sizeof langs / sizeof *langs; li++) {
        char pack_path[64], msg_path[64];
        snprintf(pack_path, sizeof pack_path, "Pack/Bootup_%s.pack", langs[li]);
        snprintf(msg_path, sizeof msg_path, "Message/Msg_%s.product.ssarc", langs[li]);
        // this language's entries of every mod: file -> label -> contents (the higher mod's last)
        BymlNode files;
        memset(&files, 0, sizeof files), files.type = BYML_HASH;
        for (int mi = nm - 1; mi >= 0 && ok; mi--) {
            if (tx[mi].type != BYML_HASH) continue;
            const char *ml = map_lang(&tx[mi], langs[li]);
            BymlNode *src = ml ? byml_hash_get(&tx[mi], ml) : NULL;
            if (src && src->type == BYML_HASH) ok = dict_merge(&files, src);
        }
        if (!files.v.hash.n || !ok) { byml_node_free(&files); continue; }
        size_t pn;
        uint8_t *pack_d = get_file(C, pack_path, &pn, NULL);
        if (!pack_d) { byml_node_free(&files); continue; }  // (a language this game version doesn't have)
        SarcArchive pack, msg;
        bool pack_ok = sarc_open(pack_d, pn, &pack);
        SarcFile *mf = pack_ok ? sarc_find(&pack, msg_path) : NULL;
        size_t mn = 0;
        uint8_t *msg_d = mf ? unyaz(mf->data, mf->size, &mn, NULL) : NULL;
        if (!msg_d || !sarc_read(msg_d, mn, true, &msg)) {
            logf_("[bnp] %s: no %s, texts left out", pack_path, msg_path);
            if (pack_ok) sarc_free(&pack);
            free(pack_d), free(msg_d), byml_node_free(&files);
            continue;
        }
        for (int fi = 0; fi < files.v.hash.n && ok; fi++) {
            BymlEntry *fe = &files.v.hash.items[fi];
            if (fe->val.type != BYML_HASH) continue;
            char name[512];
            snprintf(name, sizeof name, "%s", fe->key);
            size_t l = strlen(name);
            if (l > 5 && !strcmp(name + l - 5, ".msyt")) strcpy(name + l - 5, ".msbt");
            Msbt m;
            SarcFile *f = sarc_find(&msg, name);
            if (!(f ? msbt_read(f->data, f->size, &m) : msbt_empty(&m))) { logf_("[bnp] %s: %s could not be read", msg_path, name); continue; }
            for (int k = 0; k < fe->val.v.hash.n; k++) {
                BymlEntry *te = &fe->val.v.hash.items[k];
                BymlNode *contents = te->val.type == BYML_HASH ? byml_hash_get(&te->val, "contents") : NULL;
                if (!contents || contents->type != BYML_ARRAY) continue;
                uint16_t *u = NULL;
                size_t un = 0, ucap = 0;
                bool good = true;
                for (int c = 0; c < contents->v.arr.n && good; c++) {
                    const char *t = node_s(&contents->v.arr.items[c], "text");
                    if (t) good = utf16_put(&u, &un, &ucap, t);
                    else skipped++;  // (control codes - colours, pauses, icons: not written)
                }
                static const uint16_t none = 0;
                if (good) good = msbt_set(&m, te->key, u ? u : &none, un);
                free(u);
                if (good) entries++;
            }
            size_t wn;
            uint8_t *w = msbt_write(&m, &wn);
            msbt_free(&m);
            if (!w || !sarc_add(&msg, name, w, wn, 0)) ok = fail(C, "%s: %s could not be written", msg_path, name);
            free(w);
        }
        size_t on, cn;
        uint8_t *o = ok ? sarc_write(&msg, &on) : NULL, *c = o ? yaz0_compress(o, on, &cn) : NULL;
        free(o);
        if (ok && c && sarc_add(&pack, msg_path, c, cn, mf->align)) {
            size_t pw;
            uint8_t *p = sarc_write(&pack, &pw);
            ok = p ? put_file(C, pack_path, p, pw) : fail(C, "%s could not be written", pack_path);
            free(p);
            char rn[96];
            snprintf(rn, sizeof rn, "Message/Msg_%s.product.sarc", langs[li]);
            if (C->ndrop == C->capdrop) {
                C->capdrop = C->capdrop ? C->capdrop * 2 : 16;
                C->rstb_drop = realloc(C->rstb_drop, sizeof *C->rstb_drop * (size_t)C->capdrop);
            }
            C->rstb_drop[C->ndrop++] = strdup(rn);
            langs_done++;
        } else if (ok) {
            ok = fail(C, "%s could not be written", pack_path);
        }
        free(c);
        sarc_free(&msg), sarc_free(&pack);
        free(msg_d), free(pack_d);
        byml_node_free(&files);
    }
    for (int mi = 0; mi < nm; mi++) byml_node_free(&tx[mi]);
    free(tx);
    if (langs_done) logf_("[bnp] texts: %d languages, %d entries%s", langs_done, entries, skipped ? " (control codes left out)" : "");
    return ok;
}

// ------------------------------------------------------------------ ResourceSizeTable
static bool merge_rstb(Ctx *C, const Mod *mods, int nm) {
    size_t n;
    uint8_t *raw = get_file(C, "System/Resource/ResourceSizeTable.product.srsizetable", &n, NULL);
    Rstb t;
    if (!raw || !rstb_read(raw, n, &t)) return free(raw), fail(C, "the game's ResourceSizeTable could not be read");
    free(raw);
    // rstb.json: the sizes the mod's files need (the higher mod's last); 0 takes the entry out, a smaller one than the
    // game's leaves it (BCML's rule)
    BymlNode all;
    memset(&all, 0, sizeof all), all.type = BYML_HASH;
    bool ok = true;
    // (what the game's own table says of the archives merged inside packs, before the mods' numbers)
    uint32_t *own = calloc((size_t)C->nin + 1, sizeof *own);
    if (!own) return rstb_free(&t), fail(C, "out of memory");
    for (int i = 0; i < C->nin; i++) if (!rstb_get(&t, C->in[i].name, &own[i])) own[i] = 0;
    for (int mi = nm - 1; mi >= 0 && ok; mi--) {
        uint8_t *d = read_log(&mods[mi], "rstb.json", &n);
        if (!d) continue;
        BymlNode r;
        if (bnp_json_parse((const char *)d, n, &r) && r.type == BYML_HASH) ok = dict_merge(&all, &r);
        else logf_("[bnp] %s: rstb.json could not be read, left out", mods[mi].dir);
        byml_node_free(&r);
        free(d);
    }
    int set = 0, dropped = 0;
    for (int k = 0; ok && k < all.v.hash.n; k++) {
        const char *name = all.v.hash.items[k].key;
        int64_t size = node_i(&all.v.hash.items[k].val);
        uint32_t cur;
        bool have = rstb_get(&t, name, &cur);
        if (size <= 0) { if (have && rstb_remove(&t, name)) dropped++; continue; }
        if (size > 0xFFFFFFFFll || (have && size < cur)) continue;
        ok = rstb_set(&t, name, (uint32_t)size), set++;
    }
    byml_node_free(&all);
    // the archives merged inside packs: the mods' numbers are for their own copy, made from the version of the game they
    // had, and the merged one also has what this version's has. Too small, and the game doesn't load it: the menus'
    // layouts (Layout/Common.sblarc) have 3 KB to spare in 1.9.0, and without them it crashes as it starts (#870)
    int inside = 0;
    for (int i = 0; ok && i < C->nin; i++) {
        uint32_t cur;
        if (!rstb_get(&t, C->in[i].name, &cur)) continue;  // (no entry: the game sizes that file itself)
        size_t was = C->in[i].old_n, now = C->in[i].new_n;
        uint64_t need = own[i] && was ? own[i] + (now > was ? (now - was + 0x1FF) / 0x100 * 0x100 : 0) : ((now + 0xFF) & ~(uint64_t)0xFF) + 0x1000;
        if (need <= cur) continue;
        if (need > 0xFFFFFFFFull) need = 0xFFFFFFFFull;
        ok = rstb_set(&t, C->in[i].name, (uint32_t)need), inside++;
    }
    free(own);
    if (inside) logf_("[bnp] ResourceSizeTable: %d raised for archives merged inside packs", inside);
    // what the merge made bigger: archives grow by their size, anything else (AAMP, BYML) by four times it
    for (int i = 0; ok && i < C->nt; i++) {
        uint32_t cur;
        if (C->t[i].new_n <= C->t[i].old_n || !rstb_get(&t, C->t[i].name, &cur)) continue;
        const char *dot = strrchr(C->t[i].name, '.');
        bool archive = dot && (strstr(dot, "sarc") || strstr(dot, "pack"));
        uint64_t need = (uint64_t)cur + ((C->t[i].new_n - C->t[i].old_n) * (archive ? 1 : 4) + 0x1FF) / 0x100 * 0x100;
        if (need > 0xFFFFFFFFull) need = 0xFFFFFFFFull;
        ok = rstb_set(&t, C->t[i].name, (uint32_t)need), set++;
    }
    for (int i = 0; ok && i < C->nw; i++) {  // the merged actor packs: at least their size and some room
        char name[1100];
        rstb_name_from_path(C->w[i].path, name, sizeof name);
        const char *dot = strrchr(name, '.');
        uint32_t cur;
        if (!dot || strcmp(dot, ".bactorpack") || !rstb_get(&t, name, &cur)) continue;
        uint64_t need = ((C->w[i].size + 31) & ~(size_t)31) + 0x1000;
        if (need > cur && need <= 0xFFFFFFFFull) ok = rstb_set(&t, name, (uint32_t)need);
    }
    for (int i = 0; i < C->ndrop; i++) dropped += rstb_remove(&t, C->rstb_drop[i]);
    size_t on;
    uint8_t *o = ok ? rstb_write(&t, &on) : NULL;
    rstb_free(&t);
    if (!o) return ok ? fail(C, "the ResourceSizeTable could not be written") : fail(C, "out of memory");
    ok = put_file(C, "System/Resource/ResourceSizeTable.product.srsizetable", o, on);
    free(o);
    logf_("[bnp] ResourceSizeTable: %d sizes set, %d entries taken out", set, dropped);
    return ok;
}

// ------------------------------------------------------------------ what isn't merged
static bool log_empty(const char *path) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    if (!d) return true;
    bool empty = n < 8;
    const char *dot = strrchr(path, '.');
    if (!empty && dot && !strcmp(dot, ".aamp")) {
        Aamp a;
        if (aamp_read(d, n, &a)) {
            empty = a.root.nlists == 0;
            for (int i = 0; empty && i < a.root.nobjs; i++) empty = a.root.objs[i].n == 0;
            aamp_free(&a);
        }
    } else if (!empty) {
        BymlNode r;
        bool parsed = dot && !strcmp(dot, ".json") ? bnp_json_parse((const char *)d, n, &r) : bnp_yaml_parse((const char *)d, n, &r);
        if (parsed) {
            empty = (r.type == BYML_HASH && !r.v.hash.n) || (r.type == BYML_ARRAY && !r.v.arr.n) || r.type == BYML_NULL;
            byml_node_free(&r);
        }
    }
    free(d);
    return empty;
}

const char *bnp_unsupported(const char *mod_dir, char *buf, size_t cap) {
    static const char *const done[] = {"packs.json", "rstb.json", "actorinfo.yml", "gamedata.yml", "savedata.yml",
                                       "shop.aamp", "deepmerge.aamp", "texts.json"};
    if (cap) buf[0] = 0;
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/bnp/logs", mod_dir);
    DIR *d = opendir(dir);
    if (!d) return buf;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        bool known = false;
        for (size_t i = 0; i < sizeof done / sizeof *done && !known; i++) known = !strcmp(e->d_name, done[i]);
        char p[1300];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (known || log_empty(p)) continue;
        size_t l = strlen(buf);
        snprintf(buf + l, cap - l, "%s%s", l ? ", " : "", e->d_name);
    }
    closedir(d);
    return buf;
}

// ------------------------------------------------------------------ the merge
static void stamp_of(const char *const *dirs, int n, bool dlc, const char *game_id, char *out, size_t cap) {
    size_t o = (size_t)snprintf(out, cap, "bnp %s\ngame %s\n%s\n", BNP_VERSION, game_id ? game_id : "", dlc ? "dlc" : "game");
    for (int i = 0; i < n && o < cap; i++) {
        char p[1200];
        struct stat a, b;
        snprintf(p, sizeof p, "%s/bnp/info.json", dirs[i]);
        if (stat(p, &a)) memset(&a, 0, sizeof a);
        snprintf(p, sizeof p, "%s/bnp/logs", dirs[i]);
        if (stat(p, &b)) memset(&b, 0, sizeof b);
        o += (size_t)snprintf(out + o, cap - o, "%s %lld %lld %lld\n", dirs[i], (long long)a.st_mtime, (long long)a.st_size,
                              (long long)b.st_mtime);
    }
}

bool bnp_merge(const char *const *mod_dirs, int n, bool dlc, BnpRead read, void *ud, const char *game_id,
               const char *out_dir, char *why, size_t why_size) {
    if (why_size) why[0] = 0;
    if (n <= 0) { rm_rf(out_dir); return true; }
    char stamp[8192], sp[1200];
    stamp_of(mod_dirs, n, dlc, game_id, stamp, sizeof stamp);
    snprintf(sp, sizeof sp, "%s/stamp.txt", out_dir);
    size_t sn;
    char *old = (char *)slurp(sp, &sn);
    bool same = old && !strcmp(old, stamp);
    free(old);
    if (same) return true;
    rm_rf(out_dir);
    Ctx C;
    memset(&C, 0, sizeof C);
    C.read = read, C.ud = ud, C.dlc = dlc, C.why = why, C.why_size = why_size;
    snprintf(C.root, sizeof C.root, "%s/romfs", out_dir);
    Mod *mods = calloc((size_t)n, sizeof *mods);
    bool ok = mods && mkdir_p(C.root);
    if (!ok) fail(&C, "cannot create %s", C.root);
    for (int i = 0; ok && i < n; i++) {
        mods[i].dir = mod_dirs[i];
        snprintf(mods[i].content, sizeof mods[i].content, "%s/%s", mod_dirs[i], dlc ? "dlc/romfs" : "romfs");
    }
    if (ok) ok = merge_packs(&C, mods, n);
    if (ok) ok = aamp_edits(&C, mods, n, "deepmerge.aamp", "FileTable", deep_edit);
    if (ok) ok = aamp_edits(&C, mods, n, "shop.aamp", "Filenames", shop_edit);
    if (!dlc) {
        bool actors = false;
        if (ok) ok = merge_flags(&C, mods, n);
        if (ok) ok = merge_texts(&C, mods, n);
        if (ok) ok = merge_actorinfo(&C, mods, n, &actors);
        if (ok) ok = merge_rstb(&C, mods, n);
    }
    for (int i = 0; ok && i < n; i++) {
        char un[512];
        if (*bnp_unsupported(mod_dirs[i], un, sizeof un)) logf_("[bnp] %s: not merged (not supported yet): %s", mod_dirs[i], un);
    }
    if (ok) ok = write_file(sp, (const uint8_t *)stamp, strlen(stamp)) || fail(&C, "cannot write %s", sp);
    if (!ok) {
        rm_rf(out_dir);
        logf_("[bnp] merge failed: %s", why_size ? why : "");
    } else {
        logf_("[bnp] %s: %d files merged for %d mods", out_dir, C.nw, n);
    }
    for (int i = 0; i < C.nw; i++) free(C.w[i].path);
    for (int i = 0; i < C.ndrop; i++) free(C.rstb_drop[i]);
    free(C.w), free(C.t), free(C.in), free(C.rstb_drop), free(mods);
    return ok;
}

// ------------------------------------------------------------------ import
bool bnp_7z_extract(const char *archive, const char *dest, char *why, size_t why_size);  // (bnp_7z.c)

static bool move_into(const char *from, const char *to) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", to);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0, mkdir_p(dir);
    return rename(from, to) == 0;
}

bool bnp_unpack(const char *bnp_path, const char *mod_dir, char *why, size_t why_size) {
    if (why_size) why[0] = 0;
    char tmp[1200], p[1300], q[1300];
    snprintf(tmp, sizeof tmp, "%s.unpack", mod_dir);
    rm_rf(tmp);
    if (!mkdir_p(tmp)) return snprintf(why, why_size, "Could not create %s.", tmp), false;
    bool ok = bnp_7z_extract(bnp_path, tmp, why, why_size);
    BymlNode info;
    memset(&info, 0, sizeof info), info.type = BYML_NULL;
    if (ok) {
        size_t n;
        snprintf(p, sizeof p, "%s/info.json", tmp);
        char *j = (char *)slurp(p, &n);
        if (!j || !bnp_json_parse(j, n, &info) || info.type != BYML_HASH) {
            ok = false;
            snprintf(why, why_size, "This is not a BCML mod (.bnp): it has no info.json.");
        }
        free(j);
    }
    char sub[2][1300];
    snprintf(sub[0], sizeof sub[0], "%s/content", tmp);
    snprintf(sub[1], sizeof sub[1], "%s/aoc", tmp);
    const char *plat = ok ? node_s(&info, "platform") : NULL;
    if (ok && ((plat && !strcmp(plat, "wiiu")) || is_dir(sub[0]) || is_dir(sub[1]))) {
        ok = false;
        snprintf(why, why_size, "This .bnp is made for the Wii U (Cemu). Its files don't work with the Switch's game files; look for the mod's Switch version.");
    }
    static const char *const parts[][2] = {{"01007EF00011E000/romfs", "romfs"}, {"01007EF00011F001/romfs", "dlc/romfs"},
                                           {"01007EF00011E000/exefs", "exefs"}, {"logs", "bnp/logs"},
                                           {"options", "bnp/options"}, {"info.json", "bnp/info.json"}};
    if (ok) {
        bool content = false;
        for (size_t i = 0; i < 2; i++) snprintf(p, sizeof p, "%s/%s", tmp, parts[i][0]), content |= is_dir(p);
        // (or only logs: a mod that edits values inside the game's files - "Stasis No Cooldown and Ultra Long
        // Duration" has just logs/deepmerge.aamp, its 5 values in TitleBG.pack's Player_Link.bgparamlist - merged
        // from the player's own files at each start like any other log)
        snprintf(p, sizeof p, "%s/logs", tmp);
        DIR *ld = content ? NULL : opendir(p);
        for (struct dirent *e; ld && !content && (e = readdir(ld));) {
            if (e->d_name[0] == '.') continue;
            snprintf(q, sizeof q, "%s/%s", p, e->d_name);
            content = !is_dir(q) && !log_empty(q);
        }
        if (ld) closedir(ld);
        if (!content) ok = false, snprintf(why, why_size, "This .bnp has no files for the Switch's game (01007EF00011E000/romfs).");
    }
    if (ok && (rm_rf(mod_dir), !mkdir_p(mod_dir))) ok = false, snprintf(why, why_size, "Could not create %s.", mod_dir);
    for (size_t i = 0; ok && i < sizeof parts / sizeof *parts; i++) {
        snprintf(p, sizeof p, "%s/%s", tmp, parts[i][0]);
        snprintf(q, sizeof q, "%s/%s", mod_dir, parts[i][1]);
        struct stat sb;
        if (stat(p, &sb)) continue;
        if (!move_into(p, q)) ok = false, snprintf(why, why_size, "Could not move %s into the mod's folder.", parts[i][0]);
    }
    if (ok) {  // (its own table is made again at the game's start from the game's and rstb.json: runtime/bnp.c)
        snprintf(p, sizeof p, "%s/romfs/System/Resource/ResourceSizeTable.product.srsizetable", mod_dir);
        remove(p);
        snprintf(p, sizeof p, "%s/romfs/System/Resource/ResourceSizeTable.product.rsizetable", mod_dir);
        remove(p);
        // its name and description, the Mods page's note (runtime/mods.c mods_note)
        const char *name = node_s(&info, "name"), *desc = node_s(&info, "desc"), *ver = node_s(&info, "version");
        char about[4096];
        snprintf(about, sizeof about, "%s%s%s\n\n%s\n\nBCML mod (.bnp): merged with your game files when the game starts.\n",
                 name ? name : "", ver && *ver ? " " : "", ver ? ver : "", desc ? desc : "");
        snprintf(p, sizeof p, "%s/about.txt", mod_dir);
        write_file(p, (const uint8_t *)about, strlen(about));
    }
    byml_node_free(&info);
    rm_rf(tmp);
    if (!ok) rm_rf(mod_dir);
    return ok;
}
