// Co-op saves: see coop_save.h. Little-endian only (the app is arm64, the tests x86-64), as the files are.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "coop_save.h"

#include "botw_formats.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SLOTS 8
#define NORMAL_SLOTS 6        // 0-5 normal (the game keeps 5 autosaves and 1 manual save), 6-7 Master Mode
#define CAPTION_MAX (64u << 10)
#define TABLE_FLAGS_MAX 200000u

static bool fail(char *why, size_t n, const char *fmt, ...) {
    if (why && n) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, n, fmt, ap);
        va_end(ap);
    }
    return false;
}

// ------------------------------------------------------------------ the classes
// First match wins; "x*" a prefix, "*x" a suffix, else the whole name; no match: WORLD (the safe side: the flag stays with
// the save it came from, and the session follows the host).
typedef struct { const char *pat; CoopSaveClass cls; } Rule;
#define W COOP_CLS_WORLD
#define S COOP_CLS_SESSION
#define P COOP_CLS_PLAYER
#define L COOP_CLS_LOCAL
static const Rule RULES[] = {
    // placed things and the story: never anything else, whatever their names end with
    {"MainField_*", W}, {"MainFieldDungeon_*", W}, {"CDungeon_*", W}, {"AocField_*", W}, {"Location_*", W}, {"IsPlayed_*", W},
    // where and when
    {"PlayerSavePos*", S}, {"PlayerUpdateOnlyBottomComebackPos", S}, {"WM_*", S}, {"climate*", S}, {"ShootingStarPosition", S},
    {"SleepingBed", S}, {"AlwaysSleepingBed", S}, {"Horse_Pos", S}, {"Horse_RotY", S}, {"Horse_IsInHyruleCastleArea", S},
    {"Last_Ridden_Horse_Pos", S}, {"Last_Ridden_Horse_RotY", S}, {"MapApp_PointGuidePoint", S},
    {"QuestIndexSetPointGuide", S},  // (an index into the quests that are open: the host's)
    {"GodBless_*", S},               // (last use as a day and a time: only means something with the same WM_ clock)
    {"*_Appearance_Today", S}, {"CaptionPictSize", S},
    {"Horse_IsRide", COOP_CLS_RESET},  // (the host may ride: the guest's Link has no horse there)
    {"InSnatchArea", COOP_CLS_RESET},
    // lent by the host to a Link who hasn't them: the host's world gives them only once (the Plateau), and without them
    // its later places are dead ends
    {"IsGet_PlayerStole2", COOP_CLS_LOAN}, {"IsGet_Obj_RemoteBomb", COOP_CLS_LOAN}, {"IsGet_Obj_RemoteBombBall", COOP_CLS_LOAN},
    {"IsGet_Obj_RemoteBombCube", COOP_CLS_LOAN}, {"IsGet_Obj_Magnetglove", COOP_CLS_LOAN}, {"IsGet_Obj_StopTimer", COOP_CLS_LOAN},
    {"IsGet_Obj_IceMaker", COOP_CLS_LOAN}, {"IsGet_Obj_Camera", COOP_CLS_LOAN}, {"IsGet_Obj_SheikSensor", COOP_CLS_LOAN},
    {"IsStart_Obj_SheikSensor", COOP_CLS_LOAN}, {"IsGet_Obj_PictureBook", COOP_CLS_LOAN}, {"IsGet_Obj_Album", COOP_CLS_LOAN},
    {"IsGet_Obj_DRStone_Get", COOP_CLS_LOAN},
    // knowing an item that is the world's goes with the item (world_item)
    {"IsGet_MemoryPhoto_*", W}, {"IsGet_App_*", W}, {"IsGet_Obj_RemainInsideMap", W}, {"IsGet_KeySmall", W},
    {"IsGet_Obj_Maracas", W}, {"IsGet_Obj_DLC_HeroSeal_*", W}, {"IsGet_Obj_Armor_115_Head", W}, {"IsGet_Obj_Proof*", W},
    {"IsGet_PlayerStole2_Vagrant", W}, {"IsGet_Get_*", W}, {"IsGet_Weapon_Sword_502", W}, {"IsGet_Weapon_Sword_503", W},
    {"IsGet_Weapon_Sword_070", L}, {"IsGet_Weapon_Bow_071", L},
    {"IsGet_*", P},
    // the Link
    {"PorchItem*", P}, {"PorchSword_*", P}, {"PorchBow_*", P}, {"PorchShield_*", P}, {"PorchTime_*", P}, {"EquipTime_*", P},
    {"WeaponPorchStockNum", P}, {"BowPorchStockNum", P}, {"ShieldPorchStockNum", P}, {"IsTempAddBowPouch", P}, {"SortType*", P},
    {"IsOpenItemCategory", P}, {"CookEffect*", P}, {"CookMaterialName*", P}, {"StaminaRecover", P}, {"Item_*", P},
    {"CurrentHart", P}, {"MaxHartValue", P}, {"FreezeHartValue", P}, {"BreakHartValue", P}, {"StaminaMax", P},
    {"StaminaCurrentMax", P}, {"CurrentRupee", P}, {"CurrentMamo", P}, {"DungeonClearSealNum", P}, {"NpcDemonStatue_UtuwaSum", P},
    {"PlayerName", P}, {"PlayerEquipItemType", P}, {"PlayerWeaponFirstGet", P}, {"PlayerCold*", P}, {"PlayerHot*", P},
    {"PlayerStamina*", P}, {"SetItemCurrentNo", P}, {"PlayReport_*", P}, {"MasterSwordRecoverTime", P},
    {"*SupportReuseTimeInField", P}, {"*SupportReuseTimeInCastle", P}, {"*SupportUseNum", P}, {"FairyRevivalNum", P},
    {"Motorcycle_Energy", P}, {"WarpDLC_*", P}, {"Enable_Surfing", P},
    {"IsRegisteredPictureBook_*", P}, {"IsNewPictureBook_*", P}, {"PictureBookSize_*", COOP_CLS_PICT},
    {"Horse_*", P}, {"DeadHorse_*", P}, {"Last_Ridden_Horse_*", P}, {"WolfLink_*", P}, {"Amiibo*", P},
    {"EquipStand*", P},  // (the house's weapon mounts hold the Link's own weapons: WORLD would lose or double them)
    {"Guide_Scope", W},  // (a tutorial flag the opening quests wait for)
    {"Guide_*", P}, {"GuideP_*", P}, {"GuideS_*", P}, {"GuideSPlus_*", P}, {"IsHelp_*", P}, {"FirstTips", P},
    {"MapApp_MapIcon*", P},
    // tied to this phone, its files beside the slots, or the guest's own world
    {"App_SeakSensor_SlotIdx", L}, {"SeakSensorPicture*", L}, {"IsEnable_SeakSensor_Slot*", L}, {"ActorName_SeakSensor_*", L},
    {"IsEnable_SeakSensor_Daichi", P}, {"App_*", P},
    {"Album*", L},       // (album/pict_NNN.jpg is one pool for all the slots, which a session with one slot can't see)
    {"PosTrack*", L}, {"AoCVer*", L}, {"LatestAoCVer*", L}, {"Porter*", L}, {"JoyCon*", L},
    {"MasterSword_Add_*", L}, {"Open_MasterSword_FullPower", L},  // (the trials are a world's own: up to 30 in the flag's limits)
    {"DRC_AppBatteryValue", L}, {"PortableUnit_PowerOn", L}, {"Radio_PowerOnOff", L}, {"DebugMoveDistance", L},
};
#undef W
#undef S
#undef P
#undef L

CoopSaveClass coop_save_classify(const char *name) {
    size_t n = strlen(name);
    for (size_t i = 0; i < sizeof RULES / sizeof *RULES; i++) {
        const char *p = RULES[i].pat;
        size_t k = strlen(p);
        bool hit = p[k - 1] == '*' ? n >= k - 1 && !strncmp(name, p, k - 1)
                 : *p == '*' ? n >= k - 1 && !strcmp(name + n - (k - 1), p + 1) : !strcmp(name, p);
        if (hit) return RULES[i].cls;
    }
    return COOP_CLS_WORLD;
}

