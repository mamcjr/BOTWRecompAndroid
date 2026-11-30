// Tests for runtime/coop_save.c against the player's own RomFS and saves (only read; never copied into the repo; nothing
// of a save's contents is printed). Usage: test_coop_save <romfs root> <out dir> <save_0 folder>...
// LIST=<class number> prints the flag names of that class (game data: for the terminal only). FUZZ=<rounds>.
#define _GNU_SOURCE
#include "../runtime/coop_save.h"
#include "../runtime/botw_formats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail, g_pass;
static void check(const char *name, bool ok) {
    if (!ok) printf("FAIL: %s\n", name), g_fail++;
    else g_pass++;
}
#define CHECK(x) check(#x, (x))

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    *n = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    uint8_t *d = malloc(sz > 0 ? (size_t)sz : 1);
    if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) free(d), d = NULL;
    fclose(f);
    if (d) *n = (size_t)sz;
    return d;
}
static void spit(const char *path, const void *d, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(d, 1, n, f) != n) printf("can't write %s\n", path), exit(2);
    fclose(f);
}
static uint8_t *rom_read(void *ud, const char *rel, size_t *n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", (const char *)ud, rel);
    return slurp(path, n);
}

// ------------------------------------------------------------------ little helpers on a save
static CoopSaveTable T;
static uint32_t g32(const uint8_t *d, const CoopSaveFlag *f, uint32_t i) { uint32_t v; memcpy(&v, d + 16 + 8 * (size_t)(f->first + i), 4); return v; }
static void s32(uint8_t *d, const CoopSaveFlag *f, uint32_t i, uint32_t v) { memcpy(d + 16 + 8 * (size_t)(f->first + i), &v, 4); }
static const CoopSaveFlag *F(const char *name) {
    const CoopSaveFlag *f = coop_save_flag(&T.game, name);
    if (!f) printf("no flag %s\n", name), exit(2);
    return f;
}
static uint32_t get(const uint8_t *d, const char *name) { return g32(d, F(name), 0); }
static void put(uint8_t *d, const char *name, uint32_t v) { s32(d, F(name), 0, v); }
static uint32_t cget(const uint8_t *d, const char *name) { return g32(d, coop_save_flag(&T.caption, name), 0); }
static void cput(uint8_t *d, const char *name, uint32_t v) { s32(d, coop_save_flag(&T.caption, name), 0, v); }
static void put_str(uint8_t *d, const CoopSaveFlag *f, uint32_t elem, uint32_t words, const char *s) {
    char b[256] = {0};
    snprintf(b, sizeof b, "%s", s);
    for (uint32_t w = 0; w < words; w++) { uint32_t v; memcpy(&v, b + 4 * w, 4); s32(d, f, elem * words + w, v); }
}
static void item(const uint8_t *d, uint32_t i, char out[65]) {
    for (uint32_t w = 0; w < 16; w++) { uint32_t v = g32(d, F("PorchItem"), i * 16 + w); memcpy(out + 4 * w, &v, 4); }
    out[64] = 0;
}
static int find(const uint8_t *d, const char *name) {
    char s[65];
    for (uint32_t i = 0; i < 420; i++) { item(d, i, s); if (!*s) return -1; if (!strcmp(s, name)) return (int)i; }
    return -1;
}
static int count(const uint8_t *d) { char s[65]; int i = 0; for (; i < 420; i++) { item(d, (uint32_t)i, s); if (!*s) break; } return i; }
static void add(uint8_t *d, const char *name, uint32_t v) {
    uint32_t i = (uint32_t)count(d);
    if (i >= 420) return;
    put_str(d, F("PorchItem"), i, 16, name);
    s32(d, F("PorchItem_Value1"), i, v);
    s32(d, F("PorchItem_EquipFlag"), i, 0);
}
static void drop(uint8_t *d, const char *name) {  // (from a test's pouch: no extra data)
    int i = find(d, name);
    char s[65];
    if (i < 0) return;
    for (uint32_t k = (uint32_t)i; k < 420; k++) {
        if (k + 1 < 420) item(d, k + 1, s); else *s = 0;
        put_str(d, F("PorchItem"), k, 16, s);
        s32(d, F("PorchItem_Value1"), k, k + 1 < 420 ? g32(d, F("PorchItem_Value1"), k + 1) : 0);
        s32(d, F("PorchItem_EquipFlag"), k, k + 1 < 420 ? g32(d, F("PorchItem_EquipFlag"), k + 1) : 0);
    }
}
static bool same(const uint8_t *a, const uint8_t *b, const CoopSaveFlag *f) { return !memcmp(a + 12 + 8 * (size_t)f->first, b + 12 + 8 * (size_t)f->first, 8 * (size_t)f->count); }
static uint8_t *copyof(const uint8_t *d, size_t n) { uint8_t *r = malloc(n); memcpy(r, d, n); return r; }
static bool pouch_flag(const CoopSaveFlag *f) {
    static const char *const n[] = {"PorchItem", "PorchItem_Value1", "PorchItem_EquipFlag", "PorchSword_FlagSp", "PorchSword_ValueSp",
                                    "PorchBow_FlagSp", "PorchBow_ValueSp", "PorchShield_FlagSp", "PorchShield_ValueSp"};
    for (int i = 0; i < 9; i++) if (F(n[i]) == f) return true;
    return false;
}

