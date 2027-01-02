// Tests for the BCML mod (.bnp) support: runtime/bnp_parse.c, runtime/msbt.c, yaz0_compress, runtime/bnp.c (unpack and
// merge) against the player's own RomFS (never copied into the repo) and a real .bnp (a Switch outfit mod).
// Usage: test_bnp <romfs root> <a .bnp> <work dir>   (the work dir gets game data: keep it outside the repo)
//        test_bnp <work dir>                         (only the tests with made-up files)
#include "../runtime/bnp.h"
#include "../runtime/bnp_parse.h"
#include "../runtime/botw_formats.h"
#include "../runtime/msbt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static int g_fail;
static void check(const char *name, bool ok) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) g_fail++;
}

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(sz > 0 ? (size_t)sz + 1 : 1);
    if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) free(d), d = NULL;
    fclose(f);
    if (d) d[sz] = 0;
    *n = d ? (size_t)sz : 0;
    return d;
}

static int reads;
static uint8_t *rom_read(void *ud, const char *rel, size_t *n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", (const char *)ud, rel);
    reads++;
    return slurp(path, n);
}

static uint8_t *unyaz(uint8_t *d, size_t n, size_t *out_n) {
    if (d && n >= 16 && !memcmp(d, "Yaz0", 4)) {
        uint8_t *u = yaz0_decompress(d, n, out_n);
        free(d);
        return u;
    }
    *out_n = n;
    return d;
}

static uint8_t *out_file(const char *root, const char *rel, size_t *n) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    size_t rn = 0;
    uint8_t *d = slurp(p, &rn);  // (before rn is read)
    return unyaz(d, rn, n);
}

static bool exists(const char *p) {
    struct stat sb;
    return !stat(p, &sb);
}

static void logline(const char *s) { printf("  log: %s\n", s); }

// ------------------------------------------------------------------ parsers
static void test_parsers(void) {
    BymlNode n;
    const char *j = "{\"a\": [1, -2, 3.5, \"x\\u00e9\\ud83d\\ude00\"], \"b\": {\"c\": true, \"d\": null}, \"e\": 4294967296}";
    bool ok = bnp_json_parse(j, strlen(j), &n);
    check("json: parses", ok);
    if (ok) {
        BymlNode *a = byml_hash_get(&n, "a"), *b = byml_hash_get(&n, "b");
        check("json: array", a && a->type == BYML_ARRAY && a->v.arr.n == 4 && a->v.arr.items[1].type == BYML_INT &&
                                 a->v.arr.items[1].v.i == -2 && a->v.arr.items[2].type == BYML_DOUBLE);
        check("json: unicode escapes", a && !strcmp(a->v.arr.items[3].v.str, "x\xC3\xA9\xF0\x9F\x98\x80"));
        check("json: nested", b && byml_hash_get(b, "c")->v.b && byml_hash_get(b, "d")->type == BYML_NULL);
        check("json: s64", byml_hash_get(&n, "e")->type == BYML_INT64);
        byml_node_free(&n);
    }
    check("json: rejects junk", !bnp_json_parse("{\"a\": 1,}", 9, &n) && !bnp_json_parse("[1 2]", 5, &n));

    const char *y =
        "add:\n"
        "- {DataName: A, HashValue: -5}\n"
        "- {DataName: 'B c', HashValue: 7}\n"
        "del: []\n"
        "'123':\n"
        "  aabb: {X: 0.5,Y: -1.0,Z: 2}\n"
        "  empty: \n"
        "  tags: {t1: 5,t2: !u 0x84F40EC6}\n"
        "  big: !l 5000000000\n"
        "  list:\n"
        "  - Values: [0.0, 1.5]\n"
        "    Other: x\n"
        "  - plain\n"
        "  q: \"a\\nb\"\n"
        "  inf: .inf\n"
        "last: true\n";
    ok = bnp_yaml_parse(y, strlen(y), &n);
    check("yaml: parses", ok);
    if (ok) {
        BymlNode *add = byml_hash_get(&n, "add"), *e = byml_hash_get(&n, "123");
        check("yaml: indentless sequence of flow maps", add && add->type == BYML_ARRAY && add->v.arr.n == 2 &&
                                                            !strcmp(byml_hash_get(&add->v.arr.items[1], "DataName")->v.str, "B c") &&
                                                            byml_hash_get(&add->v.arr.items[0], "HashValue")->v.i == -5);
        check("yaml: empty flow sequence", byml_hash_get(&n, "del") && byml_hash_get(&n, "del")->type == BYML_ARRAY);
        BymlNode *ab = e ? byml_hash_get(e, "aabb") : NULL;
        check("yaml: floats and ints in flow", ab && byml_hash_get(ab, "X")->type == BYML_FLOAT && byml_hash_get(ab, "Z")->type == BYML_INT);
        check("yaml: empty value is an empty string", e && byml_hash_get(e, "empty")->type == BYML_STRING && !byml_hash_get(e, "empty")->v.str[0]);
        BymlNode *tg = e ? byml_hash_get(e, "tags") : NULL;
        check("yaml: !u", tg && byml_hash_get(tg, "t2")->type == BYML_UINT && byml_hash_get(tg, "t2")->v.u == 0x84F40EC6u);
        check("yaml: !l", e && byml_hash_get(e, "big")->type == BYML_INT64 && byml_hash_get(e, "big")->v.i64 == 5000000000ll);
        BymlNode *l = e ? byml_hash_get(e, "list") : NULL;
        check("yaml: sequence of block maps", l && l->type == BYML_ARRAY && l->v.arr.n == 2 && l->v.arr.items[0].type == BYML_HASH &&
                                                  byml_hash_get(&l->v.arr.items[0], "Other") &&
                                                  byml_hash_get(&l->v.arr.items[0], "Values")->v.arr.n == 2 &&
                                                  l->v.arr.items[1].type == BYML_STRING);
        check("yaml: double-quoted escapes", e && !strcmp(byml_hash_get(e, "q")->v.str, "a\nb"));
        check("yaml: .inf", e && byml_hash_get(e, "inf")->type == BYML_FLOAT);
        check("yaml: key after a nested map", byml_hash_get(&n, "last") && byml_hash_get(&n, "last")->v.b);
        byml_node_free(&n);
    }
}

