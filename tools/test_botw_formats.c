// Tests for runtime/botw_formats.c against the player's own 1.0.0 RomFS (never copied into the repo).
// Usage: test_botw_formats <romfs root> [<out dir for a few edited files>]
// The root holds Actor/ActorInfo.product.sbyml, Actor/Pack/Dm_PlayerStole2.sbactorpack, Pack/TitleBG.pack and
// System/Resource/ResourceSizeTable.product.srsizetable.
#include "../runtime/botw_formats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
static void check(const char *name, bool ok) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) g_fail++;
}
static void note(const char *fmt, const char *a, long b, long c) {
    printf("  ");
    printf(fmt, a, b, c);
    printf("\n");
}

static uint8_t *read_file(const char *root, const char *rel, size_t *n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("  cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(sz > 0 ? (size_t)sz : 1);
    if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) { free(d), d = NULL; }
    fclose(f);
    *n = d ? (size_t)sz : 0;
    return d;
}
static void write_out(const char *dir, const char *name, const uint8_t *d, size_t n) {
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (f) fwrite(d, 1, n, f), fclose(f);
}

static bool sarc_same(SarcArchive *a, SarcArchive *b) {
    if (a->count != b->count) return false;
    for (int i = 0; i < a->count; i++) {
        SarcFile *g = sarc_find(b, a->files[i].name);
        if (!g || g->size != a->files[i].size || (g->size && memcmp(g->data, a->files[i].data, g->size))) return false;
    }
    return true;
}

// the Yaz0 archive file `name` inside a SARC `outer` -> its (decompressed) archive
static size_t g_inner_n;
static bool open_inner(SarcArchive *outer, const char *name, uint8_t **raw, SarcArchive *inner) {
    SarcFile *f = sarc_find(outer, name);
    size_t n;
    *raw = NULL;
    if (!f) return false;
    *raw = yaz0_decompress(f->data, f->size, &n);
    g_inner_n = n;
    return *raw && sarc_read(*raw, n, false, inner);
}

static uint32_t H(const char *s) { return botw_name_hash(s); }