static uint64_t rng = 88172645463325252ull;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 11); }

// A save with every number at random within its limits (strings and the pouch as they were)
static uint8_t *scramble(const uint8_t *d, size_t n, bool bools_too) {
    uint8_t *r = copyof(d, n);
    for (uint32_t i = 0; i < T.game.nflag; i++) {
        const CoopSaveFlag *f = &T.game.flag[i];
        if (pouch_flag(f)) continue;
        for (uint32_t k = 0; k < f->count; k++) {
            if (f->type == COOP_T_BOOL && bools_too) s32(r, f, k, rnd() & 1);
            if (f->type == COOP_T_S32) { int64_t lo = (int32_t)f->min, hi = (int32_t)f->max; s32(r, f, k, (uint32_t)(int32_t)(lo + (int64_t)(rnd() % (uint64_t)(hi - lo + 1)))); }
            if (f->type == COOP_T_F32) { float lo, hi, v; memcpy(&lo, &f->min, 4), memcpy(&hi, &f->max, 4); v = lo + (hi - lo) * 0.25f * (float)(rnd() & 3); uint32_t u; memcpy(&u, &v, 4); s32(r, f, k, u); }
        }
    }
    put(r, "CurrentHart", 4);  // (what leave corrects: a dead Link, more hearts than a world gives)
    put(r, "MaxHartValue", 4 * (3 + rnd() % 27));
    float st = 1000.0f + 200.0f * (float)(rnd() % 10);
    uint32_t u;
    memcpy(&u, &st, 4);
    put(r, "StaminaMax", u);
    return r;
}

// ------------------------------------------------------------------ one pair: join, then leave without playing
static void pair(const char *what, const uint8_t *h, const uint8_t *g, size_t n) {
    char why[256] = "", name[400];
    size_t jn = 0, ln = 0;
    CoopSaveInfo ji, li;
    uint8_t *j = coop_save_join(&T, h, n, g, n, &jn, &ji, why, sizeof why);
    snprintf(name, sizeof name, "%s: join (%s)", what, why);
    check(name, j && jn == n);
    if (!j) return;
    bool world = true, player = true, local = true, loan = true, reset = true;
    for (uint32_t i = 0; i < T.game.nflag; i++) {
        const CoopSaveFlag *f = &T.game.flag[i];
        switch (f->cls) {
        case COOP_CLS_WORLD: case COOP_CLS_SESSION: world &= same(j, h, f); break;
        case COOP_CLS_PLAYER: if (!pouch_flag(f)) player &= same(j, g, f); break;
        case COOP_CLS_LOCAL: case COOP_CLS_PICT: local &= same(j, g, f); break;
        case COOP_CLS_LOAN: loan &= g32(j, f, 0) == (g32(g, f, 0) | g32(h, f, 0)); break;
        default: for (uint32_t k = 0; k < f->count; k++) reset &= !g32(j, f, k);
        }
    }
    snprintf(name, sizeof name, "%s: the world is the host's", what), check(name, world && !ji.sanitized);
    snprintf(name, sizeof name, "%s: the Link is the guest's", what), check(name, player);
    snprintf(name, sizeof name, "%s: local and pictures are the guest's", what), check(name, local);
    snprintf(name, sizeof name, "%s: lent flags", what), check(name, loan);
    snprintf(name, sizeof name, "%s: reset flags", what), check(name, reset);
    uint8_t *l = coop_save_leave(&T, g, n, j, n, &ji, &ln, &li, why, sizeof why);
    snprintf(name, sizeof name, "%s: leave(guest, join(host, guest)) == guest (%s)", what, why);
    check(name, l && ln == n && !memcmp(l, g, n));
    free(l);
    free(j);
}