// ------------------------------------------------------------------ yaz0, msbt
static void test_yaz0(const char *romfs) {
    size_t n = 300000;
    uint8_t *d = malloc(n);
    srand(7);
    for (size_t i = 0; i < n; i++) d[i] = i < n / 2 ? (uint8_t)rand() : (uint8_t)("abcabcabd"[i % 9] + (i / 5000 % 3));
    size_t cn, un;
    uint8_t *c = yaz0_compress(d, n, &cn), *u = c ? yaz0_decompress(c, cn, &un) : NULL;
    check("yaz0: round trip", u && un == n && !memcmp(u, d, n));
    free(c), free(u), free(d);
    char p[1024];
    snprintf(p, sizeof p, "%s/Actor/ActorInfo.product.sbyml", romfs);
    size_t rn = 0;
    uint8_t *raw = slurp(p, &rn);
    uint8_t *a = unyaz(raw, rn, &n);
    clock_t t0 = clock();
    c = a ? yaz0_compress(a, n, &cn) : NULL;
    double s = (double)(clock() - t0) / CLOCKS_PER_SEC;
    u = c ? yaz0_decompress(c, cn, &un) : NULL;
    check("yaz0: ActorInfo round trip", u && un == n && !memcmp(u, a, n));
    printf("  ActorInfo %zu -> %zu bytes (the game's: %zu) in %.2f s\n", n, cn, rn, s);
    free(a), free(c), free(u);
    // a zero-length and a 1-byte input
    c = yaz0_compress((const uint8_t *)"", 0, &cn), u = c ? yaz0_decompress(c, cn, &un) : NULL;
    check("yaz0: empty", c && cn == 16);
    free(c), free(u);
}