// Key items that are steps of a world's quests (or its trophies): in a session they are the host's, at home the guest's
static bool world_item(const char *s) {
    static const char *const names[] = {"KeySmall", "Obj_Maracas", "Obj_Armor_115_Head", "PlayerStole2_Vagrant", "Obj_ProofBook",
        "Obj_ProofGiantKiller", "Obj_ProofGolemKiller", "Obj_ProofSandwormKiller", "Obj_ProofKorok", "Get_TwnObj_DLC_MemorialPicture_A_01",
        "Obj_DLC_HeroSeal_Gerudo", "Obj_DLC_HeroSeal_Goron", "Obj_DLC_HeroSeal_Rito", "Obj_DLC_HeroSeal_Zora"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(s, names[i])) return true;
    return false;
}
// Weapons there is one of, whose getting is a quest step: the guest goes home with as many as it came with
static const char *const UNIQUE[] = {"Weapon_Sword_070", "Weapon_Sword_502", "Weapon_Sword_503", "Weapon_Bow_071"};
static const char *const LENT[] = {"PlayerStole2", "Obj_DRStone_Get"};  // (bit i of loan_items)

static uint32_t rules_version(void) {  // any change of the rules makes another table
    uint32_t h = 0x43530001u + (uint32_t)sizeof(CoopSaveFlag);
    for (size_t i = 0; i < sizeof RULES / sizeof *RULES; i++)
        h = (h << 5 | h >> 27) ^ botw_name_hash(RULES[i].pat) ^ (uint32_t)RULES[i].cls * 0x9e3779b1u;
    return h;
}

// ------------------------------------------------------------------ the table
static const uint32_t TYPE_WORDS[] = {1, 1, 1, 8, 16, 64, 2, 3, 4};  // pairs of one element, by CoopSaveType

static int cmp_flag(const void *a, const void *b) {
    uint32_t x = ((const CoopSaveFlag *)a)->crc, y = ((const CoopSaveFlag *)b)->crc;
    return x < y ? -1 : x > y;
}
static CoopSaveFlag *find_crc(const CoopSaveFormat *f, uint32_t crc) {
    CoopSaveFlag k = {.crc = crc};
    return f->nflag ? bsearch(&k, f->flag, f->nflag, sizeof k, cmp_flag) : NULL;
}
const CoopSaveFlag *coop_save_flag(const CoopSaveFormat *f, const char *name) { return find_crc(f, botw_name_hash(name)); }

void coop_save_table_free(CoopSaveTable *t) {
    free(t->game.flag);
    free(t->caption.flag);
    memset(t, 0, sizeof *t);
}

static bool add_flag(CoopSaveFormat *f, uint32_t *cap, const char *name) {
    if (f->nflag == *cap) {
        uint32_t c = *cap ? *cap * 2 : 1024;
        CoopSaveFlag *p = c <= TABLE_FLAGS_MAX ? realloc(f->flag, c * sizeof *p) : NULL;
        if (!p) return false;
        f->flag = p, *cap = c;
    }
    f->flag[f->nflag++] = (CoopSaveFlag){.crc = botw_name_hash(name), .cls = (uint8_t)coop_save_classify(name), .count = 0};
    return true;
}

static bool as_u32(const BymlNode *n, uint32_t *v) {  // raw bits of an int / float / bool node
    if (!n) return false;
    switch (n->type) {
    case BYML_INT: *v = (uint32_t)n->v.i; return true;
    case BYML_UINT: *v = n->v.u; return true;
    case BYML_FLOAT: memcpy(v, &n->v.f, 4); return true;
    case BYML_BOOL: *v = n->v.b; return true;
    default: return false;
    }
}

// bgdata: {"<type>[_array]_data": [{DataName, HashValue, InitValue, MinValue, MaxValue, ...}]}
static void take_types(CoopSaveTable *t, BymlNode *root) {
    static const struct { const char *key; CoopSaveType type; } types[] = {
        {"bool", COOP_T_BOOL}, {"s32", COOP_T_S32}, {"f32", COOP_T_F32}, {"string", COOP_T_STR32}, {"string64", COOP_T_STR64},
        {"string256", COOP_T_STR256}, {"vector2f", COOP_T_VEC2}, {"vector3f", COOP_T_VEC3}, {"vector4f", COOP_T_VEC4}};
    if (root->type != BYML_HASH) return;
    for (int h = 0; h < root->v.hash.n; h++) {
        const char *key = root->v.hash.items[h].key;
        BymlNode *list = &root->v.hash.items[h].val;
        if (list->type != BYML_ARRAY) continue;
        for (size_t k = 0; k < sizeof types / sizeof *types; k++) {
            size_t n = strlen(types[k].key);
            if (strncmp(key, types[k].key, n)) continue;
            bool array = !strcmp(key + n, "_array_data");
            if (!array && strcmp(key + n, "_data")) continue;
            for (int i = 0; i < list->v.arr.n; i++) {
                BymlNode *e = &list->v.arr.items[i], *name = byml_hash_get(e, "DataName"), *init = byml_hash_get(e, "InitValue");
                if (!name || name->type != BYML_STRING) continue;
                uint32_t crc = botw_name_hash(name->v.str), elems = 1;
                if (array) {
                    BymlNode *v = init ? byml_hash_get(byml_arr_at(init, 0), "Values") : NULL;
                    elems = v && v->type == BYML_ARRAY ? (uint32_t)v->v.arr.n : 0;
                }
                for (int c = 0; c < 2; c++) {
                    CoopSaveFlag *f = find_crc(c ? &t->caption : &t->game, crc);
                    if (!f || f->count) continue;
                    f->type = (uint8_t)types[k].type;
                    f->count = elems <= 65536 ? elems * TYPE_WORDS[types[k].type] : 0;
                    if (types[k].type == COOP_T_BOOL) f->max = 1;
                    else if (types[k].type <= COOP_T_F32 && (!as_u32(byml_hash_get(e, "MinValue"), &f->min) ||
                                                             !as_u32(byml_hash_get(e, "MaxValue"), &f->max))) f->count = 0;
                }
            }
        }
    }
}

static bool lay_out(CoopSaveFormat *f, char *why, size_t nwhy) {
    f->npair = 0;
    for (uint32_t i = 0; i < f->nflag; i++) {
        if (i && f->flag[i].crc == f->flag[i - 1].crc) return fail(why, nwhy, "two saved flags of one hash (%08x)", f->flag[i].crc);
        if (!f->flag[i].count) return fail(why, nwhy, "a saved flag without a definition (%08x)", f->flag[i].crc);
        f->flag[i].first = f->npair;
        f->npair += f->flag[i].count;
        if (f->npair > COOP_SAVE_MAX / 8) return fail(why, nwhy, "too many saved flags");
    }
    return f->nflag || fail(why, nwhy, "no saved flags");
}