// ------------------------------------------------------------------ what the Link earns, and what it must not take home
static void played(const uint8_t *h0, const uint8_t *g0, size_t n) {
    char why[256] = "";
    size_t k;
    CoopSaveInfo ji, li;
    uint8_t *h = copyof(h0, n), *g = copyof(g0, n);
    // the host: past the Plateau, with quest items; the guest: without the glider and the runes, with a quest item
    const char *lent[] = {"IsGet_PlayerStole2", "IsGet_Obj_RemoteBomb", "IsGet_Obj_StopTimer"};
    for (int i = 0; i < 3; i++) put(h, lent[i], 1), put(g, lent[i], 0);
    drop(g, "PlayerStole2"), drop(h, "PlayerStole2"), add(h, "PlayerStole2", 1);
    drop(h, "Obj_Maracas"), drop(g, "Obj_Maracas"), add(h, "Obj_Maracas", 1);
    drop(g, "Obj_ProofBook"), add(g, "Obj_ProofBook", 1);
    drop(g, "Weapon_Sword_070"), drop(h, "Weapon_Sword_070");
    drop(g, "KeySmall"), drop(h, "KeySmall"), drop(g, "Obj_ProofKorok");
    put(h, "Clear_Dungeon000", 1), put(g, "Clear_Dungeon000", 0);
    put(h, "Horse_IsRide", 1);
    uint8_t *j = coop_save_join(&T, h, n, g, n, &k, &ji, why, sizeof why);
    CHECK(j != NULL);
    if (!j) return;
    CHECK(get(j, "Clear_Dungeon000") == 1 && get(j, "Horse_IsRide") == 0);
    CHECK(ji.nloan >= 3 && (ji.loan_items & 1));
    CHECK(find(j, "PlayerStole2") >= 0 && find(j, "Obj_Maracas") >= 0 && find(j, "Obj_ProofBook") < 0 && ji.world_items == 1);
    // it plays: rupees, an item, an orb, a heart, hands a quest item in, gets another, the Master Sword, a rune upgrade
    put(j, "CurrentRupee", 4321), put(j, "MaxHartValue", 400), put(j, "DungeonClearSealNum", 124), put(j, "CurrentHart", 0);
    add(j, "Item_Fruit_A", 7), add(j, "Obj_KorokNuts", 3), add(j, "Obj_Armor_115_Head", 1), add(j, "Weapon_Sword_070", 40);
    put(j, "IsGet_Weapon_Sword_070", 1), put(j, "IsGet_Obj_RemoteBombLv2", 1), put(j, "IsGet_Obj_Magnetglove", 1);
    put(j, "Clear_Dungeon001", 1), put(j, "MapTower_03", 1), put(j, "MasterSword_Add_Power", 30), put(j, "HiddenKorok_Number", 55);
    drop(j, "Obj_Maracas");
    uint8_t *l = coop_save_leave(&T, g, n, j, n, &ji, &k, &li, why, sizeof why);
    CHECK(l && coop_save_check(&T.game, l, k, why, sizeof why));
    if (!l) return;
    CHECK(get(l, "CurrentRupee") == 4321 && get(l, "MaxHartValue") == 120 && get(l, "CurrentHart") == 120 && get(l, "DungeonClearSealNum") == 124);
    CHECK(find(l, "Item_Fruit_A") >= 0 && find(l, "Obj_KorokNuts") >= 0);
    CHECK(find(l, "PlayerStole2") < 0 && find(l, "Obj_Maracas") < 0 && find(l, "Obj_Armor_115_Head") < 0 && find(l, "Weapon_Sword_070") < 0);
    CHECK(find(l, "Obj_ProofBook") >= 0 && li.kept_items == 1);
    CHECK(get(l, "IsGet_PlayerStole2") == 0 && get(l, "IsGet_Obj_RemoteBomb") == 0 && get(l, "IsGet_Obj_StopTimer") == 0);
    CHECK(get(l, "IsGet_Obj_RemoteBombLv2") == 1 && get(l, "IsGet_Weapon_Sword_070") == get(g, "IsGet_Weapon_Sword_070"));
    CHECK(get(l, "Clear_Dungeon001") == get(g, "Clear_Dungeon001") && get(l, "MapTower_03") == get(g, "MapTower_03"));
    CHECK(get(l, "HiddenKorok_Number") == get(g, "HiddenKorok_Number") && get(l, "MasterSword_Add_Power") == get(g, "MasterSword_Add_Power"));
    free(l);
    // the other way: a guest with the Master Sword and a quest item, which the session loses
    uint8_t *g2 = copyof(g, n), *j2;
    add(g2, "Weapon_Sword_070", 40);
    j2 = coop_save_join(&T, h, n, g2, n, &k, &ji, why, sizeof why);
    CHECK(j2 && find(j2, "Weapon_Sword_070") >= 0);
    if (j2) {
        drop(j2, "Weapon_Sword_070");
        put(j2, "CurrentRupee", 1);
        l = coop_save_leave(&T, g2, n, j2, n, &ji, &k, &li, why, sizeof why);
        CHECK(l && find(l, "Weapon_Sword_070") >= 0 && find(l, "Obj_ProofBook") >= 0 && get(l, "CurrentRupee") == 1);
        free(l);
    }
    // sword data moves with its sword when one before it goes
    uint8_t *g3 = copyof(g, n), *j3;
    j3 = coop_save_join(&T, h, n, g3, n, &k, &ji, why, sizeof why);
    if (j3) {
        uint32_t swords = 0;
        char s[65];
        for (int i = 0; i < count(j3); i++) { item(j3, (uint32_t)i, s); swords += !strncmp(s, "Weapon_", 7) && strncmp(s, "Weapon_Bow_", 11) && strncmp(s, "Weapon_Shield_", 14); }
        if (swords + 2 <= F("PorchSword_FlagSp")->count) {
            add(j3, "Weapon_Sword_070", 40), add(j3, "Weapon_Sword_001", 5);
            s32(j3, F("PorchSword_FlagSp"), swords, 1), s32(j3, F("PorchSword_FlagSp"), swords + 1, 2);
            s32(j3, F("PorchSword_ValueSp"), swords, 11), s32(j3, F("PorchSword_ValueSp"), swords + 1, 22);
            l = coop_save_leave(&T, g3, n, j3, n, &ji, &k, &li, why, sizeof why);
            CHECK(l && find(l, "Weapon_Sword_070") < 0 && find(l, "Weapon_Sword_001") >= 0 && g32(l, F("PorchSword_FlagSp"), swords) == 2 &&
                  g32(l, F("PorchSword_ValueSp"), swords) == 22 && g32(l, F("PorchSword_FlagSp"), swords + 1) == 0);
            free(l);
        }
    }
    free(h), free(g), free(g2), free(g3), free(j), free(j2), free(j3);
}