static void test_msbt(const char *romfs) {
    char p[1024];
    snprintf(p, sizeof p, "%s/Pack/Bootup_USen.pack", romfs);
    size_t n;
    uint8_t *pack = slurp(p, &n);
    SarcArchive a, msg;
    bool ok = pack && sarc_read(pack, n, false, &a);
    check("msbt: Bootup_USen.pack", ok);
    if (!ok) return free(pack);
    SarcFile *mf = sarc_find(&a, "Message/Msg_USen.product.ssarc");
    size_t mn;
    uint8_t *md = mf ? yaz0_decompress(mf->data, mf->size, &mn) : NULL;
    ok = md && sarc_read(md, mn, false, &msg);
    SarcFile *f = ok ? sarc_find(&msg, "ActorType/ArmorUpper.msbt") : NULL;
    Msbt m;
    ok = f && msbt_read(f->data, f->size, &m);
    check("msbt: reads ArmorUpper.msbt", ok);
    if (ok) {
        size_t wn;
        uint8_t *w = msbt_write(&m, &wn);
        check("msbt: written again, the same bytes", w && wn == f->size && !memcmp(w, f->data, wn));
        free(w);
        const MsbtText *t = msbt_get(&m, "Armor_001_Upper_Name");
        check("msbt: a label's text", t && t->n > 1);
        uint16_t txt[] = {'H', 'i', 0x00E9};
        int before = m.ntexts;
        check("msbt: adds", msbt_set(&m, "Armor_Test_Upper_Name", txt, 3) && m.ntexts == before + 1);
        w = msbt_write(&m, &wn);
        Msbt m2;
        bool r2 = w && msbt_read(w, wn, &m2);
        const MsbtText *t2 = r2 ? msbt_get(&m2, "Armor_Test_Upper_Name") : NULL;
        check("msbt: the added text read back", t2 && t2->n == 4 && t2->u[2] == 0x00E9 && t2->u[3] == 0);
        check("msbt: the others kept", r2 && msbt_get(&m2, "Armor_001_Upper_Name") && m2.nlabels == m.nlabels);
        if (r2) msbt_free(&m2);
        free(w);
        msbt_free(&m);
    }
    sarc_free(&msg), sarc_free(&a);
    free(md), free(pack);
}

// ------------------------------------------------------------------ unpack + merge
static BymlNode *actor_entry(Byml *info, const char *name) {
    BymlNode *acts = byml_hash_get(&info->root, "Actors"), *hashes = byml_hash_get(&info->root, "Hashes");
    uint32_t crc = botw_name_hash(name);
    for (int i = 0; acts && hashes && i < hashes->v.arr.n; i++) {
        BymlNode *h = &hashes->v.arr.items[i];
        uint32_t v = h->type == BYML_UINT ? h->v.u : (uint32_t)h->v.i;
        if (v == crc) return &acts->v.arr.items[i];
    }
    return NULL;
}

static bool hashes_sorted(Byml *info) {
    BymlNode *hashes = byml_hash_get(&info->root, "Hashes"), *acts = byml_hash_get(&info->root, "Actors");
    if (!hashes || !acts || hashes->v.arr.n != acts->v.arr.n) return false;
    for (int i = 1; i < hashes->v.arr.n; i++) {
        BymlNode *a = &hashes->v.arr.items[i - 1], *b = &hashes->v.arr.items[i];
        uint32_t x = a->type == BYML_UINT ? a->v.u : (uint32_t)a->v.i, y = b->type == BYML_UINT ? b->v.u : (uint32_t)b->v.i;
        if (x >= y) return false;
    }
    return true;
}

static bool shop_has(const uint8_t *pack, size_t n, const char *item, int *items) {
    SarcArchive a;
    if (!sarc_read(pack, n, false, &a)) return false;
    SarcFile *f = sarc_find(&a, "Actor/ShopData/Npc_TripMaster_15.bshop");
    Aamp s;
    bool found = false;
    *items = 0;
    if (f && aamp_read(f->data, f->size, &s)) {
        for (int o = 0; o < s.root.nobjs; o++)
            for (int k = 0; k < s.root.objs[o].n; k++) {
                AampParam *p = &s.root.objs[o].params[k];
                if (p->str && !strncmp(p->str, "Armor_", 6)) (*items)++;
                if (p->str && !strcmp(p->str, item)) found = true;
            }
        aamp_free(&s);
    }
    sarc_free(&a);
    return found;
}