bool coop_save_table_build(CoopRomRead read, void *ud, CoopSaveTable *t,
                           void (*names)(void *ud, bool caption, const char *name, CoopSaveClass cls), void *names_ud,
                           char *why, size_t nwhy) {
    memset(t, 0, sizeof *t);
    size_t nboot = 0, ngd = 0, nsv = 0;
    uint32_t cap[2] = {0, 0};
    uint8_t *boot = read(ud, "Pack/Bootup.pack", &nboot), *gd = NULL, *sv = NULL;
    SarcArchive ab = {0}, ag = {0}, as = {0};
    bool ok = false;
    if (!boot || !sarc_read(boot, nboot, false, &ab)) { fail(why, nwhy, "no Pack/Bootup.pack"); goto out; }
    SarcFile *fg = sarc_find(&ab, "GameData/gamedata.ssarc"), *fs = sarc_find(&ab, "GameData/savedataformat.ssarc");
    if (fg) gd = yaz0_decompress(fg->data, fg->size, &ngd);
    if (fs) sv = yaz0_decompress(fs->data, fs->size, &nsv);
    if (!gd || !sv || !sarc_read(gd, ngd, false, &ag) || !sarc_read(sv, nsv, false, &as)) { fail(why, nwhy, "no GameData in Bootup.pack"); goto out; }
    // which flags game_data.sav and caption.sav hold
    for (int i = 0; i < as.count; i++) {
        Byml b;
        if (!byml_read(as.files[i].data, as.files[i].size, &b)) { fail(why, nwhy, "%s isn't BYML", as.files[i].name); goto out; }
        BymlNode *list = byml_hash_get(&b.root, "file_list"), *head = list ? byml_arr_at(list, 0) : NULL, *flags = list ? byml_arr_at(list, 1) : NULL;
        BymlNode *file = head ? byml_hash_get(head, "file_name") : NULL;
        bool good = file && file->type == BYML_STRING && flags && flags->type == BYML_ARRAY;
        bool caption = good && !strcmp(file->v.str, "caption.sav"), game = good && !strcmp(file->v.str, "game_data.sav");
        for (int k = 0; good && (caption || game) && k < flags->v.arr.n; k++) {
            BymlNode *name = byml_hash_get(&flags->v.arr.items[k], "DataName");
            uint32_t h = 0;
            good = name && name->type == BYML_STRING && as_u32(byml_hash_get(&flags->v.arr.items[k], "HashValue"), &h) &&
                   h == botw_name_hash(name->v.str) && add_flag(caption ? &t->caption : &t->game, &cap[caption], name->v.str);
            if (good && names) names(names_ud, caption, name->v.str, coop_save_classify(name->v.str));
        }
        byml_free(&b);
        if (!good) { fail(why, nwhy, "%s isn't a save format", as.files[i].name); goto out; }
    }
    if (t->game.nflag) qsort(t->game.flag, t->game.nflag, sizeof *t->game.flag, cmp_flag);
    if (t->caption.nflag) qsort(t->caption.flag, t->caption.nflag, sizeof *t->caption.flag, cmp_flag);
    for (int i = 0; i < ag.count; i++) {
        Byml b;
        if (!byml_read(ag.files[i].data, ag.files[i].size, &b)) { fail(why, nwhy, "%s isn't BYML", ag.files[i].name); goto out; }
        take_types(t, &b.root);
        byml_free(&b);
    }
    ok = lay_out(&t->game, why, nwhy) && lay_out(&t->caption, why, nwhy);
out:
    sarc_free(&ab);
    sarc_free(&ag);
    sarc_free(&as);
    free(boot);
    free(gd);
    free(sv);
    if (!ok) coop_save_table_free(t);
    return ok;
}

// ------------------------------------------------------------------ files
static uint8_t *rd_file(const char *path, size_t max, size_t *n) {
    struct stat sb;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    uint8_t *d = NULL;
    *n = 0;
    if (fd >= 0 && !fstat(fd, &sb) && S_ISREG(sb.st_mode) && (uint64_t)sb.st_size <= max && (d = malloc((size_t)sb.st_size + 1))) {
        size_t o = 0;
        while (o < (size_t)sb.st_size) {
            ssize_t r = read(fd, d + o, (size_t)sb.st_size - o);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            o += (size_t)r;
        }
        d[o] = 0;
        if (o != (size_t)sb.st_size) free(d), d = NULL;
        else *n = o;
    }
    if (fd >= 0) close(fd);
    return d;
}
static bool wr_file(const char *path, const void *data, size_t n) {  // all of it on the disk, or the file as it was
    char tmp[1300];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t o = 0;
    while (o < n) {
        ssize_t r = write(fd, (const char *)data + o, n - o);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        o += (size_t)r;
    }
    bool ok = o == n && !fsync(fd);
    ok = !close(fd) && ok && !rename(tmp, path);
    if (!ok) unlink(tmp);
    return ok;
}
static void sync_dir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) fsync(fd), close(fd);
}
static bool exists(const char *path) { struct stat sb; return !lstat(path, &sb); }
static bool is_dir(const char *path) { struct stat sb; return !lstat(path, &sb) && S_ISDIR(sb.st_mode); }
static bool make_dir(const char *path) { return !mkdir(path, 0755) || (errno == EEXIST && is_dir(path)); }
static bool join_path(char *out, size_t cap, const char *a, const char *b) { return (size_t)snprintf(out, cap, "%s/%s", a, b) < cap; }