// ------------------------------------------------------------------ hostile inputs
static void hostile(const uint8_t *h0, const uint8_t *g, size_t n) {
    char why[256];
    size_t k;
    CoopSaveInfo ji, li;
    uint8_t *j, *h;
#define REFUSED(what, edit) do { h = copyof(h0, n); size_t m = n; edit; j = coop_save_join(&T, h, m, g, n, &k, &ji, why, sizeof why); \
        check("refused: " what, !j); free(j); free(h); } while (0)
    REFUSED("empty", m = 0);
    REFUSED("15 bytes", m = 15);
    REFUSED("truncated by a pair", m -= 8);
    REFUSED("truncated by a byte", m -= 1);
    REFUSED("another version", h[0] ^= 1);
    REFUSED("header word 2", h[4] = 0);
    REFUSED("header word 3", h[8] = 2);
    REFUSED("no terminator", h[n - 1] = 0);
    REFUSED("a flag's hash", h[12 + 8 * 1000] ^= 1);
    REFUSED("two flags swapped", uint8_t t8[8]; memcpy(t8, h + 12, 8); memcpy(h + 12, h + 20, 8); memcpy(h + 20, t8, 8));
    REFUSED("a trial's map", put_str(h, F("PlayerSavePosMapType"), 0, 8, "AocField"));
    REFUSED("a path as the map", put_str(h, F("PlayerSavePosMapName"), 0, 8, "../../x"));
    REFUSED("an unknown field map", put_str(h, F("PlayerSavePosMapName"), 0, 8, "Z-9"));
    REFUSED("a map without an end", for (uint32_t i = 0; i < 8; i++) s32(h, F("PlayerSavePosMapName"), i, 0x41414141));
    REFUSED("no map", put_str(h, F("PlayerSavePosMapName"), 0, 8, ""));
    REFUSED("a position that isn't one", put(h, "PlayerSavePos", 0x7fc00000));
    uint8_t *big = calloc(1, COOP_SAVE_MAX + 64);
    memcpy(big, h0, n);
    CHECK(!coop_save_join(&T, big, COOP_SAVE_MAX + 64, g, n, &k, &ji, why, sizeof why));
    CHECK(!coop_save_join(&T, NULL, 0, g, n, &k, &ji, why, sizeof why));
    CHECK(!coop_save_leave(&T, g, n, h0, n - 8, NULL, &k, &li, why, sizeof why));
    free(big);
    // values: NaN clock, a bool of 7, an out of range number, a text without an end: the guest's own instead
    h = copyof(h0, n);
    put(h, "WM_Time", 0x7fc00000), put(h, "MapTower_05", 7), put(h, "HiddenKorok_Number", 0x80000000u);
    for (uint32_t i = 0; i < F("MemoryPhotoSaveDistrictName")->count; i++) s32(h, F("MemoryPhotoSaveDistrictName"), i, 0x42424242);
    j = coop_save_join(&T, h, n, g, n, &k, &ji, why, sizeof why);
    CHECK(j && ji.sanitized == 4 && get(j, "WM_Time") == get(g, "WM_Time") && get(j, "MapTower_05") == get(g, "MapTower_05") &&
          get(j, "HiddenKorok_Number") == get(g, "HiddenKorok_Number") && same(j, g, F("MemoryPhotoSaveDistrictName")));
    free(j);
    // a pouch full of junk, or of quest items (a full pouch can't take them)
    for (uint32_t i = 0; i < 420 * 16; i++) s32(h, F("PorchItem"), i, 0xffffffffu);
    j = coop_save_join(&T, h, n, g, n, &k, &ji, why, sizeof why);
    CHECK(j != NULL);
    free(j);
    for (uint32_t i = 0; i < 420; i++) put_str(h, F("PorchItem"), i, 16, i & 1 ? "KeySmall" : "Obj_Maracas"), s32(h, F("PorchItem_Value1"), i, 0xffffffffu);
    j = coop_save_join(&T, h, n, g, n, &k, &ji, why, sizeof why);
    CHECK(j && ji.world_items == 2 && g32(j, F("PorchItem_Value1"), (uint32_t)find(j, "KeySmall")) == 1);
    free(j);
    uint8_t *full = copyof(g, n);
    while (count(full) < 420) add(full, "Item_Fruit_A", 1);
    j = coop_save_join(&T, h, n, full, n, &k, &ji, why, sizeof why);
    CHECK(j && count(j) == 420);
    uint8_t *l = j ? coop_save_leave(&T, full, n, j, n, &ji, &k, &li, why, sizeof why) : NULL;
    CHECK(l && !memcmp(l, full, n));
    free(l), free(j), free(full), free(h);
    // random damage, anywhere and in the values only: never a crash, and what comes out is always a save
    int rounds = getenv("FUZZ") ? atoi(getenv("FUZZ")) : 300, joined = 0;
    for (int r = 0; r < rounds; r++) {
        h = copyof(h0, n);
        for (uint32_t c = 1 + rnd() % 2000; c--;) {
            size_t at = rnd() % ((n - 16) / 8);
            h[r % 10 ? 16 + at * 8 + rnd() % 4 : 12 + at * 8 + rnd() % 8] = (uint8_t)rnd();
        }
        if (r % 3) for (uint32_t c = rnd() % 40; c--;) s32(h, F("PorchItem"), rnd() % 6720, rnd());
        j = coop_save_join(&T, h, n, g, n, &k, &ji, why, sizeof why);
        if (j) {
            joined++;
            bool ok = coop_save_check(&T.game, j, k, why, sizeof why);
            l = coop_save_leave(&T, g, n, j, n, &ji, &k, &li, why, sizeof why);
            ok &= l && !memcmp(l, g, n);
            if (!ok) check("fuzz: join of a damaged host, then leave", false);
            free(l);
            // and a damaged session
            l = coop_save_leave(&T, g, n, h, n, &ji, &k, &li, why, sizeof why);
            if (l && !coop_save_check(&T.game, l, k, why, sizeof why)) check("fuzz: leave of a damaged session", false);
            free(l);
        }
        free(j), free(h);
    }
    printf("  fuzz: %d rounds, %d joined (the rest refused)\n", rounds, joined);
}