static bool flag_in(const uint8_t *boot, size_t n, const char *archive, const char *name) {
    SarcArchive a, g;
    if (!sarc_read(boot, n, false, &a)) return false;
    SarcFile *f = sarc_find(&a, archive);
    size_t gn;
    uint8_t *gd = f ? yaz0_decompress(f->data, f->size, &gn) : NULL;
    bool found = false;
    if (gd && sarc_read(gd, gn, false, &g)) {
        for (int i = 0; i < g.count && !found; i++) {
            // (the names are plain strings in the BYML's string table)
            for (size_t k = 0; k + strlen(name) < g.files[i].size && !found; k++)
                found = !memcmp(g.files[i].data + k, name, strlen(name) + 1);
        }
        sarc_free(&g);
    }
    free(gd);
    sarc_free(&a);
    return found;
}

static void test_mod(const char *romfs, const char *bnp, const char *work) {
    char mod[1024], mod2[1024], out[1024], why[512], cmd[3200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", work, work);
    if (system(cmd)) return check("work dir", false);
    snprintf(mod, sizeof mod, "%s/mods/hanabi", work);
    snprintf(mod2, sizeof mod2, "%s/mods/hanabi2", work);
    snprintf(out, sizeof out, "%s/mods/.bnp-game", work);
    char junk[1100];
    snprintf(junk, sizeof junk, "%s/junk.bnp", work);
    FILE *jf = fopen(junk, "wb");
    if (jf) fputs("not an archive", jf), fclose(jf);
    check("unpack: refuses a file that isn't 7z", !bnp_unpack(junk, mod, why, sizeof why) && why[0] && !exists(mod));
    printf("  (%s)\n", why);
    clock_t t0 = clock();
    bool ok = bnp_unpack(bnp, mod, why, sizeof why);
    printf("  unpacked in %.2f s %s\n", (double)(clock() - t0) / CLOCKS_PER_SEC, why);
    check("unpack: the real .bnp", ok);
    if (!ok) return;
    char p[1300];
    snprintf(p, sizeof p, "%s/romfs/Actor/Pack/Armor_Hanabi_Upper.sbactorpack", mod);
    check("unpack: romfs/ in place", exists(p));
    snprintf(p, sizeof p, "%s/romfs/System/Resource/ResourceSizeTable.product.srsizetable", mod);
    check("unpack: its own ResourceSizeTable left out", !exists(p));
    snprintf(p, sizeof p, "%s/bnp/logs/actorinfo.yml", mod);
    check("unpack: logs in bnp/", exists(p) && bnp_is_mod(mod));
    snprintf(p, sizeof p, "%s/about.txt", mod);
    check("unpack: about.txt", exists(p));
    char un[256];
    bnp_unsupported(mod, un, sizeof un);
    check("unsupported logs: none for this mod", !un[0]);
    printf("  (unsupported: '%s')\n", un);

    const char *dirs[2] = {mod, mod2};
    reads = 0;
    t0 = clock();
    ok = bnp_merge(dirs, 1, false, rom_read, (void *)romfs, "test-1.0.0", out, why, sizeof why);
    printf("  merged in %.2f s (%d game reads) %s\n", (double)(clock() - t0) / CLOCKS_PER_SEC, reads, why);
    check("merge: succeeds", ok);
    if (!ok) return;
    char root[1100];
    snprintf(root, sizeof root, "%s/romfs", out);
    size_t n;
    uint8_t *d = out_file(root, "Actor/ActorInfo.product.sbyml", &n);
    Byml info;
    ok = d && byml_read(d, n, &info);
    check("merge: ActorInfo written", ok);
    if (ok) {
        BymlNode *e = actor_entry(&info, "Armor_Hanabi_Upper");
        BymlNode *nm = e ? byml_hash_get(e, "name") : NULL, *pr = e ? byml_hash_get(e, "profile") : NULL;
        check("merge: ActorInfo has Armor_Hanabi_Upper", nm && !strcmp(nm->v.str, "Armor_Hanabi_Upper") && pr && !strcmp(pr->v.str, "ArmorUpper"));
        check("merge: ActorInfo has Armor_Sparkle_Head", actor_entry(&info, "Armor_Sparkle_Head") != NULL);
        check("merge: ActorInfo keeps the game's", actor_entry(&info, "Armor_001_Upper") && actor_entry(&info, "GameROMPlayer"));
        check("merge: ActorInfo Hashes sorted", hashes_sorted(&info));
        BymlNode *bb = e ? byml_hash_get(e, "aabbMax") : NULL;
        check("merge: ActorInfo float vectors", bb && byml_hash_get(bb, "X") && byml_hash_get(bb, "X")->type == BYML_FLOAT);
        byml_free(&info);
    }
    free(d);
    d = out_file(root, "Actor/Pack/Npc_TripMaster_15.sbactorpack", &n);
    int items = 0;
    check("merge: the Kara Kara shop sells Armor_Hanabi_Upper", d && shop_has(d, n, "Armor_Hanabi_Upper", &items));
    printf("  (armor items in the shop: %d)\n", items);
    if (d) {
        SarcArchive a;
        bool r = sarc_read(d, n, false, &a);
        size_t vn;
        char vp[1100];
        snprintf(vp, sizeof vp, "%s/Actor/Pack/Npc_TripMaster_15.sbactorpack", romfs);
        uint8_t *vd = slurp(vp, &vn), *vu = vd ? unyaz(vd, vn, &vn) : NULL;
        SarcArchive v;
        bool vr = vu && sarc_read(vu, vn, false, &v);
        check("merge: the shop's pack keeps all its files", r && vr && a.count == v.count);
        if (r) sarc_free(&a);
        if (vr) sarc_free(&v);
        free(vu);
    }
    free(d);
    d = out_file(root, "Pack/Bootup.pack", &n);
    check("merge: game data flag IsGet_Armor_Hanabi_Upper", d && flag_in(d, n, "GameData/gamedata.ssarc", "IsGet_Armor_Hanabi_Upper"));
    check("merge: save data flag EquipTime_Armor_Hanabi_Upper", d && flag_in(d, n, "GameData/savedataformat.ssarc", "EquipTime_Armor_Hanabi_Upper"));
    check("merge: the game's flags kept", d && flag_in(d, n, "GameData/gamedata.ssarc", "IsGet_Armor_001_Upper"));
    free(d);
    d = out_file(root, "Pack/Bootup_USen.pack", &n);
    {
        SarcArchive a, msg;
        bool r = d && sarc_read(d, n, false, &a);
        SarcFile *mf = r ? sarc_find(&a, "Message/Msg_USen.product.ssarc") : NULL;
        size_t mn;
        uint8_t *md = mf ? yaz0_decompress(mf->data, mf->size, &mn) : NULL;
        bool mr = md && sarc_read(md, mn, false, &msg);
        SarcFile *f = mr ? sarc_find(&msg, "ActorType/ArmorUpper.msbt") : NULL;
        Msbt m;
        bool ok2 = f && msbt_read(f->data, f->size, &m);
        const MsbtText *t = ok2 ? msbt_get(&m, "Armor_Hanabi_Upper_Name") : NULL;
        check("merge: USen text for Armor_Hanabi_Upper_Name", t && t->n > 1);
        if (t) {
            printf("  (Armor_Hanabi_Upper_Name: ");
            for (size_t k = 0; k + 1 < t->n; k++) printf(t->u[k] < 0x80 ? "%c" : "\\u%04x", t->u[k]);
            printf(")\n");
        }
        check("merge: the game's texts kept", ok2 && msbt_get(&m, "Armor_001_Upper_Name"));
        if (ok2) msbt_free(&m);
        if (mr) sarc_free(&msg);
        if (r) sarc_free(&a);
        free(md);
    }
    free(d);
    d = out_file(root, "System/Resource/ResourceSizeTable.product.srsizetable", &n);
    Rstb t;
    ok = d && rstb_read(d, n, &t);
    check("merge: ResourceSizeTable written", ok);
    if (ok) {
        uint32_t sz;
        check("merge: RSTB has the mod's model", rstb_get(&t, "Model/Armor_Hanabi.bfres", &sz) && sz > 0);
        check("merge: RSTB has the mod's pack", rstb_get(&t, "Actor/Pack/Armor_Hanabi_Upper.bactorpack", &sz));
        check("merge: RSTB without Msg_USen (resized by the game)", !rstb_get(&t, "Message/Msg_USen.product.sarc", &sz));
        check("merge: RSTB keeps the game's", rstb_get(&t, "Actor/Pack/Armor_001_Upper.bactorpack", &sz));
        rstb_free(&t);
    }
    free(d);
    // the stamp: nothing done the second time
    reads = 0;
    ok = bnp_merge(dirs, 1, false, rom_read, (void *)romfs, "test-1.0.0", out, why, sizeof why);
    check("merge: up to date the second time", ok && reads == 0);
    // two mods (the same one twice): still merges
    snprintf(cmd, sizeof cmd, "cp -r '%s' '%s'", mod, mod2);
    if (!system(cmd)) {
        ok = bnp_merge(dirs, 2, false, rom_read, (void *)romfs, "test-1.0.0", out, why, sizeof why);
        check("merge: two mods", ok);
        d = out_file(root, "Actor/Pack/Npc_TripMaster_15.sbactorpack", &n);
        int items2 = 0;
        check("merge: two mods, no item twice", d && shop_has(d, n, "Armor_Hanabi_Upper", &items2) && items2 == items);
        free(d);
    }
    ok = bnp_merge(dirs, 0, false, rom_read, (void *)romfs, "test-1.0.0", out, why, sizeof why);
    check("merge: none removes the folder", ok && !exists(out));
    snprintf(out, sizeof out, "%s/mods/.bnp-dlc", work);
    ok = bnp_merge(dirs, 1, true, rom_read, (void *)romfs, "test-1.0.0", out, why, sizeof why);
    check("merge: the DLC part (nothing of the DLC's)", ok);
}

// An archive merged inside a pack, and its entry in the size table (#870). A made-up game: no game files needed.
static void put(const char *root, const char *rel, uint8_t *d, size_t n) {
    char p[1300], cmd[1400];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    snprintf(cmd, sizeof cmd, "mkdir -p \"$(dirname '%s')\"", p);
    FILE *f = system(cmd) ? NULL : fopen(p, "wb");
    if (f) fwrite(d, 1, n, f), fclose(f);
    free(d);
}
// Pack/Menus.pack with Layout/Common.sblarc in it: files of n1 and n2 bytes (0: without it). Returns the archive's size.
static size_t put_menus(const char *root, const char *name1, size_t n1, const char *name2, size_t n2) {
    uint8_t *zero = calloc(1, n1 > n2 ? n1 : n2);
    SarcArchive in, pack;
    sarc_init(&in), sarc_init(&pack);
    if (n1) sarc_add(&in, name1, zero, n1, 8);
    if (n2) sarc_add(&in, name2, zero, n2, 8);
    size_t n, cn, pn;
    uint8_t *d = sarc_write(&in, &n), *c = yaz0_compress(d, n, &cn);
    sarc_add(&pack, "Layout/Common.sblarc", c, cn, 8);
    uint8_t *p = sarc_write(&pack, &pn);
    put(root, "Pack/Menus.pack", p, pn);
    free(zero), free(d), free(c);
    sarc_free(&in), sarc_free(&pack);
    return n;
}
// The mod: adds blyt/New.bflyt, or has its own blyt/Menu.bflyt; its table says `says` for the archive (0: nothing). The
// merged archive's size and its entry in the table (-1: none), with room the game's own had to spare.
static bool nested_case(const char *work, bool adds, int64_t says, size_t room, bool entry, size_t *merged, int64_t *table) {
    char game[1000], mod[1000], out[1000], cmd[3200], js[200], why[300] = "";
    snprintf(game, sizeof game, "%s/nested/game", work), snprintf(mod, sizeof mod, "%s/nested/mod", work);
    snprintf(out, sizeof out, "%s/nested/out", work);
    snprintf(cmd, sizeof cmd, "rm -rf '%s/nested'", work);
    if (system(cmd)) return false;
    size_t gn = put_menus(game, "blyt/Menu.bflyt", 50000, "blyt/OnlyInThisVersion.bflyt", 30000);
    Rstb t;
    memset(&t, 0, sizeof t);
    rstb_set(&t, "Layout/Other.blarc", 1234);
    if (entry) rstb_set(&t, "Layout/Common.blarc", (uint32_t)(gn + room));
    size_t tn;
    uint8_t *td = rstb_write(&t, &tn);
    rstb_free(&t);
    put(game, "System/Resource/ResourceSizeTable.product.srsizetable", td, tn);
    char mroot[1100];
    snprintf(mroot, sizeof mroot, "%s/romfs", mod);
    put_menus(mroot, adds ? "blyt/New.bflyt" : "blyt/Menu.bflyt", adds ? 20000 : 50000, NULL, 0);
    put(mod, "bnp/info.json", (uint8_t *)strdup("{}"), 2);
    snprintf(js, sizeof js, "{\"Pack/Menus.pack\": \"01007EF00011E000\\\\romfs\\\\Pack\\\\Menus.pack\"}");
    put(mod, "bnp/logs/packs.json", (uint8_t *)strdup(js), strlen(js));
    snprintf(js, sizeof js, "{\"Layout/Common.blarc\": %lld}", (long long)says);
    if (says) put(mod, "bnp/logs/rstb.json", (uint8_t *)strdup(js), strlen(js));
    const char *dirs[1] = {mod};
    if (!bnp_merge(dirs, 1, false, rom_read, game, "nested", out, why, sizeof why)) return printf("  (%s)\n", why), false;
    char root[1100];
    snprintf(root, sizeof root, "%s/romfs", out);
    size_t n, an = 0;
    uint8_t *d = out_file(root, "Pack/Menus.pack", &n);
    SarcArchive pack, in;
    bool ok = d && sarc_read(d, n, false, &pack);
    if (ok) {
        SarcFile *f = sarc_find(&pack, "Layout/Common.sblarc");
        uint8_t *a = f ? yaz0_decompress(f->data, f->size, &an) : NULL;
        ok = a && sarc_read(a, an, false, &in);
        if (ok) {
            ok = sarc_find(&in, "blyt/Menu.bflyt") && sarc_find(&in, "blyt/OnlyInThisVersion.bflyt") && (!adds || sarc_find(&in, "blyt/New.bflyt"));
            sarc_free(&in);
        }
        free(a);
        sarc_free(&pack);
    }
    free(d);
    *merged = an, *table = -1;
    d = out_file(root, "System/Resource/ResourceSizeTable.product.srsizetable", &n);
    uint32_t sz;
    if (d && rstb_read(d, n, &t)) {
        if (rstb_get(&t, "Layout/Common.blarc", &sz)) *table = sz;
        ok = ok && rstb_get(&t, "Layout/Other.blarc", &sz) && sz == 1234;
        rstb_free(&t);
    } else ok = false;
    free(d);
    return ok;
}
static void test_nested_size(const char *work) {
    size_t n;
    int64_t t;
    bool ok = nested_case(work, true, 0, 3000, true, &n, &t);
    check("size table: an archive merged inside a pack, the mod says nothing", ok && t >= (int64_t)n + 3000);
    ok = nested_case(work, true, 71000, 3000, true, &n, &t);
    check("size table: ... the mod's number is for a smaller version of the game's file", ok && t >= (int64_t)n + 3000);
    ok = nested_case(work, true, 85000, 3000, true, &n, &t);
    check("size table: ... bigger than the game's, still too small", ok && t >= (int64_t)n + 3000);
    ok = nested_case(work, true, 900000, 3000, true, &n, &t);
    check("size table: ... already enough: kept", ok && t == 900000);
    ok = nested_case(work, false, 0, 3000, true, &n, &t);
    check("size table: the archive didn't grow: the game's number kept", ok && t == (int64_t)n + 3000);
    ok = nested_case(work, true, 0, 0, false, &n, &t);
    check("size table: no entry: none added", ok && t == -1);
}

int main(int argc, char **argv) {
    if (argc == 2) {  // (what needs neither the game's files nor a mod)
        bnp_log = logline;
        test_parsers();
        test_nested_size(argv[1]);
        printf("%s (%d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
        return g_fail != 0;
    }
    if (argc < 4) {
        fprintf(stderr, "usage: %s <romfs root> <a .bnp> <work dir>\n       %s <work dir>  (only what needs no game files)\n", argv[0], argv[0]);
        return 2;
    }
    bnp_log = logline;
    test_parsers();
    test_nested_size(argv[3]);
    test_yaz0(argv[1]);
    test_msbt(argv[1]);
    test_mod(argv[1], argv[2], argv[3]);
    printf("%s (%d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail != 0;
}