static void rm_tree(const char *path, int depth) {  // only for folders this file made; never follows a link
    char c[1300];
    DIR *d = is_dir(path) ? opendir(path) : NULL;
    if (!d) { unlink(path); return; }
    for (struct dirent *e; depth < 8 && (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && join_path(c, sizeof c, path, e->d_name)) rm_tree(c, depth + 1);
    closedir(d);
    rmdir(path);
}
// A name that isn't taken: <path><suffix>, <path><suffix>-2, ...
static bool free_name(char *out, size_t cap, const char *path, const char *suffix) {
    if ((size_t)snprintf(out, cap, "%s%s", path, suffix) >= cap) return false;
    for (int n = 2; exists(out); n++)
        if (n > 100000 || (size_t)snprintf(out, cap, "%s%s-%d", path, suffix, n) >= cap) return false;
    return true;
}
// The files beside the slots (options, Hero's Path, album, compendium pictures), for the session's own copy
static bool copy_rest(const char *from, const char *to, int depth, int *budget) {
    char a[1300], b[1300];
    DIR *d = opendir(from);
    if (!d) return true;
    bool ok = true;
    for (struct dirent *e; ok && (e = readdir(d));) {
        struct stat sb;
        size_t n;
        if (e->d_name[0] == '.' || (!depth && e->d_name[0] >= '0' && e->d_name[0] <= '9' && !e->d_name[1])) continue;
        if (!join_path(a, sizeof a, from, e->d_name) || !join_path(b, sizeof b, to, e->d_name) || lstat(a, &sb)) continue;
        if (S_ISDIR(sb.st_mode) && depth < 2) ok = make_dir(b) && copy_rest(a, b, depth + 1, budget);
        else if (S_ISREG(sb.st_mode)) {
            if (--*budget < 0) { ok = false; break; }
            uint8_t *data = rd_file(a, COOP_SAVE_MAX, &n);
            if (data) ok = wr_file(b, data, n);  // (one that can't be read or is absurdly big: the session does without it)
            free(data);
        }
    }
    closedir(d);
    return ok;
}

typedef struct { char magic[8]; uint32_t rules, ngame, ncaption, crc; } TableHead;

bool coop_save_table_store(const char *path, const CoopSaveTable *t) {
    size_t a = t->game.nflag * sizeof(CoopSaveFlag), b = t->caption.nflag * sizeof(CoopSaveFlag);
    uint8_t *d = malloc(sizeof(TableHead) + a + b);
    if (!d) return false;
    memcpy(d + sizeof(TableHead), t->game.flag, a);
    memcpy(d + sizeof(TableHead) + a, t->caption.flag, b);
    TableHead h = {"CSVTBL1", rules_version(), t->game.nflag, t->caption.nflag, botw_crc32(d + sizeof(TableHead), a + b)};
    memcpy(d, &h, sizeof h);
    bool ok = wr_file(path, d, sizeof h + a + b);
    free(d);
    return ok;
}

static bool load_format(CoopSaveFormat *f, const uint8_t *d, uint32_t n) {
    f->flag = malloc((size_t)n * sizeof *f->flag);
    if (!f->flag) return false;
    memcpy(f->flag, d, (size_t)n * sizeof *f->flag);
    f->nflag = n;
    for (uint32_t i = 0; i < n; i++) {
        const CoopSaveFlag *k = &f->flag[i];
        if (k->cls >= COOP_CLS_COUNT || k->type > COOP_T_VEC4 || !k->count || k->count % TYPE_WORDS[k->type] ||
            k->count > COOP_SAVE_MAX / 8 || k->first != f->npair || (i && k->crc <= k[-1].crc)) return false;
        if ((f->npair += k->count) > COOP_SAVE_MAX / 8) return false;
    }
    return true;
}

bool coop_save_table_load(const char *path, CoopSaveTable *t) {
    memset(t, 0, sizeof *t);
    size_t n;
    uint8_t *d = rd_file(path, 2 * COOP_SAVE_MAX, &n);
    TableHead h = {0};
    if (d && n >= sizeof h) memcpy(&h, d, sizeof h);
    bool ok = d && n >= sizeof h && !memcmp(h.magic, "CSVTBL1", 8) && h.rules == rules_version() && h.ngame && h.ncaption &&
              h.ngame <= TABLE_FLAGS_MAX && h.ncaption <= TABLE_FLAGS_MAX &&
              n == sizeof h + ((size_t)h.ngame + h.ncaption) * sizeof(CoopSaveFlag) && botw_crc32(d + sizeof h, n - sizeof h) == h.crc &&
              load_format(&t->game, d + sizeof h, h.ngame) &&
              load_format(&t->caption, d + sizeof h + h.ngame * sizeof(CoopSaveFlag), h.ncaption);
    free(d);
    if (!ok) coop_save_table_free(t);
    return ok;
}

bool coop_save_table_get(const char *cache, CoopRomRead read, void *ud, CoopSaveTable *t, char *why, size_t nwhy) {
    if (coop_save_table_load(cache, t)) return true;
    if (!coop_save_table_build(read, ud, t, NULL, NULL, why, nwhy)) return false;
    coop_save_table_store(cache, t);  // (not written: built again the next time)
    return true;
}

// ------------------------------------------------------------------ save files in memory
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t val(const uint8_t *d, const CoopSaveFlag *f, uint32_t i) { return rd32(d + 12 + 8 * (size_t)(f->first + i) + 4); }
static void set(uint8_t *d, const CoopSaveFlag *f, uint32_t i, uint32_t v) { wr32(d + 12 + 8 * (size_t)(f->first + i) + 4, v); }
static void copy_flag(uint8_t *to, const uint8_t *from, const CoopSaveFlag *f) {  // (the crcs of both are the same)
    memcpy(to + 12 + 8 * (size_t)f->first, from + 12 + 8 * (size_t)f->first, 8 * (size_t)f->count);
}
static float as_f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static uint32_t as_bits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static uint32_t get(const CoopSaveFormat *f, const uint8_t *d, const char *name) {
    const CoopSaveFlag *k = coop_save_flag(f, name);
    return k ? val(d, k, 0) : 0;
}
static void put(const CoopSaveFormat *f, uint8_t *d, const char *name, uint32_t v) {
    const CoopSaveFlag *k = coop_save_flag(f, name);
    if (k) set(d, k, 0, v);
}

bool coop_save_check(const CoopSaveFormat *f, const uint8_t *d, size_t n, char *why, size_t nwhy) {
    if (!d || n < 16 || n > COOP_SAVE_MAX || (n & 7)) return fail(why, nwhy, "not a save (%zu bytes)", n);
    if (rd32(d) != COOP_SAVE_VERSION) return fail(why, nwhy, "a save of another game version (%x; 1.9.0 is %x)", rd32(d), COOP_SAVE_VERSION);
    if (n != 16 + 8 * (size_t)f->npair) return fail(why, nwhy, "a save of another size (%zu, not %zu)", n, 16 + 8 * (size_t)f->npair);
    if (rd32(d + 4) != 0xffffffffu || rd32(d + 8) != 1 || rd32(d + n - 4) != 0xffffffffu) return fail(why, nwhy, "not a save (its header or end)");
    const uint8_t *p = d + 12;
    for (uint32_t i = 0; i < f->nflag; i++)
        for (uint32_t k = 0; k < f->flag[i].count; k++, p += 8)
            if (rd32(p) != f->flag[i].crc) return fail(why, nwhy, "the save's flags aren't this game's (at %zu)", (size_t)(p - d));
    return true;
}

// A text flag's word-packed string; false when it has no end or control characters
static bool text(const uint8_t *d, const CoopSaveFlag *f, uint32_t elem, char *out, size_t cap) {
    uint32_t w = TYPE_WORDS[f->type];
    size_t n = 0;
    for (uint32_t i = 0; i < w; i++) {
        uint32_t v = val(d, f, elem * w + i);
        for (int b = 0; b < 4; b++, v >>= 8) {
            uint8_t c = (uint8_t)v;
            if (!c) { if (cap) out[n] = 0; return true; }
            if (c < 0x20 || c == 0x7f) goto bad;
            if (n + 1 < cap) out[n++] = (char)c;
        }
    }
bad:
    if (cap) out[0] = 0;
    return false;
}

static bool sane(const uint8_t *d, const CoopSaveFlag *f) {
    uint32_t i;
    switch (f->type) {
    case COOP_T_BOOL:
        for (i = 0; i < f->count; i++) if (val(d, f, i) > 1) return false;
        return true;
    case COOP_T_S32:
        for (i = 0; i < f->count; i++) if ((int32_t)val(d, f, i) < (int32_t)f->min || (int32_t)val(d, f, i) > (int32_t)f->max) return false;
        return true;
    case COOP_T_F32:
        for (i = 0; i < f->count; i++) { float v = as_f(val(d, f, i)); if (!(v >= as_f(f->min) && v <= as_f(f->max))) return false; }  // (NaN too)
        return true;
    case COOP_T_VEC2: case COOP_T_VEC3: case COOP_T_VEC4:
        for (i = 0; i < f->count; i++) if (!(fabsf(as_f(val(d, f, i))) <= 100000.0f)) return false;
        return true;
    default: {
        char s[8];
        for (i = 0; i < f->count / TYPE_WORDS[f->type]; i++) if (!text(d, f, i, s, sizeof s)) return false;
        return true;
    }
    }
}

// Where the save's Link stands: only maps a save of the normal game has (not a DLC trial: those strip or replace the pouch)
static bool map_ok(const CoopSaveFormat *f, const uint8_t *d) {
    const CoopSaveFlag *ft = coop_save_flag(f, "PlayerSavePosMapType"), *fn = coop_save_flag(f, "PlayerSavePosMapName"),
                       *fp = coop_save_flag(f, "PlayerSavePos");
    char type[32], name[32];
    if (!ft || !fn || !fp || ft->type != COOP_T_STR32 || fn->type != COOP_T_STR32 || !text(d, ft, 0, type, sizeof type) ||
        !text(d, fn, 0, name, sizeof name) || !*name || !sane(d, fp)) return false;
    for (const char *p = name; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '_' || *p == '-')) return false;
    if (!strcmp(type, "MainField")) {
        return strlen(name) == 3 && name[0] >= 'A' && name[0] <= 'J' && name[1] == '-' && name[2] >= '1' && name[2] <= '8';
    }
    return (!strcmp(type, "CDungeon") && !strncmp(name, "Dungeon", 7)) || (!strcmp(type, "MainFieldDungeon") && !strncmp(name, "Remains", 7));
}

// ------------------------------------------------------------------ the pouch
// PorchItem (names), PorchItem_Value1 (count / durability / dye), PorchItem_EquipFlag: one entry per item, no holes. The
// extra data of the n-th sword / bow / shield is the n-th entry of PorchSword_* / PorchBow_* / PorchShield_* (meals alike,
// never touched here).
typedef struct { const CoopSaveFlag *item, *value, *equip, *ex[3][2]; uint32_t n; } Pouch;
enum { K_OTHER = -1, K_SWORD, K_BOW, K_SHIELD };