static void test_yaz0(const char *root) {
    size_t n, dn, sn, rn;
    uint8_t *raw = read_file(root, "Actor/ActorInfo.product.sbyml", &n);
    uint8_t *dec = raw ? yaz0_decompress(raw, n, &dn) : NULL;
    check("yaz0: decompress ActorInfo (starts with YB)", dec && dn > 16 && dec[0] == 'Y' && dec[1] == 'B');
    if (dec) {
        uint8_t *st = yaz0_store(dec, dn, &sn);
        uint8_t *back = st ? yaz0_decompress(st, sn, &rn) : NULL;
        check("yaz0: store then decompress gives the same bytes", back && rn == dn && !memcmp(back, dec, dn));
        check("yaz0: stored size is 16 + n + ceil(n/8)", st && sn == 16 + dn + (dn + 7) / 8);
        free(st), free(back);
        static const uint8_t odd[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
        size_t on, bn;
        uint8_t *o = yaz0_store(odd, 13, &on), *b2 = o ? yaz0_decompress(o, on, &bn) : NULL;
        check("yaz0: store of a size that is not a multiple of 8", b2 && bn == 13 && !memcmp(b2, odd, 13));
        free(o), free(b2);
    }
    free(raw), free(dec);
}

static int g_aamp_files, g_aamp_identical;
static const char *g_outdir;
static void aamp_roundtrip_pack(SarcArchive *pk, const char *label, int *bad) {
    for (int i = 0; i < pk->count; i++) {
        SarcFile *f = &pk->files[i];
        if (f->size < 4 || memcmp(f->data, "AAMP", 4)) continue;
        Aamp a, b;
        size_t wn = 0;
        bool ok = aamp_read(f->data, f->size, &a);
        uint8_t *w = ok ? aamp_write(&a, &wn) : NULL;
        ok = ok && w && aamp_read(w, wn, &b);
        if (ok) {
            bool same = aamp_equal(&a, &b);
            g_aamp_files++;
            if (wn == f->size && !memcmp(w, f->data, wn)) g_aamp_identical++;
            else if (g_aamp_files - g_aamp_identical <= 3) {
                note("not byte identical: %s (%ld -> %ld bytes)", f->name, (long)f->size, (long)wn);
                if (g_outdir) {
                    char nm[160];
                    snprintf(nm, sizeof nm, "diff%d.orig.aamp", g_aamp_files - g_aamp_identical);
                    write_out(g_outdir, nm, f->data, f->size);
                    snprintf(nm, sizeof nm, "diff%d.new.aamp", g_aamp_files - g_aamp_identical);
                    write_out(g_outdir, nm, w, wn);
                }
            }
            if (!same) { ok = false; }
            aamp_free(&b);
        }
        if (!ok) {
            (*bad)++;
            printf("  AAMP round trip failed: %s %s\n", label, f->name);
        }
        if (w) free(w);
        aamp_free(&a);
    }
}

static void test_sarc_aamp(const char *root, const char *outdir) {
    size_t n, tn;
    uint8_t *title = read_file(root, "Pack/TitleBG.pack", &tn);
    uint8_t *stole_raw = read_file(root, "Actor/Pack/Dm_PlayerStole2.sbactorpack", &n);
    SarcArchive tb, player, stole;
    uint8_t *player_raw = NULL, *stole_dec = NULL;
    size_t sn = 0;
    memset(&tb, 0, sizeof tb), memset(&player, 0, sizeof player), memset(&stole, 0, sizeof stole);
    check("sarc: read TitleBG.pack", title && sarc_read(title, tn, false, &tb));
    check("sarc: find and open GameROMPlayer.sbactorpack in it",
          tb.count && open_inner(&tb, "Actor/Pack/GameROMPlayer.sbactorpack", &player_raw, &player));
    stole_dec = stole_raw ? yaz0_decompress(stole_raw, n, &sn) : NULL;
    check("sarc: read Dm_PlayerStole2.sbactorpack", stole_dec && sarc_read(stole_dec, sn, false, &stole));
    if (!player.count || !stole.count) { printf("  (rest of the SARC / AAMP tests skipped)\n"); goto out; }
    note("GameROMPlayer: %s %ld files, Stole2: %ld files", "", player.count, stole.count);

    SarcArchive *both[2] = {&player, &stole};
    const char *labels[2] = {"GameROMPlayer", "Dm_PlayerStole2"};
    for (int k = 0; k < 2; k++) {
        size_t wn = 0;
        uint8_t *w = sarc_write(both[k], &wn);
        SarcArchive re;
        bool ok = w && sarc_read(w, wn, false, &re);
        char name[128];
        snprintf(name, sizeof name, "sarc: %s written and re-read has the same names and bytes", labels[k]);
        check(name, ok && sarc_same(both[k], &re));
        if (ok) {
            size_t orig = k ? sn : 0;
            (void)orig;
            bool ident = false;
            if (k == 1) ident = wn == sn && !memcmp(w, stole_dec, sn);
            else ident = wn == g_inner_n && !memcmp(w, player_raw, wn);
            printf("  (%s: written %ld bytes, byte identical to the original: %s)\n", labels[k], (long)wn,
                   ident ? "yes" : "no");
            // the written archive's nodes are sorted by hash and the data is aligned
            bool sorted = true;
            for (int i = 1; i < re.count && sorted; i++) {
                uint32_t h0 = 0, h1 = 0;
                for (const char *p = re.files[i - 1].name; *p; p++) h0 = h0 * 0x65 + (unsigned char)*p;
                for (const char *p = re.files[i].name; *p; p++) h1 = h1 * 0x65 + (unsigned char)*p;
                sorted = h0 <= h1;
            }
            snprintf(name, sizeof name, "sarc: %s nodes come out sorted by name hash", labels[k]);
            check(name, sorted);
            sarc_free(&re);
        }
        free(w);
    }
    {  // a new archive from scratch, with an aligned file
        SarcArchive na;
        sarc_init(&na);
        uint8_t big[100];
        memset(big, 7, sizeof big);
        sarc_add(&na, "Actor/B.bin", big, 100, 0);
        sarc_add(&na, "Actor/A.bin", big, 3, 0x80);
        sarc_add(&na, "Actor/A.bin", big, 5, 0x80);  // replaces
        size_t wn;
        uint8_t *w = sarc_write(&na, &wn);
        SarcArchive re;
        bool ok = w && sarc_read(w, wn, false, &re) && re.count == 2 && sarc_find(&re, "Actor/A.bin")->size == 5;
        if (ok) ok = ((size_t)(sarc_find(&re, "Actor/A.bin")->data - w) % 0x80) == 0;
        check("sarc: new archive (add, replace, 0x80 alignment)", ok);
        if (ok) sarc_free(&re);
        sarc_free(&na), free(w);
    }

    // ---- AAMP
    int bad = 0;
    aamp_roundtrip_pack(&player, "GameROMPlayer", &bad);
    aamp_roundtrip_pack(&stole, "Dm_PlayerStole2", &bad);
    check("aamp: every AAMP file parses, writes and re-parses to an equal tree", bad == 0 && g_aamp_files > 0);
    printf("  (%d AAMP files, %d byte identical after write)\n", g_aamp_files, g_aamp_identical);

    {   // the builder's edit of the Stole2 link file
        SarcFile *f = sarc_find(&stole, "Actor/ActorLink/Dm_PlayerStole2.bxml");
        Aamp a, b;
        bool ok = f && aamp_read(f->data, f->size, &a);
        AampObj *t = ok ? aamp_obj_get(&a.root, H("LinkTarget")) : NULL;
        AampParam *p = t ? aamp_param_get(t, H("ASUser")) : NULL;
        int type = p ? p->type : -1;
        bool set = p && aamp_param_set_string(p, "CoopLink");
        size_t wn;
        uint8_t *w = set ? aamp_write(&a, &wn) : NULL;
        bool re = w && aamp_read(w, wn, &b);
        AampParam *q = re ? aamp_param_get(aamp_obj_get(&b.root, H("LinkTarget")), H("ASUser")) : NULL;
        check("aamp: Stole2 LinkTarget/ASUser = CoopLink reads back (same type, other params intact)",
              q && q->type == type && q->str && !strcmp(q->str, "CoopLink") && b.root.nobjs == a.root.nobjs &&
                  aamp_param_get(aamp_obj_get(&b.root, H("LinkTarget")), H("ModelUser")) != NULL);
        if (re) {
            AampObj *lt = aamp_obj_get(&b.root, H("LinkTarget"));
            AampParam *mu = aamp_param_get(lt, H("ModelUser"));
            printf("  (ASUser type %d, ModelUser = %s)\n", type, mu && mu->str ? mu->str : "?");
            aamp_free(&b);
        }
        if (ok) aamp_free(&a);
        free(w);
    }
    {   // rebuild Player.baslist's ASDefines with one more define, sorted
        SarcFile *f = sarc_find(&player, "Actor/ASList/Player.baslist");
        Aamp a, b;
        bool ok = f && aamp_read(f->data, f->size, &a);
        AampList *defs = ok ? aamp_list_get(&a.root, H("ASDefines")) : NULL;
        int old = defs ? defs->nobjs : -1;
        bool done = false;
        if (defs) {
            int cnt = defs->nobjs + 1;
            char (*nm)[64] = calloc((size_t)cnt, 64), (*fn)[64] = calloc((size_t)cnt, 64);
            int k = 0;
            for (int i = 0; i < defs->nobjs; i++) {
                AampParam *pn = aamp_param_get(&defs->objs[i], H("Name")), *pf = aamp_param_get(&defs->objs[i], H("Filename"));
                if (!pn || !pf || !pn->str || !pf->str) { k = -1; break; }
                snprintf(nm[k], 64, "%s", pn->str), snprintf(fn[k], 64, "%s", pf->str), k++;
            }
            if (k == old) {
                snprintf(nm[k], 64, "CoopWait"), snprintf(fn[k], 64, "Player_CoopWait"), k++;
                for (int i = 1; i < k; i++) {  // insertion sort by name (byte order)
                    char tn_[64], tf_[64];
                    memcpy(tn_, nm[i], 64), memcpy(tf_, fn[i], 64);
                    int j = i;
                    while (j && strcmp(nm[j - 1], tn_) > 0) memcpy(nm[j], nm[j - 1], 64), memcpy(fn[j], fn[j - 1], 64), j--;
                    memcpy(nm[j], tn_, 64), memcpy(fn[j], tf_, 64);
                }
                aamp_list_clear_objs(defs);
                done = true;
                for (int i = 0; i < k && done; i++) {
                    char on[32];
                    snprintf(on, sizeof on, "ASDefine_%d", i);
                    AampObj *o = aamp_list_add_obj(defs, H(on));
                    done = o && aamp_obj_add_string(o, H("Name"), AAMP_STRING64, nm[i]) &&
                           aamp_obj_add_string(o, H("Filename"), AAMP_STRING64, fn[i]);
                }
            }
            free(nm), free(fn);
        }
        size_t wn;
        uint8_t *w = done ? aamp_write(&a, &wn) : NULL;
        bool re = w && aamp_read(w, wn, &b);
        bool good = false;
        if (re) {
            AampList *d2 = aamp_list_get(&b.root, H("ASDefines"));
            good = d2 && d2->nobjs == old + 1;
            char prev[64] = "";
            bool found = false;
            for (int i = 0; d2 && i < d2->nobjs && good; i++) {
                char on[32];
                snprintf(on, sizeof on, "ASDefine_%d", i);
                AampParam *pn = aamp_param_get(&d2->objs[i], H("Name")), *pf = aamp_param_get(&d2->objs[i], H("Filename"));
                good = d2->objs[i].name == H(on) && pn && pf && pn->type == AAMP_STRING64 && pf->type == AAMP_STRING64 &&
                       strcmp(prev, pn->str) <= 0;
                if (good) snprintf(prev, sizeof prev, "%s", pn->str);
                if (good && !strcmp(pn->str, "CoopWait") && !strcmp(pf->str, "Player_CoopWait")) found = true;
            }
            good = good && found;
            aamp_free(&b);
        }
        check("aamp: Player.baslist ASDefines rebuilt with one extra define (count, order, String64 params)", good);
        printf("  (ASDefines: %d -> %d)\n", old, old + 1);
        if (ok) aamp_free(&a);
        free(w);
    }
    {   // clone: an object and a list subtree
        SarcFile *f = sarc_find(&stole, "Actor/ModelList/PlayerStole2.bmodellist");
        Aamp a;
        bool ok = f && aamp_read(f->data, f->size, &a);
        AampList c;
        bool cl = ok && aamp_list_clone(&c, &a.root);
        if (cl) {
            Aamp x = a;
            x.root = c;
            check("aamp: deep clone of the root list equals the original", aamp_equal(&a, &x));
            aamp_list_free_contents(&c);
        } else {
            check("aamp: deep clone of the root list equals the original", false);
        }
        if (ok) aamp_free(&a);
    }
    // a new actor pack, like the builder will: Stole2 files + the edited link file, Yaz0-stored
    if (outdir) {
        SarcArchive np;
        sarc_init(&np);
        for (int i = 0; i < stole.count; i++) sarc_add(&np, stole.files[i].name, stole.files[i].data, stole.files[i].size, 0);
        size_t wn, yn;
        uint8_t *w = sarc_write(&np, &wn), *y = w ? yaz0_store(w, wn, &yn) : NULL;
        if (y) write_out(outdir, "Dm_CoopLinkE.sbactorpack", y, yn);
        free(w), free(y);
        sarc_free(&np);
    }

    // ---- malformed input must not crash: every prefix of a small SARC, and flipped bytes of an AAMP
    {
        SarcFile *f = sarc_find(&stole, "Actor/ModelList/PlayerStole2.bmodellist");
        int accepted = 0;
        for (size_t len = 0; f && len < f->size; len++) {
            Aamp a;
            if (aamp_read(f->data, len, &a)) accepted++, aamp_free(&a);
        }
        for (size_t i = 0; f && i < f->size; i++) {
            uint8_t *c = malloc(f->size);
            memcpy(c, f->data, f->size);
            c[i] ^= 0xFF;
            Aamp a;
            if (aamp_read(c, f->size, &a)) {
                size_t wn;
                uint8_t *w = aamp_write(&a, &wn);
                free(w);
                aamp_free(&a);
            }
            free(c);
        }
        for (size_t len = 0; len < sn && len < 3300; len += 1) {
            SarcArchive a;
            if (sarc_read(stole_dec, len, true, &a)) sarc_free(&a);
        }
        check("malformed: truncated / corrupted AAMP and truncated SARC do not crash", true);
        (void)accepted;
    }
out:
    sarc_free(&player), sarc_free(&stole), sarc_free(&tb);
    free(player_raw), free(stole_dec), free(stole_raw), free(title);
}

static int find_actor(BymlNode *actors, const char *name) {
    for (int i = 0; i < actors->v.arr.n; i++) {
        BymlNode *nm = byml_hash_get(&actors->v.arr.items[i], "name");
        if (nm && nm->type == BYML_STRING && !strcmp(nm->v.str, name)) return i;
    }
    return -1;
}
static int hashes_lower_bound(BymlNode *hashes, uint32_t crc) {
    int lo = 0, hi = hashes->v.arr.n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (hashes->v.arr.items[mid].v.u < crc) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void test_byml(const char *root, const char *outdir) {
    size_t n, dn = 0, wn = 0;
    uint8_t *raw = read_file(root, "Actor/ActorInfo.product.sbyml", &n);
    uint8_t *dec = raw ? yaz0_decompress(raw, n, &dn) : NULL;
    Byml a, b, c;
    bool ok = dec && byml_read(dec, dn, &a);
    check("byml: parse ActorInfo", ok);
    if (!ok) { free(raw), free(dec); return; }
    uint8_t *w = byml_write(&a, &wn);
    bool re = w && byml_read(w, wn, &b);
    check("byml: write, re-parse, trees equal", re && byml_equal(&a.root, &b.root) && a.version == b.version);
    printf("  (version %d, original %ld bytes, rewritten %ld bytes, byte identical: %s)\n", a.version, (long)dn, (long)wn,
           w && wn == dn && !memcmp(w, dec, dn) ? "yes" : "no");
    if (re) {  // writing twice is stable
        size_t w2n;
        uint8_t *w2 = byml_write(&b, &w2n);
        check("byml: writing the re-parsed tree gives the same bytes", w2 && w2n == wn && !memcmp(w, w2, wn));
        free(w2);
        byml_free(&b);
    }
    free(w);

    BymlNode *actors = byml_hash_get(&a.root, "Actors"), *hashes = byml_hash_get(&a.root, "Hashes");
    int idx = actors ? find_actor(actors, "Dm_PlayerStole2") : -1;
    bool done = false;
    int ins = -1;
    if (idx >= 0 && hashes && hashes->v.arr.n == actors->v.arr.n) {
        BymlNode cl;
        done = byml_node_clone(&cl, &actors->v.arr.items[idx]);
        BymlNode *inst = done ? byml_hash_get(&cl, "instSize") : NULL;
        int64_t old_inst = inst ? (inst->type == BYML_UINT ? (int64_t)inst->v.u : inst->v.i) : 0;
        done = done && inst && byml_hash_set_string(&cl, "name", "Dm_CoopLinkE") && byml_hash_set_int(&cl, "instSize", old_inst * 3) &&
               byml_hash_set_string(&cl, "bfres", "Link") && byml_hash_set_string(&cl, "mainModel", "Link") &&
               byml_hash_set_string(&cl, "profile", "NPC") && byml_hash_remove(&cl, "elink") && byml_hash_set_float(&cl, "sortKey", 0.0f);
        uint32_t crc = H("Dm_CoopLinkE");
        ins = hashes_lower_bound(hashes, crc);
        BymlNode h = {0};
        h.type = BYML_UINT, h.v.u = crc;
        done = done && byml_arr_insert(actors, ins, &cl) && byml_arr_insert(hashes, ins, &h);
        printf("  (instSize %ld -> %ld, inserted at %d of %d)\n", (long)old_inst, (long)old_inst * 3, ins, actors->v.arr.n);
    }
    check("byml: clone Dm_PlayerStole2 as Dm_CoopLinkE, insert into Actors/Hashes at the sorted position", done);
    wn = 0;
    w = done ? byml_write(&a, &wn) : NULL;
    re = w && byml_read(w, wn, &c);
    bool good = false;
    if (re) {
        BymlNode *ac = byml_hash_get(&c.root, "Actors"), *hs = byml_hash_get(&c.root, "Hashes");
        int i = hs ? hashes_lower_bound(hs, H("Dm_CoopLinkE")) : -1;
        BymlNode *e = ac && i >= 0 ? byml_arr_at(ac, i) : NULL;
        BymlNode *nm = e ? byml_hash_get(e, "name") : NULL, *mm = e ? byml_hash_get(e, "mainModel") : NULL;
        BymlNode *pr = e ? byml_hash_get(e, "profile") : NULL, *is = e ? byml_hash_get(e, "instSize") : NULL;
        bool sorted = hs && hs->v.arr.n == ac->v.arr.n;
        for (int k = 1; hs && k < hs->v.arr.n; k++) sorted = sorted && hs->v.arr.items[k - 1].v.u < hs->v.arr.items[k].v.u;
        for (int k = 0; ac && k < ac->v.arr.n && sorted; k += 97) {  // Hashes stay parallel to Actors
            BymlNode *an = byml_hash_get(&ac->v.arr.items[k], "name");
            sorted = an && an->type == BYML_STRING && H(an->v.str) == hs->v.arr.items[k].v.u;
        }
        good = nm && !strcmp(nm->v.str, "Dm_CoopLinkE") && mm && !strcmp(mm->v.str, "Link") && pr && !strcmp(pr->v.str, "NPC") &&
               is && is->v.i == 79008 * 3 && sorted && byml_equal(&a.root, &c.root) && !byml_hash_get(e, "elink") &&
               find_actor(ac, "Dm_CoopLinkE") == i && find_actor(ac, "Dm_PlayerStole2") >= 0 && find_actor(ac, "GameROMPlayer") >= 0;
        write_out(outdir, "ActorInfo.edit.byml", w, wn);
        byml_free(&c);
    }
    check("byml: edited ActorInfo written, re-parsed, entry found by crc (Hashes sorted and parallel)", good);
    free(w);

    // a tree with 64-bit values, nested containers and a null, from scratch
    {
        Byml t;
        memset(&t, 0, sizeof t);
        t.version = 2, t.root.type = BYML_HASH;
        bool ok2 = byml_hash_set_string(&t.root, "zeta", "z") && byml_hash_set_int(&t.root, "alpha", -5) &&
                   byml_hash_set_bool(&t.root, "flag", true) && byml_hash_set_float(&t.root, "f", 1.5f);
        BymlNode *x = ok2 ? byml_hash_set_string(&t.root, "arr", "x") ? byml_hash_get(&t.root, "arr") : NULL : NULL;
        if (x) {
            byml_node_free(x);
            x->type = BYML_ARRAY;
            BymlNode i64 = {0}, u64 = {0}, dd = {0}, nl = {0};
            i64.type = BYML_INT64, i64.v.i64 = -123456789012345LL;
            u64.type = BYML_UINT64, u64.v.u64 = 0xFFFFFFFFFFFFFFFFull;
            dd.type = BYML_DOUBLE, dd.v.d = 2.5;
            nl.type = BYML_NULL;
            ok2 = byml_arr_insert(x, 0, &i64) && byml_arr_insert(x, 1, &u64) && byml_arr_insert(x, 2, &dd) && byml_arr_insert(x, 1, &nl);
        }
        size_t tn;
        uint8_t *tw = ok2 ? byml_write(&t, &tn) : NULL;
        Byml t2;
        bool r2 = tw && byml_read(tw, tn, &t2);
        check("byml: small tree with 64-bit values, null, bool, float round-trips", r2 && byml_equal(&t.root, &t2.root));
        if (r2) byml_free(&t2);
        free(tw);
        byml_free(&t);
    }
    // malformed: prefixes and flipped bytes of the head of a small BYML must not crash
    {
        size_t tn;
        Byml t;
        memset(&t, 0, sizeof t);
        t.version = 2, t.root.type = BYML_HASH;
        byml_hash_set_string(&t.root, "k", "v");
        uint8_t *tw = byml_write(&t, &tn);
        for (size_t len = 0; tw && len < tn; len++) {
            Byml x;
            if (byml_read(tw, len, &x)) byml_free(&x);
        }
        for (size_t i = 0; tw && i < tn; i++) {
            tw[i] ^= 0xFF;
            Byml x;
            if (byml_read(tw, tn, &x)) byml_free(&x);
            tw[i] ^= 0xFF;
        }
        for (size_t len = 0; len < dn && len < 4000; len += 7) {  // (a prefix of the real file)
            Byml x;
            if (byml_read(dec, len, &x)) byml_free(&x);
        }
        check("malformed: truncated / corrupted BYML does not crash", true);
        free(tw);
        byml_free(&t);
    }
    byml_free(&a);
    free(raw), free(dec);
}

static void test_rstb(const char *root, const char *outdir) {
    size_t n, dn = 0, wn = 0;
    uint8_t *raw = read_file(root, "System/Resource/ResourceSizeTable.product.srsizetable", &n);
    uint8_t *dec = raw ? yaz0_decompress(raw, n, &dn) : NULL;
    Rstb t, t2;
    bool ok = dec && rstb_read(dec, dn, &t);
    check("rstb: read ResourceSizeTable", ok);
    if (!ok) { free(raw), free(dec); return; }
    printf("  (%u crc entries, %u name entries)\n", t.ncrc, t.nname);
    char nm[256];
    rstb_name_from_path("Actor/Pack/Dm_PlayerStole2.sbactorpack", nm, sizeof nm);
    bool nameok = !strcmp(nm, "Actor/Pack/Dm_PlayerStole2.bactorpack");
    char nm2[256];
    rstb_name_from_path("Pack/Foo.sarc", nm2, sizeof nm2);
    nameok = nameok && !strcmp(nm2, "Pack/Foo.sarc");
    check("rstb: name from path drops the 's' of the Yaz0 extension", nameok);
    uint32_t sz = 0, sz2 = 0;
    check("rstb: look up Actor/Pack/Dm_PlayerStole2.bactorpack", rstb_get(&t, nm, &sz) && sz > 0);
    printf("  (size %u)\n", sz);
    check("rstb: a name that is not in the table is not found", !rstb_get(&t, "Actor/Pack/Dm_CoopLinkE.bactorpack", &sz2));
    bool set = rstb_set(&t, "Actor/Pack/Dm_CoopLinkE.bactorpack", 123456);
    uint8_t *w = set ? rstb_write(&t, &wn) : NULL;
    bool re = w && rstb_read(w, wn, &t2);
    uint32_t a = 0, b = 0;
    bool sorted = re;
    for (uint32_t i = 1; re && i < t2.ncrc; i++) sorted = sorted && t2.crc[i - 1].crc < t2.crc[i].crc;
    check("rstb: add Dm_CoopLinkE, write, re-read, both found, crc order kept",
          re && sorted && rstb_get(&t2, nm, &a) && a == sz && rstb_get(&t2, "Actor/Pack/Dm_CoopLinkE.bactorpack", &b) && b == 123456 &&
              t2.ncrc == t.ncrc && t2.ncrc == (dn - 12 - (size_t)t.nname * 132) / 8 + 1);
    // the untouched table re-written is byte identical
    bool upd = re && rstb_set(&t2, "Actor/Pack/Dm_CoopLinkE.bactorpack", 99) && rstb_get(&t2, "Actor/Pack/Dm_CoopLinkE.bactorpack", &b) && b == 99;
    check("rstb: set on an existing entry replaces it", upd);
    {
        Rstb t3;
        size_t un;
        rstb_read(dec, dn, &t3);
        uint8_t *u = rstb_write(&t3, &un);
        printf("  (untouched table re-written byte identical: %s)\n", u && un == dn && !memcmp(u, dec, dn) ? "yes" : "no");
        free(u);
        rstb_free(&t3);
    }
    write_out(outdir, "ResourceSizeTable.edit.rstb", w, wn);
    if (re) rstb_free(&t2);
    free(w);
    rstb_free(&t);
    for (size_t len = 0; dec && len < 40; len++) {
        Rstb x;
        if (rstb_read(dec, len, &x)) rstb_free(&x);
    }
    free(raw), free(dec);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <romfs root> [<out dir>]\n", argv[0]);
        return 2;
    }
    const char *out = argc > 2 ? argv[2] : NULL;
    g_outdir = out;
    test_yaz0(argv[1]);
    test_sarc_aamp(argv[1], out);
    test_byml(argv[1], out);
    test_rstb(argv[1], out);
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