// ------------------------------------------------------------------ folders
static void mk(const char *p) { mkdir(p, 0755); }
static void slot_files(const char *root, int i, const uint8_t *g, size_t ng, const uint8_t *c, size_t nc) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%d", root, i), mk(p);
    snprintf(p, sizeof p, "%s/%d/game_data.sav", root, i), spit(p, g, ng);
    snprintf(p, sizeof p, "%s/%d/caption.sav", root, i), spit(p, c, nc);
    snprintf(p, sizeof p, "%s/%d/caption.jpg", root, i), spit(p, "jpgjpg", 6);
}
static uint64_t ctime64(const uint8_t *c) { return (uint64_t)cget(c, "LastSaveTime_Upper") << 32 | cget(c, "LastSaveTime_Lower"); }
static bool reads(const char *path, const void *d, size_t n) {
    size_t m;
    uint8_t *f = slurp(path, &m);
    bool ok = f && m == n && !memcmp(f, d, n);
    free(f);
    return ok;
}

static void folders(const char *out, const uint8_t *h, const uint8_t *hc, const uint8_t *g, const uint8_t *gc, size_t n, size_t nc, const uint8_t *opt, size_t nopt) {
    char root[900], ses[900], p[1400], why[256] = "", cmd[2000];
    CoopSaveInfo in;
    size_t m;
    snprintf(cmd, sizeof cmd, "rm -rf '%s/folders'*; mkdir -p '%s/folders/save/save_0'", out, out);
    if (system(cmd)) exit(2);
    snprintf(root, sizeof root, "%s/folders/save/save_0", out);
    snprintf(ses, sizeof ses, "%s/folders/coop_session", out);
    uint8_t *cap = copyof(gc, nc);
    cput(cap, "LastSaveTime_Upper", 0), cput(cap, "IsSaveByAuto", 1), cput(cap, "AoC_HardMode_Enabled", 0), cput(cap, "IsLogicalDelete", 0);
    for (int i = 0; i < 3; i++) {  // slots 0 (auto, newest), 1 (manual), 2 (auto, oldest)
        cput(cap, "LastSaveTime_Lower", i == 0 ? 3000 : i == 1 ? 2000 : 1000), cput(cap, "IsSaveByAuto", i != 1);
        slot_files(root, i, g, n, cap, nc);
    }
    snprintf(p, sizeof p, "%s/option.sav", root), spit(p, opt, nopt);
    snprintf(p, sizeof p, "%s/tracker", root), mk(p);
    snprintf(p, sizeof p, "%s/tracker/trackblock00.sav", root), spit(p, "track", 5);
    snprintf(p, sizeof p, "%s/pict_book", root), mk(p);
    snprintf(p, sizeof p, "%s/pict_book/Animal_Bear_A.jpg", root), spit(p, "bear", 4);
    snprintf(p, sizeof p, "%s/link", root);
    if (symlink("/etc/passwd", p)) exit(2);
    CHECK(coop_save_newest_slot(&T, root, -1) == 0 && coop_save_newest_slot(&T, root, 1) == -1);
    uint8_t *hcap = copyof(hc, nc);
    cput(hcap, "AoC_HardMode_Enabled", 0);
    CoopSaveHost host = {h, hcap, n, nc};
    CHECK(!coop_save_session_prepare(&T, root, -1, &host, root, 5000, &in, why, sizeof why));  // overlapping folders
    CHECK(!coop_save_session_prepare(&T, root, 5, &host, ses, 5000, &in, why, sizeof why));    // no such slot
    CoopSaveHost bad = {h, hcap, n, nc - 8};
    CHECK(!coop_save_session_prepare(&T, root, -1, &bad, ses, 5000, &in, why, sizeof why));
    bad = (CoopSaveHost){h, hcap, n - 8, nc};
    CHECK(!coop_save_session_prepare(&T, root, -1, &bad, ses, 5000, &in, why, sizeof why));
    CHECK(!coop_save_session_pending(ses) && access(ses, F_OK));
    CHECK(!coop_save_session_leave(&T, root, ses, 6000, &in, why, sizeof why));  // nothing to leave
    bool ok = coop_save_session_prepare(&T, root, -1, &host, ses, 5000, &in, why, sizeof why);
    check(why[0] && !ok ? why : "prepare", ok);
    CHECK(in.slot == 0 && !in.host_hard && coop_save_session_pending(ses));
    char sroot[1000];
    snprintf(sroot, sizeof sroot, "%s/save_0", ses);
    CHECK(coop_save_newest_slot(&T, sroot, -1) == 0);
    for (int i = 1; i < 8; i++) { snprintf(p, sizeof p, "%s/%d", sroot, i); CHECK(access(p, F_OK)); }
    snprintf(p, sizeof p, "%s/tracker/trackblock00.sav", sroot), CHECK(reads(p, "track", 5));
    snprintf(p, sizeof p, "%s/pict_book/Animal_Bear_A.jpg", sroot), CHECK(reads(p, "bear", 4));
    snprintf(p, sizeof p, "%s/link", sroot), CHECK(access(p, F_OK));  // (links aren't copied)
    snprintf(p, sizeof p, "%s/0/caption.sav", sroot);
    uint8_t *sc = slurp(p, &m);
    CHECK(sc && coop_save_check(&T.caption, sc, m, why, sizeof why) && ctime64(sc) == 5000 && cget(sc, "IsSaveByAuto") == 1);
    // left without playing: no slot written, the session is over
    ok = coop_save_session_leave(&T, root, ses, 6000, &in, why, sizeof why);
    check("leave without playing", ok && !in.written && in.slot == -1 && !coop_save_session_pending(ses) && access(ses, F_OK));
    snprintf(p, sizeof p, "%s/3", root), CHECK(access(p, F_OK));
    // a session played: the game saved in slot 2 of it, a compendium picture was taken, another has no file
    CHECK(coop_save_session_prepare(&T, root, -1, &host, ses, 7000, &in, why, sizeof why));
    snprintf(p, sizeof p, "%s/0/game_data.sav", sroot);
    uint8_t *sg = slurp(p, &m);
    CHECK(sg && m == n);
    put(sg, "CurrentRupee", 777), put(sg, "PictureBookSize_Animal_Bear_B", 3), put(sg, "PictureBookSize_Animal_Fox_A", 3);
    uint8_t *gz = copyof(g, n);
    put(gz, "PictureBookSize_Animal_Bear_B", 0), put(gz, "PictureBookSize_Animal_Fox_A", 0);
    cput(sc, "LastSaveTime_Lower", 7500);
    slot_files(sroot, 2, sg, n, sc, nc);
    put(sg, "CurrentRupee", 778), put_str(sg, F("PlayerSavePosMapType"), 0, 8, "AocField");  // a later one in a trial: not used
    cput(sc, "LastSaveTime_Lower", 7600);
    slot_files(sroot, 3, sg, n, sc, nc);
    snprintf(p, sizeof p, "%s/4", sroot), mk(p);  // (damaged slots: skipped)
    snprintf(p, sizeof p, "%s/4/game_data.sav", sroot), spit(p, "x", 1);
    snprintf(p, sizeof p, "%s/pict_book/Animal_Bear_B.jpg", sroot), spit(p, "pic", 3);
    snprintf(p, sizeof p, "%s/pict_book/Nothing.jpg", sroot), spit(p, "pic", 3);
    snprintf(p, sizeof p, "%s/coop/guest/game_data.sav", ses), spit(p, gz, n);
    ok = coop_save_session_leave(&T, root, ses, 8000, &in, why, sizeof why);
    check(why[0] && !ok ? why : "leave", ok && in.written && in.slot == 3 && !in.backup[0]);
    snprintf(p, sizeof p, "%s/3/game_data.sav", root);
    uint8_t *r = slurp(p, &m);
    CHECK(r && coop_save_check(&T.game, r, m, why, sizeof why) && get(r, "CurrentRupee") == 777 && get(r, "MapTower_03") == get(g, "MapTower_03"));
    CHECK(r && get(r, "PictureBookSize_Animal_Bear_B") == 3 && get(r, "PictureBookSize_Animal_Fox_A") == 0);
    free(r);
    snprintf(p, sizeof p, "%s/pict_book/Animal_Bear_B.jpg", root), CHECK(reads(p, "pic", 3));
    snprintf(p, sizeof p, "%s/pict_book/Nothing.jpg", root), CHECK(access(p, F_OK));
    CHECK(coop_save_newest_slot(&T, root, 0) == 3);  // what Continue offers
    for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, "%s/%d/game_data.sav", root, i); CHECK(reads(p, g, n)); }
    snprintf(p, sizeof p, "%s/option.sav", root), CHECK(reads(p, opt, nopt));
    // full: 5 autosaves: the oldest goes to the backup; the clock behind the newest save
    cput(cap, "IsSaveByAuto", 1), cput(cap, "LastSaveTime_Lower", 9000);
    slot_files(root, 4, g, n, cap, nc);
    cput(cap, "LastSaveTime_Lower", 9100);
    slot_files(root, 5, g, n, cap, nc);
    CHECK(coop_save_session_prepare(&T, root, 0, &host, ses, 9200, &in, why, sizeof why));
    CHECK(coop_save_session_prepare(&T, root, 0, &host, ses, 9200, &in, why, sizeof why));  // (the unfinished one is kept)
    snprintf(p, sizeof p, "%s.before", ses), CHECK(!access(p, F_OK));
    snprintf(p, sizeof p, "%s/0/game_data.sav", sroot);
    free(sg), sg = slurp(p, &m);
    put(sg, "CurrentRupee", 5), spit(p, sg, n);
    ok = coop_save_session_leave(&T, root, ses, 100, &in, why, sizeof why);
    check(why[0] && !ok ? why : "leave over the oldest autosave", ok && in.slot == 2 && in.backup[0]);
    snprintf(p, sizeof p, "%s/game_data.sav", in.backup), CHECK(reads(p, g, n));
    snprintf(p, sizeof p, "%s/1/game_data.sav", root), CHECK(reads(p, g, n));  // (the manual save: never)
    CHECK(coop_save_newest_slot(&T, root, 0) == 2);
    snprintf(p, sizeof p, "%s/2/caption.sav", root);
    uint8_t *c2 = slurp(p, &m);
    CHECK(c2 && ctime64(c2) == 9101);
    free(c2);
    // a Master Mode host: its slots, the mode Continue offers, the Hero's Path from the start
    cput(hcap, "AoC_HardMode_Enabled", 1);
    CHECK(coop_save_session_prepare(&T, root, 0, &host, ses, 9500, &in, why, sizeof why) && in.slot == 6 && in.host_hard);
    CHECK(coop_save_newest_slot(&T, sroot, 1) == 6 && coop_save_newest_slot(&T, sroot, 0) == -1);
    snprintf(p, sizeof p, "%s/option.sav", sroot);
    uint8_t *o = slurp(p, &m);
    bool hardset = false;
    uint32_t crc = botw_name_hash("IsLastPlayHardMode"), v;
    for (size_t at = 12; o && at + 12 <= m; at += 8) if (memcpy(&v, o + at, 4), v == crc) hardset = o[at + 4] == 1;
    CHECK(hardset);
    free(o);
    // session.txt damaged: refused, nothing lost
    snprintf(p, sizeof p, "%s/coop/session.txt", ses), spit(p, "junk", 4);
    CHECK(!coop_save_session_leave(&T, root, ses, 9600, &in, why, sizeof why));
    free(sg), free(sc), free(gz), free(cap), free(hcap);
}