static bool pouch_of(const CoopSaveFormat *f, Pouch *p) {
    static const char *const ex[3][2] = {{"PorchSword_FlagSp", "PorchSword_ValueSp"}, {"PorchBow_FlagSp", "PorchBow_ValueSp"},
                                         {"PorchShield_FlagSp", "PorchShield_ValueSp"}};
    p->item = coop_save_flag(f, "PorchItem"), p->value = coop_save_flag(f, "PorchItem_Value1"), p->equip = coop_save_flag(f, "PorchItem_EquipFlag");
    if (!p->item || !p->value || !p->equip || p->item->type != COOP_T_STR64) return false;
    p->n = p->item->count / 16;
    for (int k = 0; k < 3; k++)
        for (int j = 0; j < 2; j++)
            if (!(p->ex[k][j] = coop_save_flag(f, ex[k][j])) || p->ex[k][j]->count != p->ex[k][0]->count) return false;
    return p->value->count == p->n && p->equip->count == p->n;
}
static bool pouch_name(const uint8_t *d, const Pouch *p, uint32_t i, char *s) {  // s: 64 bytes; "" at the end
    return i < p->n ? text(d, p->item, i, s, 64) : (*s = 0, true);
}
static uint32_t pouch_count(const uint8_t *d, const Pouch *p) {
    uint32_t i = 0;
    while (i < p->n && (val(d, p->item, i * 16) & 0xff)) i++;
    return i;
}
static int kind(const char *s) {
    if (!strncmp(s, "Weapon_Bow_", 11)) return K_BOW;
    if (!strncmp(s, "Weapon_Shield_", 14)) return K_SHIELD;
    return strncmp(s, "Weapon_", 7) ? K_OTHER : K_SWORD;
}
static uint32_t ordinal(const uint8_t *d, const Pouch *p, uint32_t i, int k) {  // how many of kind k before item i
    char s[64];
    uint32_t o = 0;
    for (uint32_t j = 0; j < i; j++) if (pouch_name(d, p, j, s) && kind(s) == k) o++;
    return o;
}
static void pouch_remove(uint8_t *d, const Pouch *p, uint32_t i) {
    char s[64];
    pouch_name(d, p, i, s);
    int k = kind(s);
    if (k >= 0)
        for (uint32_t o = ordinal(d, p, i, k), c = p->ex[k][0]->count; o < c; o++)
            for (int j = 0; j < 2; j++) set(d, p->ex[k][j], o, o + 1 < c ? val(d, p->ex[k][j], o + 1) : 0);
    for (; i < p->n; i++) {
        bool last = i + 1 == p->n;
        for (uint32_t w = 0; w < 16; w++) set(d, p->item, i * 16 + w, last ? 0 : val(d, p->item, (i + 1) * 16 + w));
        set(d, p->value, i, last ? 0 : val(d, p->value, i + 1));
        set(d, p->equip, i, last ? 0 : val(d, p->equip, i + 1));
    }
}
static bool pouch_add(uint8_t *d, const Pouch *p, const char *name, uint32_t value, const uint32_t ex[2]) {  // not equipped, at the end
    uint32_t i = pouch_count(d, p), o = 0;
    int k = kind(name);
    size_t n = strlen(name);
    if (i >= p->n || n > 63) return false;
    if (k >= 0 && (o = ordinal(d, p, i, k)) >= p->ex[k][0]->count) return false;
    for (uint32_t w = 0; w < 16; w++) {
        uint32_t v = 0;
        for (uint32_t b = 0; b < 4; b++) if (w * 4 + b < n) v |= (uint32_t)(uint8_t)name[w * 4 + b] << (8 * b);
        set(d, p->item, i * 16 + w, v);
    }
    set(d, p->value, i, value);
    set(d, p->equip, i, 0);
    if (k >= 0) for (int j = 0; j < 2; j++) set(d, p->ex[k][j], o, ex ? ex[j] : 0);
    return true;
}
static int pouch_find(const uint8_t *d, const Pouch *p, const char *name, int from) {
    char s[64];
    for (uint32_t i = (uint32_t)from, n = pouch_count(d, p); i < n; i++) if (pouch_name(d, p, i, s) && !strcmp(s, name)) return (int)i;
    return -1;
}
static int pouch_total(const uint8_t *d, const Pouch *p, const char *name) {
    int c = 0;
    for (int i = -1; (i = pouch_find(d, p, name, i + 1)) >= 0;) c++;
    return c;
}
static int strip_world(uint8_t *d, const Pouch *p) {  // takes the quest items out; how many
    char s[64];
    int c = 0;
    for (uint32_t i = pouch_count(d, p); i-- > 0;) if (pouch_name(d, p, i, s) && world_item(s)) pouch_remove(d, p, i), c++;
    return c;
}
static int add_world(uint8_t *d, const uint8_t *from, const Pouch *p) {  // puts another save's quest items in
    char s[64];
    int c = 0;
    for (uint32_t i = 0, n = pouch_count(from, p); i < n; i++) {
        if (!pouch_name(from, p, i, s) || !world_item(s) || pouch_find(d, p, s, 0) >= 0) continue;
        int32_t v = (int32_t)val(from, p->value, i);
        c += pouch_add(d, p, s, (uint32_t)(v < 1 ? 1 : v > 999 ? 999 : v), NULL);
    }
    return c;
}
static bool same_world(const uint8_t *a, const uint8_t *b, const Pouch *p) {  // the same quest items, in the same order
    char s[64], r[64];
    uint32_t i = 0, j = 0, na = pouch_count(a, p), nb = pouch_count(b, p);
    for (;; i++, j++) {
        while (i < na && !(pouch_name(a, p, i, s) && world_item(s))) i++;
        while (j < nb && !(pouch_name(b, p, j, r) && world_item(r))) j++;
        if (i >= na || j >= nb) return i >= na && j >= nb;
        if (strcmp(s, r) || val(a, p->value, i) != val(b, p->value, j)) return false;
    }
}
static bool same_pouch(const uint8_t *a, const uint8_t *b, const Pouch *p) {  // the entries in use
    uint32_t n = pouch_count(a, p);
    if (n != pouch_count(b, p)) return false;
    for (uint32_t i = 0; i < n; i++) {
        if (val(a, p->value, i) != val(b, p->value, i) || val(a, p->equip, i) != val(b, p->equip, i)) return false;
        for (uint32_t w = 0; w < 16; w++) if (val(a, p->item, i * 16 + w) != val(b, p->item, i * 16 + w)) return false;
    }
    for (int k = 0; k < 3; k++) {
        uint32_t c = ordinal(a, p, n, k);
        for (uint32_t o = 0; o < c && o < p->ex[k][0]->count; o++)
            for (int j = 0; j < 2; j++) if (val(a, p->ex[k][j], o) != val(b, p->ex[k][j], o)) return false;
    }
    return true;
}
static void copy_pouch(uint8_t *to, const uint8_t *from, const Pouch *p) {
    copy_flag(to, from, p->item);
    copy_flag(to, from, p->value);
    copy_flag(to, from, p->equip);
    for (int k = 0; k < 3; k++) for (int j = 0; j < 2; j++) copy_flag(to, from, p->ex[k][j]);
}

// ------------------------------------------------------------------ join and leave
// The session's file of the two: caption.sav (no pouch in it) goes the same way as game_data.sav
static void join_flags(const CoopSaveFormat *f, uint8_t *out, const uint8_t *host, const uint8_t *guest, CoopSaveInfo *info) {
    for (uint32_t i = 0; i < f->nflag; i++) {
        const CoopSaveFlag *k = &f->flag[i];
        switch (k->cls) {
        case COOP_CLS_WORLD: case COOP_CLS_SESSION:
            if (!sane(host, k)) copy_flag(out, guest, k), info->sanitized++;
            break;
        case COOP_CLS_LOAN:
            copy_flag(out, guest, k);
            if (k->count == 1 && val(host, k, 0) == 1 && !val(guest, k, 0) && info->nloan < COOP_SAVE_LOANS) {
                set(out, k, 0, 1);
                info->loan[info->nloan++] = k->crc;
            }
            break;
        case COOP_CLS_RESET:
            for (uint32_t j = 0; j < k->count; j++) set(out, k, j, 0);
            break;
        default: copy_flag(out, guest, k);
        }
    }
}

uint8_t *coop_save_join(const CoopSaveTable *t, const uint8_t *host, size_t nhost, const uint8_t *guest, size_t nguest,
                        size_t *out_n, CoopSaveInfo *info, char *why, size_t nwhy) {
    CoopSaveInfo none;
    Pouch p;
    char w[160];
    if (!info) info = &none;
    memset(info, 0, sizeof *info);
    info->slot = -1;
    if (!coop_save_check(&t->game, host, nhost, w, sizeof w)) { fail(why, nwhy, "the host's save: %s", w); return NULL; }
    if (!coop_save_check(&t->game, guest, nguest, w, sizeof w)) { fail(why, nwhy, "the guest's save: %s", w); return NULL; }
    if (!map_ok(&t->game, host)) { fail(why, nwhy, "the host's save isn't in the open world, a shrine or a Divine Beast"); return NULL; }
    if (!pouch_of(&t->game, &p)) { fail(why, nwhy, "no pouch in the save's format"); return NULL; }
    uint8_t *out = malloc(nhost);
    if (!out) { fail(why, nwhy, "out of memory"); return NULL; }
    memcpy(out, host, nhost);
    join_flags(&t->game, out, host, guest, info);
    // the guest's pouch, with the quest items of the world it is in
    if (!same_world(guest, host, &p)) {
        strip_world(out, &p);
        info->world_items = add_world(out, host, &p);
    }
    for (int i = 0; i < (int)(sizeof LENT / sizeof *LENT); i++)
        if (pouch_find(host, &p, LENT[i], 0) >= 0 && pouch_find(out, &p, LENT[i], 0) < 0 && pouch_add(out, &p, LENT[i], 1, NULL))
            info->loan_items |= 1u << i;
    *out_n = nhost;
    return out;
}