// ------------------------------------------------------------------ the table
static uint32_t g_count[2][COOP_CLS_COUNT];
static void on_name(void *ud, bool caption, const char *name, CoopSaveClass cls) {
    (void)ud;
    g_count[caption][cls]++;
    if (getenv("LIST") && (CoopSaveClass)atoi(getenv("LIST")) == cls && !caption) printf("%s\n", name);
}

int main(int argc, char **argv) {
    char why[256] = "", p[1200];
    if (argc < 4) return printf("usage: %s <romfs root> <out dir> <save_0 folder>...\n", argv[0]), 2;
    bool ok = coop_save_table_build(rom_read, argv[1], &T, on_name, NULL, why, sizeof why);
    printf("table: %s %s\n", ok ? "ok" : "FAILED", why);
    if (!ok) return 1;
    static const char *const cls[] = {"WORLD", "SESSION", "PLAYER", "LOCAL", "LOAN", "PICT", "RESET"};
    printf("game_data.sav: %u groups, %u pairs, %u bytes; caption.sav: %u groups, %u pairs\n", T.game.nflag, T.game.npair, 16 + 8 * T.game.npair, T.caption.nflag, T.caption.npair);
    for (int i = 0; i < COOP_CLS_COUNT; i++) {
        uint32_t pairs = 0;
        for (uint32_t k = 0; k < T.game.nflag; k++) if (T.game.flag[k].cls == i) pairs += T.game.flag[k].count;
        printf("  %-8s %6u groups %7u pairs   caption %u\n", cls[i], g_count[0][i], pairs, g_count[1][i]);
    }
    // the cache: the same table back; a damaged or foreign one refused
    mkdir(argv[2], 0755);
    snprintf(p, sizeof p, "%s/coop_save_table.bin", argv[2]);
    CoopSaveTable t2;
    CHECK(coop_save_table_store(p, &T) && coop_save_table_load(p, &t2));
    CHECK(t2.game.nflag == T.game.nflag && t2.game.npair == T.game.npair && !memcmp(t2.game.flag, T.game.flag, T.game.nflag * sizeof(CoopSaveFlag)) &&
          t2.caption.npair == T.caption.npair && !memcmp(t2.caption.flag, T.caption.flag, T.caption.nflag * sizeof(CoopSaveFlag)));
    coop_save_table_free(&t2);
    size_t n;
    uint8_t *c = slurp(p, &n);
    for (int i = 0; i < 400; i++) {
        uint8_t *b = copyof(c, n);
        b[i < 100 ? (size_t)rnd() % 24 : rnd() % n] ^= (uint8_t)(1 + rnd() % 255);
        spit(p, b, i % 4 ? n : rnd() % n);
        if (coop_save_table_load(p, &t2)) check("a damaged table is refused", false), coop_save_table_free(&t2);
        free(b);
    }
    free(c);
    CHECK(coop_save_table_get(p, rom_read, argv[1], &t2, why, sizeof why) && t2.game.npair == T.game.npair);
    coop_save_table_free(&t2);

    // the saves
    enum { MAXS = 16 };
    uint8_t *sv[MAXS], *cp[MAXS], *opt = NULL;
    size_t nopt = 0, ncap = 0, size = 16 + 8 * (size_t)T.game.npair;
    int ns = 0, other = 0;
    for (int a = 3; a < argc; a++) {
        for (int s = 0; s < 8; s++) {
            size_t m, mc;
            snprintf(p, sizeof p, "%s/%d/game_data.sav", argv[a], s);
            uint8_t *d = slurp(p, &m);
            if (!d) continue;
            snprintf(p, sizeof p, "%s/%d/caption.sav", argv[a], s);
            uint8_t *k = slurp(p, &mc);
            if (m >= 4 && (d[0] | d[1] << 8) == (int)COOP_SAVE_VERSION && k) {
                ok = coop_save_check(&T.game, d, m, why, sizeof why) && coop_save_check(&T.caption, k, mc, why, sizeof why);
                check(ok ? "a real save" : why, ok);
                if (ok && ns < MAXS) { sv[ns] = d, cp[ns++] = k, ncap = mc; continue; }
            } else {
                other++;
                if (coop_save_check(&T.game, d, m, why, sizeof why)) check("a save of another version is refused", false);
            }
            free(d), free(k);
        }
        snprintf(p, sizeof p, "%s/option.sav", argv[a]);
        if (!opt) opt = slurp(p, &nopt);
    }
    printf("saves: %d of this version, %d of others\n", ns, other);
    if (ns < 2 || !opt) return printf("needs two saves and an option.sav\n"), 1;
    for (int i = 0; i < ns; i++)
        for (int k = 0; k < ns; k++) pair("real saves", sv[i], sv[k], size);
    for (int i = 0; i < 12; i++) {
        uint8_t *h = scramble(sv[rnd() % (unsigned)ns], size, true), *g = scramble(sv[rnd() % (unsigned)ns], size, true);
        if (i & 1) add(h, "Obj_Maracas", 1), add(h, "KeySmall", 2), add(g, "Obj_ProofKorok", 1), add(g, "Item_Fruit_B", 4), add(g, "KeySmall", 1);
        if (i & 2) add(g, "Weapon_Sword_070", 40), add(h, "PlayerStole2", 1);
        pair("scrambled saves", h, g, size);
        played(h, g, size);
        free(h), free(g);
    }
    for (int i = 0; i < ns; i++) played(sv[i], sv[ns - 1 - i], size);
    hostile(sv[0], sv[ns - 1], size);
    folders(argv[2], sv[0], cp[0], sv[ns - 1], cp[ns - 1], size, ncap, opt, nopt);
    for (int i = 0; i < ns; i++) free(sv[i]), free(cp[i]);
    free(opt);
    coop_save_table_free(&T);
    printf("%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