static void leave_flags(const CoopSaveFormat *f, uint8_t *out, const uint8_t *session, const CoopSaveInfo *loans) {
    for (uint32_t i = 0; i < f->nflag; i++) {
        const CoopSaveFlag *k = &f->flag[i];
        bool take = k->cls == COOP_CLS_PLAYER || (k->cls == COOP_CLS_PICT && !val(out, k, 0));
        if (k->cls == COOP_CLS_LOAN) {
            take = true;
            for (int j = 0; loans && j < loans->nloan; j++) if (loans->loan[j] == k->crc) take = false;
        }
        if (take) copy_flag(out, session, k);
    }
}

// Two worlds' worth of hearts and orbs never pass what one world can give (or what the guest already had)
static void cap_s32(const CoopSaveFormat *f, uint8_t *d, const uint8_t *orig, const char *name, int32_t max) {
    int32_t o = (int32_t)get(f, orig, name);
    if (o > max) max = o;
    if ((int32_t)get(f, d, name) > max) put(f, d, name, (uint32_t)max);
}

uint8_t *coop_save_leave(const CoopSaveTable *t, const uint8_t *original, size_t norig, const uint8_t *session, size_t nsession,
                         const CoopSaveInfo *loans, size_t *out_n, CoopSaveInfo *info, char *why, size_t nwhy) {
    CoopSaveInfo none, lent = {0};
    Pouch p;
    char w[160];
    if (loans) lent = *loans;  // (loans and info may be the same)
    if (lent.nloan < 0 || lent.nloan > COOP_SAVE_LOANS) lent.nloan = 0;
    if (!info) info = &none;
    memset(info, 0, sizeof *info);
    info->slot = -1;
    if (!coop_save_check(&t->game, original, norig, w, sizeof w)) { fail(why, nwhy, "the guest's own save: %s", w); return NULL; }
    if (!coop_save_check(&t->game, session, nsession, w, sizeof w)) { fail(why, nwhy, "the session's save: %s", w); return NULL; }
    if (!pouch_of(&t->game, &p)) { fail(why, nwhy, "no pouch in the save's format"); return NULL; }
    uint8_t *out = malloc(norig), *a = malloc(norig), *b = malloc(norig);
    if (!out || !a || !b) { free(out), free(a), free(b); fail(why, nwhy, "out of memory"); return NULL; }
    memcpy(out, original, norig);
    leave_flags(&t->game, out, session, &lent);
    // the pouch: without what was lent and the host's quest items; untouched otherwise: the guest's own, as it was
    memcpy(a, original, norig);
    memcpy(b, session, norig);
    strip_world(a, &p);
    for (int i = 0; i < (int)(sizeof LENT / sizeof *LENT); i++)
        for (int at; (lent.loan_items & 1u << i) && (at = pouch_find(b, &p, LENT[i], 0)) >= 0;) pouch_remove(b, &p, (uint32_t)at);
    int world = strip_world(b, &p);
    if (same_pouch(a, b, &p)) copy_pouch(out, original, &p);
    else {
        info->dropped_items = world;
        for (size_t u = 0; u < sizeof UNIQUE / sizeof *UNIQUE; u++) {
            int have = pouch_total(b, &p, UNIQUE[u]), had = pouch_total(original, &p, UNIQUE[u]);
            for (; have > had; have--) {
                int last = -1;
                for (int i = -1; (i = pouch_find(b, &p, UNIQUE[u], i + 1)) >= 0;) last = i;
                pouch_remove(b, &p, (uint32_t)last);
                info->dropped_items++;
            }
            for (int at = -1; have < had && (at = pouch_find(original, &p, UNIQUE[u], at + 1)) >= 0; have++) {
                int k = kind(UNIQUE[u]);
                uint32_t o = ordinal(original, &p, (uint32_t)at, k), ex[2] = {0, 0};
                if (o < p.ex[k][0]->count) ex[0] = val(original, p.ex[k][0], o), ex[1] = val(original, p.ex[k][1], o);
                info->kept_items += pouch_add(b, &p, UNIQUE[u], val(original, p.value, (uint32_t)at), ex);
            }
        }
        // (its own quest items, as many as it had of each: handing one in to the host's world's people leaves it here)
        info->kept_items += add_world(b, original, &p);
        copy_pouch(out, b, &p);
    }
    cap_s32(&t->game, out, original, "MaxHartValue", 120);
    cap_s32(&t->game, out, original, "DungeonClearSealNum", 124);
    float st = as_f(get(&t->game, out, "StaminaMax")), so = as_f(get(&t->game, original, "StaminaMax"));
    if (st != so && !(st <= 3000.0f) && !(st <= so)) put(&t->game, out, "StaminaMax", as_bits(so > 3000.0f ? so : 3000.0f));
    if ((int32_t)get(&t->game, out, "CurrentHart") <= 0) put(&t->game, out, "CurrentHart", get(&t->game, out, "MaxHartValue"));
    free(a);
    free(b);
    *out_n = norig;
    return out;
}

// ------------------------------------------------------------------ slots
typedef struct { uint8_t *game, *caption; size_t ngame, ncaption; } Slot;
static void slot_free(Slot *s) { free(s->game); free(s->caption); memset(s, 0, sizeof *s); }
static bool slot_path(char *out, size_t cap, const char *root, int slot, const char *file) {
    return (size_t)snprintf(out, cap, "%s/%d%s%s", root, slot, *file ? "/" : "", file) < cap;
}
static uint8_t *slot_caption(const CoopSaveTable *t, const char *root, int slot, size_t *n) {
    char path[1300], w[8];
    uint8_t *d = slot_path(path, sizeof path, root, slot, "caption.sav") ? rd_file(path, CAPTION_MAX, n) : NULL;
    if (d && !coop_save_check(&t->caption, d, *n, w, sizeof w)) free(d), d = NULL;
    return d;
}
static bool slot_read(const CoopSaveTable *t, const char *root, int slot, Slot *s) {
    char path[1300], w[8];
    memset(s, 0, sizeof *s);
    s->caption = slot_caption(t, root, slot, &s->ncaption);
    if (s->caption && slot_path(path, sizeof path, root, slot, "game_data.sav")) s->game = rd_file(path, COOP_SAVE_MAX, &s->ngame);
    if (s->game && coop_save_check(&t->game, s->game, s->ngame, w, sizeof w)) return true;
    slot_free(s);
    return false;
}
static uint64_t cap_time(const CoopSaveTable *t, const uint8_t *c) {
    return (uint64_t)get(&t->caption, c, "LastSaveTime_Upper") << 32 | get(&t->caption, c, "LastSaveTime_Lower");
}
static bool cap_hard(const CoopSaveTable *t, const uint8_t *c) { return get(&t->caption, c, "AoC_HardMode_Enabled") == 1; }
static void cap_stamp(const CoopSaveTable *t, uint8_t *c, uint64_t now) {
    put(&t->caption, c, "LastSaveTime_Upper", (uint32_t)(now >> 32));
    put(&t->caption, c, "LastSaveTime_Lower", (uint32_t)now);
    put(&t->caption, c, "IsSaveByAuto", 1);
    put(&t->caption, c, "IsLogicalDelete", 0);
}

// the newest usable slot with `accept`
static int newest(const CoopSaveTable *t, const char *root, int hard, bool (*accept)(void *ud, const Slot *s), void *ud) {
    int best = -1;
    uint64_t time = 0;
    for (int i = 0; i < SLOTS; i++) {
        Slot s;
        if (!slot_read(t, root, i, &s)) continue;
        bool ok = !get(&t->caption, s.caption, "IsLogicalDelete") && (hard < 0 || cap_hard(t, s.caption) == (hard > 0)) &&
                  (!accept || accept(ud, &s));
        uint64_t when = cap_time(t, s.caption);
        if (ok && (best < 0 || when > time)) best = i, time = when;
        slot_free(&s);
    }
    return best;
}
int coop_save_newest_slot(const CoopSaveTable *t, const char *root, int hard) { return newest(t, root, hard, NULL, NULL); }

static bool under(const char *dir, const char *path) {
    size_t n = strlen(dir);
    return !strncmp(dir, path, n) && (!path[n] || path[n] == '/');
}
static bool write_slot(const char *dir, const uint8_t *game, size_t ngame, const uint8_t *caption, size_t ncaption, const uint8_t *jpg, size_t njpg) {
    char p[1300];
    bool ok = make_dir(dir) && join_path(p, sizeof p, dir, "game_data.sav") && wr_file(p, game, ngame) &&
              join_path(p, sizeof p, dir, "caption.sav") && wr_file(p, caption, ncaption);
    if (ok && jpg) ok = join_path(p, sizeof p, dir, "caption.jpg") && wr_file(p, jpg, njpg);
    sync_dir(dir);
    return ok;
}

// ------------------------------------------------------------------ the session's folder
// <session_dir>/save_0 (what the game mounts), <session_dir>/coop/: session.txt (written last) and the guest's own slot as
// it was when it joined (the guest's save may change meanwhile: leaving still merges onto what it came with)
bool coop_save_session_pending(const char *session_dir) {
    char p[1300];
    return join_path(p, sizeof p, session_dir, "coop/session.txt") && exists(p);
}

static bool prepare(const CoopSaveTable *t, const char *guest_root, int guest_slot, const CoopSaveHost *host, const char *tmp,
                    uint64_t now, CoopSaveInfo *info, char *why, size_t nwhy) {
    char root[1200], meta[1200], p[1300], w[160], txt[1024];
    Slot g = {0};
    size_t n = 0, njpg = 0, nopt = 0;
    uint8_t *game = NULL, *cap = NULL, *jpg = NULL, *opt = NULL;
    bool ok = false;
    if (!coop_save_check(&t->caption, host->caption, host->ncaption, w, sizeof w)) return fail(why, nwhy, "the host's caption: %s", w);
    if (guest_slot < 0) guest_slot = coop_save_newest_slot(t, guest_root, -1);
    if (guest_slot < 0 || guest_slot >= SLOTS || !slot_read(t, guest_root, guest_slot, &g))
        return fail(why, nwhy, "no 1.9.0 save of the guest's own to join with");
    game = coop_save_join(t, host->game, host->ngame, g.game, g.ngame, &n, info, why, nwhy);
    cap = malloc(g.ncaption);
    if (!game || !cap) goto out;
    memcpy(cap, host->caption, g.ncaption);
    join_flags(&t->caption, cap, host->caption, g.caption, &(CoopSaveInfo){0});
    bool hard = cap_hard(t, cap), ghard = cap_hard(t, g.caption);
    info->host_hard = hard;
    info->slot = hard ? NORMAL_SLOTS : 0;
    cap_stamp(t, cap, now);
    put(&t->caption, cap, "IsChangedByDebug", get(&t->caption, g.caption, "IsChangedByDebug"));
    put(&t->caption, cap, "CaptionPictSize", get(&t->caption, g.caption, "CaptionPictSize"));
    if (hard != ghard) {  // (each mode has its own Hero's Path files: this one starts a new path)
        put(&t->game, game, "PosTrackEndPointBlockNumber", 0);
        put(&t->game, game, "PosTrackEndPointPosIndex", 0);
        put(&t->game, game, "PosTrackEndPointRecordIndex", 0);
    }
    if (slot_path(p, sizeof p, guest_root, guest_slot, "caption.jpg")) jpg = rd_file(p, CAPTION_MAX, &njpg);
    int budget = 4096;
    if (!join_path(root, sizeof root, tmp, "save_0") || !join_path(meta, sizeof meta, tmp, "coop") || !make_dir(tmp) || !make_dir(root) ||
        !make_dir(meta) || !copy_rest(guest_root, root, 0, &budget)) goto io;
    // Continue offers the mode played last
    if (join_path(p, sizeof p, root, "option.sav") && (opt = rd_file(p, CAPTION_MAX, &nopt))) {
        uint32_t crc = botw_name_hash("IsLastPlayHardMode");
        for (size_t o = 12; o + 12 <= nopt; o += 8) if (rd32(opt + o) == crc) wr32(opt + o + 4, hard);
        if (!wr_file(p, opt, nopt)) goto io;
    }
    if (!slot_path(p, sizeof p, root, info->slot, "") || !write_slot(p, game, n, cap, g.ncaption, jpg, njpg)) goto io;
    if (!join_path(p, sizeof p, meta, "guest") || !write_slot(p, g.game, g.ngame, g.caption, g.ncaption, jpg, njpg)) goto io;
    int l = snprintf(txt, sizeof txt, "coop-session 1\nslot %d\nguest_slot %d\nloan_items %u\n", info->slot, guest_slot, info->loan_items);
    for (int i = 0; i < info->nloan; i++) l += snprintf(txt + l, sizeof txt - (size_t)l, "loan %08x\n", info->loan[i]);
    if (!join_path(p, sizeof p, meta, "session.txt") || !wr_file(p, txt, (size_t)l)) goto io;
    sync_dir(meta);
    ok = true;
    goto out;
io:
    fail(why, nwhy, "can't write the session's folder (errno %d)", errno);
out:
    slot_free(&g);
    free(game), free(cap), free(jpg), free(opt);
    return ok;
}

bool coop_save_session_prepare(const CoopSaveTable *t, const char *guest_root, int guest_slot, const CoopSaveHost *host,
                               const char *session_dir, uint64_t now, CoopSaveInfo *info, char *why, size_t nwhy) {
    CoopSaveInfo none;
    char tmp[1100], keep[1200];
    if (!info) info = &none;
    memset(info, 0, sizeof *info);
    info->slot = -1;
    if (strlen(session_dir) > 900 || strlen(guest_root) > 900) return fail(why, nwhy, "a path too long");
    if (under(session_dir, guest_root) || under(guest_root, session_dir)) return fail(why, nwhy, "the session's folder and the guest's save overlap");
    snprintf(tmp, sizeof tmp, "%s.tmp", session_dir);
    if (exists(tmp)) rm_tree(tmp, 0);  // (ours: a prepare that was cut short)
    if (!prepare(t, guest_root, guest_slot, host, tmp, now, info, why, nwhy)) {
        rm_tree(tmp, 0);
        return false;
    }
    if (exists(session_dir) && (!free_name(keep, sizeof keep, session_dir, ".before") || rename(session_dir, keep)))
        return fail(why, nwhy, "can't move the earlier session aside (errno %d)", errno);
    if (rename(tmp, session_dir)) return fail(why, nwhy, "can't put the session in place (errno %d)", errno);
    return true;
}

static bool read_meta(const char *session_dir, CoopSaveInfo *m, int *guest_slot) {
    char p[1300];
    size_t n;
    uint8_t *d = join_path(p, sizeof p, session_dir, "coop/session.txt") ? rd_file(p, 4096, &n) : NULL;
    bool ok = d && !strncmp((char *)d, "coop-session 1\n", 15);
    memset(m, 0, sizeof *m);
    m->slot = *guest_slot = -1;
    for (char *l = (char *)d; ok && l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        unsigned v;
        if (sscanf(l, "loan_items %u", &v) == 1) m->loan_items = v;
        else if (sscanf(l, "loan %x", &v) == 1) { if (m->nloan < COOP_SAVE_LOANS) m->loan[m->nloan++] = v; }
        else if (sscanf(l, "slot %u", &v) == 1) m->slot = v < SLOTS ? (int)v : -1;
        else if (sscanf(l, "guest_slot %u", &v) == 1) *guest_slot = v < SLOTS ? (int)v : -1;
    }
    free(d);
    return ok && m->slot >= 0;
}

static int armor_count(const CoopSaveFormat *f, const uint8_t *d) {
    Pouch p;
    char s[64];
    int c = 0;
    if (!pouch_of(f, &p)) return 0;
    for (uint32_t i = 0, n = pouch_count(d, &p); i < n; i++) if (pouch_name(d, &p, i, s) && !strncmp(s, "Armor_", 6)) c++;
    return c;
}
// A slot saved in a place whose challenge took the pouch away isn't what the Link has: Eventide keeps the real pouch only
// in memory, the trials' maps are refused. The slot before it is used instead.
typedef struct { const CoopSaveTable *t; const uint8_t *orig; } Accept;
static bool accept_leave(void *ud, const Slot *s) {
    const Accept *a = ud;
    const CoopSaveFormat *f = &a->t->game;
    if (!map_ok(f, s->game)) return false;
    bool eventide = get(f, s->game, "NakedIsland_Activated") && !get(f, s->game, "NakedIsland_Finish");
    int had = armor_count(f, a->orig), have = armor_count(f, s->game);
    return !(eventide && had >= 2 && have * 2 < had);
}

// The new compendium pictures: pict_book/<entry>.jpg is shared by all slots, so a picture the guest has stays; an entry
// without its picture gets size 0 (the game's own picture)
static void take_pictures(const CoopSaveTable *t, const char *session_root, const char *guest_root, const uint8_t *orig, uint8_t *out) {
    char from[1200], to[1200], a[1300], b[1300], flag[160], base[128];
    size_t done_n = 0;
    uint32_t done[512];
    if (join_path(from, sizeof from, session_root, "pict_book") && join_path(to, sizeof to, guest_root, "pict_book")) {
        DIR *d = opendir(from);
        for (struct dirent *e; d && done_n < 512 && (e = readdir(d));) {
            size_t n = strlen(e->d_name), k = n > 4 ? n - 4 : 0;
            if (!k || k >= sizeof base || strcmp(e->d_name + k, ".jpg")) continue;
            memcpy(base, e->d_name, k), base[k] = 0;
            snprintf(flag, sizeof flag, "PictureBookSize_%s", base);
            const CoopSaveFlag *f = coop_save_flag(&t->game, flag);  // (only an entry's name gets past this)
            if (!f || f->cls != COOP_CLS_PICT || val(orig, f, 0) || !val(out, f, 0)) continue;
            if (!join_path(a, sizeof a, from, e->d_name) || !join_path(b, sizeof b, to, e->d_name) || exists(b)) continue;
            uint8_t *jpg = rd_file(a, 1u << 20, &n);
            if (jpg && n >= val(out, f, 0) && make_dir(to) && wr_file(b, jpg, n)) done[done_n++] = f->crc;
            free(jpg);
        }
        if (d) closedir(d);
    }
    for (uint32_t i = 0; i < t->game.nflag; i++) {
        const CoopSaveFlag *f = &t->game.flag[i];
        if (f->cls != COOP_CLS_PICT || val(orig, f, 0) || !val(out, f, 0)) continue;
        bool got = false;
        for (size_t k = 0; k < done_n && !got; k++) got = done[k] == f->crc;
        if (!got) set(out, f, 0, 0);
    }
}

// Where the result goes: a free slot of the guest's mode (normal: at most 5 autosaves), else a deleted one, else the
// oldest autosave (not the one the guest joined with, unless it is the only one). Never a manual save, nor a slot this
// can't read.
static int pick_slot(const CoopSaveTable *t, const char *root, bool hard, int base, bool *occupied, uint64_t *newest_time) {
    int free_slot = -1, deleted = -1, oldest = -1, autos = 0;
    uint64_t when = 0;
    *newest_time = 0;
    for (int i = 0; i < SLOTS; i++) {
        char p[1300];
        size_t n;
        bool mine = hard ? i >= NORMAL_SLOTS : i < NORMAL_SLOTS;
        if (!slot_path(p, sizeof p, root, i, "")) continue;
        uint8_t *c = slot_caption(t, root, i, &n);
        uint64_t time = c ? cap_time(t, c) : 0;
        if (time > *newest_time) *newest_time = time;
        if (mine && !exists(p)) { if (free_slot < 0) free_slot = i; }
        else if (mine && c && get(&t->caption, c, "IsLogicalDelete")) { if (deleted < 0) deleted = i; }
        else if (mine && c && get(&t->caption, c, "IsSaveByAuto") == 1) {
            autos++;
            bool better = oldest < 0 || (oldest == base) || (i != base && time < when);
            if (better && !(i == base && oldest >= 0)) oldest = i, when = time;
        }
        free(c);
    }
    *occupied = false;
    if (free_slot >= 0 && (hard || autos < NORMAL_SLOTS - 1)) return free_slot;
    *occupied = true;
    return deleted >= 0 ? deleted : oldest;
}

bool coop_save_session_leave(const CoopSaveTable *t, const char *guest_root, const char *session_dir, uint64_t now,
                             CoopSaveInfo *info, char *why, size_t nwhy) {
    CoopSaveInfo none, meta;
    char root[1200], p[1300], tmp[1200], bak[1200], done[1200];
    int base, from;
    Slot s = {0};
    size_t ng = 0, nc = 0, nj = 0, n = 0;
    uint8_t *og = NULL, *oc = NULL, *oj = NULL, *out = NULL;
    bool ok = false;
    if (!info) info = &none;
    memset(info, 0, sizeof *info);
    info->slot = -1;
    if (strlen(session_dir) > 900 || strlen(guest_root) > 900) return fail(why, nwhy, "a path too long");
    if (!read_meta(session_dir, &meta, &base)) return fail(why, nwhy, "no session to leave in %s", session_dir);
    if (join_path(p, sizeof p, session_dir, "coop/guest/game_data.sav")) og = rd_file(p, COOP_SAVE_MAX, &ng);
    if (join_path(p, sizeof p, session_dir, "coop/guest/caption.sav")) oc = rd_file(p, CAPTION_MAX, &nc);
    if (join_path(p, sizeof p, session_dir, "coop/guest/caption.jpg")) oj = rd_file(p, CAPTION_MAX, &nj);
    if (!og || !oc || !coop_save_check(&t->game, og, ng, why, nwhy) || !coop_save_check(&t->caption, oc, nc, why, nwhy)) {
        fail(why, nwhy, "the guest's own save isn't in the session's folder any more");
        goto out;
    }
    join_path(root, sizeof root, session_dir, "save_0");
    from = newest(t, root, -1, accept_leave, &(Accept){t, og});
    if (from < 0 || !slot_read(t, root, from, &s)) {
        fail(why, nwhy, "no save of the session to leave with");
        goto out;
    }
    out = coop_save_leave(t, og, ng, s.game, s.ngame, &meta, &n, info, why, nwhy);
    if (!out) goto out;
    info->loan_items = meta.loan_items;
    info->written = n != ng || memcmp(out, og, n) != 0;
    if (info->written) {
        bool occupied;
        uint64_t last;
        int slot;
        if (!make_dir(guest_root)) { fail(why, nwhy, "no folder for the guest's save (errno %d)", errno); goto out; }
        slot = pick_slot(t, guest_root, cap_hard(t, oc), base, &occupied, &last);
        if (slot < 0) { fail(why, nwhy, "no slot to save in: every one is a manual save or can't be read"); goto out; }
        take_pictures(t, root, guest_root, og, out);
        leave_flags(&t->caption, oc, s.caption, NULL);
        cap_stamp(t, oc, now > last ? now : last + 1);  // (the latest: what Continue offers)
        snprintf(tmp, sizeof tmp, "%s.coop-tmp", guest_root);  // (beside the save: the game never sees half a slot)
        if (exists(tmp)) rm_tree(tmp, 0);
        if (!write_slot(tmp, out, n, oc, nc, oj, nj)) { fail(why, nwhy, "can't write the save (errno %d)", errno); rm_tree(tmp, 0); goto out; }
        slot_path(p, sizeof p, guest_root, slot, "");
        if (occupied) {
            char at[1300];
            if (!free_name(bak, sizeof bak, guest_root, ".before-coop") || !make_dir(bak) || !slot_path(at, sizeof at, bak, slot, "") ||
                rename(p, at)) { fail(why, nwhy, "can't keep the save it replaces (errno %d)", errno); rm_tree(tmp, 0); goto out; }
            snprintf(info->backup, sizeof info->backup, "%s", at);
            if (rename(tmp, p)) {
                fail(why, nwhy, "can't put the save in place (errno %d)", errno);
                if (rename(at, p) == 0) info->backup[0] = 0, rmdir(bak);
                rm_tree(tmp, 0);
                goto out;
            }
        } else if (rename(tmp, p)) {
            fail(why, nwhy, "can't put the save in place (errno %d)", errno);
            rm_tree(tmp, 0);
            goto out;
        }
        sync_dir(guest_root);
        info->slot = slot;
    }
    ok = true;
    // the session is over: its folder stays as <session_dir>.done until the next one's end (all it had is merged now)
    snprintf(done, sizeof done, "%s.done", session_dir);
    if (exists(done)) rm_tree(done, 0);
    if (rename(session_dir, done) && join_path(p, sizeof p, session_dir, "coop/session.txt")) unlink(p);
out:
    slot_free(&s);
    free(og), free(oc), free(oj), free(out);
    return ok;
}
