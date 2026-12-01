// Tests for runtime/coop_overlay.c against the player's own 1.0.0 RomFS (never copied into the repo).
// Usage: test_coop_overlay <romfs root> <out dir>   (the out dir is made of game data: keep it outside the repo)
#include "../runtime/coop_overlay.h"
#include "../runtime/botw_formats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    uint8_t *d = malloc(sz > 0 ? (size_t)sz : 1);
    if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) free(d), d = NULL;
    fclose(f);
    *n = d ? (size_t)sz : 0;
    return d;
}

static uint8_t *rom_read(void *ud, const char *rel, size_t *n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", (const char *)ud, rel);
    return slurp(path, n);
}

static uint8_t *out_read(const char *dir, const char *rel, size_t *n) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    return slurp(path, n);
}

static const char *pstr(AampObj *o, const char *name) {
    AampParam *p = o ? aamp_param_get(o, botw_name_hash(name)) : NULL;
    return p && p->str ? p->str : NULL;
}

static bool aamp_file(SarcArchive *a, const char *name, Aamp *out) {
    SarcFile *f = sarc_find(a, name);
    return f && aamp_read(f->data, f->size, out);
}

static const char *entry_str(BymlNode *acts, const char *name, const char *key) {
    for (int i = 0; acts && i < acts->v.arr.n; i++) {
        BymlNode *x = byml_hash_get(&acts->v.arr.items[i], "name");
        if (x && x->type == BYML_STRING && !strcmp(x->v.str, name)) {
            BymlNode *k = byml_hash_get(&acts->v.arr.items[i], key);
            return k && k->type == BYML_STRING ? k->v.str : NULL;
        }
    }
    return NULL;
}
static bool entry_exists(BymlNode *acts, const char *name) {
    for (int i = 0; acts && i < acts->v.arr.n; i++) {
        BymlNode *x = byml_hash_get(&acts->v.arr.items[i], "name");
        if (x && x->type == BYML_STRING && !strcmp(x->v.str, name)) return true;
    }
    return false;
}

// An actor pack (Yaz0 + SARC) under dir/<sub>/<actor>.sbactorpack; *raw owns the bytes the archive points into
static bool open_pack(const char *dir, const char *sub, const char *actor, uint8_t **raw, SarcArchive *a) {
    char rel[300];
    size_t zn = 0, n = 0;
    snprintf(rel, sizeof rel, "%s/Actor/Pack/%s.sbactorpack", sub, actor);
    uint8_t *z = out_read(dir, rel[0] == '/' ? rel + 1 : rel, &zn);
    *raw = z ? yaz0_decompress(z, zn, &n) : NULL;
    free(z);
    if (*raw && sarc_read(*raw, n, false, a)) return true;
    free(*raw);
    *raw = NULL;
    return false;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        printf("usage: %s <romfs root> <out dir>\n", argv[0]);
        return 2;
    }
    const char *root = argv[1], *out = argv[2];
    char why[256] = {0};

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bool built = coop_overlay_build(rom_read, (void *)root, out, why, sizeof why);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("  build time: %.2f s\n", (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9);
    printf("  build: %s %s\n", built ? "ok" : "FAILED", why);
    check("build", built);
    if (!built) return 1;
    check("ready after build", coop_overlay_ready(out));

    // original data
    size_t n;
    uint8_t *title = rom_read((void *)root, "Pack/TitleBG.pack", &n);
    SarcArchive ta = {0}, player = {0};
    uint8_t *player_raw = NULL;
    size_t pn = 0;
    bool o1 = title && sarc_read(title, n, false, &ta);
    SarcFile *pf = o1 ? sarc_find(&ta, "Actor/Pack/GameROMPlayer.sbactorpack") : NULL;
    player_raw = pf ? yaz0_decompress(pf->data, pf->size, &pn) : NULL;
    check("player pack opens", player_raw && sarc_read(player_raw, pn, false, &player));
    Aamp orig_as = {0};
    check("player baslist", aamp_file(&player, "Actor/ASList/Player.baslist", &orig_as));
    AampList *odefs = aamp_list_get(&orig_as.root, botw_name_hash("ASDefines"));
    int orig_n = odefs ? odefs->nobjs : -1;
    printf("  original AS defines: %d\n", orig_n);

    // the pack
    size_t zn;
    uint8_t *z = out_read(out, "romfs/Actor/Pack/Dm_CoopLinkE.sbactorpack", &zn);
    check("pack file exists", z != NULL);
    size_t an = 0;
    uint8_t *raw = z ? yaz0_decompress(z, zn, &an) : NULL;
    SarcArchive pack = {0};
    check("pack is Yaz0 + SARC", raw && sarc_read(raw, an, false, &pack));
    printf("  pack: uncompressed %zu bytes, %d files\n", an, pack.count);
    int n_as_files = 0;
    for (int i = 0; i < player.count; i++)
        if (!strncmp(player.files[i].name, "Actor/AS/", 9)) n_as_files++;
    // 5 fixed files + modellist + aslist counted below: DemoDummy, ActorLink, GParam, ModelList, ASList = 5
    check("file count = 5 + player AS + clips", pack.count > 5 + n_as_files);
    check("has DemoDummy.baiprog", sarc_find(&pack, "Actor/AIProgram/DemoDummy.baiprog") != NULL);
    check("has ActorLink", sarc_find(&pack, "Actor/ActorLink/Dm_CoopLinkE.bxml") != NULL);
    check("has GParam", sarc_find(&pack, "Actor/GeneralParamList/Dm_CoopLinkE.bgparamlist") != NULL);
    check("has ModelList", sarc_find(&pack, "Actor/ModelList/CoopLink.bmodellist") != NULL);
    check("has ASList", sarc_find(&pack, "Actor/ASList/CoopLink.baslist") != NULL);
    check("has Player_SquatBowWait.bas (copied)", sarc_find(&pack, "Actor/AS/Player_SquatBowWait.bas") != NULL);
    {
        SarcFile *a = sarc_find(&pack, "Actor/AS/Player_Wait.bas"), *b = sarc_find(&player, "Actor/AS/Player_Wait.bas");
        check("player AS copied as is", a && b && a->size == b->size && !memcmp(a->data, b->data, a->size));
    }
    {
        SarcFile *f = sarc_find(&pack, "Actor/AIProgram/DemoDummy.baiprog");
        check("no stole leftovers", f && !sarc_find(&pack, "Actor/ActorLink/Dm_PlayerStole2.bxml") &&
                                         !sarc_find(&pack, "Actor/ModelList/PlayerStole2.bmodellist"));
    }

    Aamp link = {0}, gp = {0}, ml = {0}, al = {0}, bas = {0}, pl = {0};
    check("ActorLink parses", aamp_file(&pack, "Actor/ActorLink/Dm_CoopLinkE.bxml", &link));
    AampObj *lt = aamp_obj_get(&link.root, botw_name_hash("LinkTarget"));
    check("LinkTarget params", lt && !strcmp(pstr(lt, "GParamUser") ?: "", "Dm_CoopLinkE") &&
                                   !strcmp(pstr(lt, "ProfileUser") ?: "", "NPC") &&
                                   !strcmp(pstr(lt, "ModelUser") ?: "", "CoopLink") &&
                                   !strcmp(pstr(lt, "ElinkUser") ?: "", "Player_GameRom") && !strcmp(pstr(lt, "AnimationInfo") ?: "", "CoopLink") &&
                                   !strcmp(pstr(lt, "SlinkUser") ?: "", "GameROMPlayer") && !strcmp(pstr(lt, "ASUser") ?: "", "CoopLink"));
    check("GParam parses", aamp_file(&pack, "Actor/GeneralParamList/Dm_CoopLinkE.bgparamlist", &gp));
    AampObj *ev = aamp_obj_get(&gp.root, botw_name_hash("Event"));
    check("GParam Event.VisibleOffActor1 empty", ev && pstr(ev, "VisibleOffActor1") && !*pstr(ev, "VisibleOffActor1"));
    check("ModelList parses", aamp_file(&pack, "Actor/ModelList/CoopLink.bmodellist", &ml));
    AampList *md = aamp_list_get(&ml.root, botw_name_hash("ModelData"));
    md = md ? aamp_list_get(md, botw_name_hash("ModelData_0")) : NULL;
    AampList *un = md ? aamp_list_get(md, botw_name_hash("Unit")) : NULL;
    check("ModelList Folder/UnitName = Link",
          md && un && !strcmp(pstr(aamp_obj_get(md, botw_name_hash("Base")), "Folder") ?: "", "Link") &&
              !strcmp(pstr(aamp_obj_get(un, botw_name_hash("Unit_0")), "UnitName") ?: "", "Link"));
    check("ModelList parses (player)", aamp_file(&player, "Actor/ModelList/Player_Link.bmodellist", &pl));
    {
        AampList *s = aamp_list_get(&ml.root, 4041283375u), *ps = aamp_list_get(&pl.root, 4041283375u);
        Aamp tmp1 = {0};
        (void)tmp1;
        check("ModelList has the slot list, equal to the player's",
              s && ps && s->nlists == ps->nlists && s->nobjs == ps->nobjs);
    }

    check("ASList parses", aamp_file(&pack, "Actor/ASList/CoopLink.baslist", &al));
    AampList *defs = aamp_list_get(&al.root, botw_name_hash("ASDefines"));
    int clips = 0;
    {  // count the Coop clips by their files in the pack
        for (int i = 0; i < pack.count; i++) {
            const char *nm = pack.files[i].name;
            if (!strncmp(nm, "Actor/AS/Player_Coop", 20) && !sarc_find(&player, nm)) clips++;
        }
    }
    printf("  ASList: %d defines, %d clip files\n", defs ? defs->nobjs : -1, clips);
    check("ASList = original + clips", defs && defs->nobjs == orig_n + clips && clips > 100);
    bool sorted = defs != NULL, names = defs != NULL;
    for (int i = 0; defs && i < defs->nobjs; i++) {
        char key[32];
        snprintf(key, sizeof key, "ASDefine_%d", i);
        AampObj *o = aamp_obj_get(defs, botw_name_hash(key));
        const char *nm = pstr(o, "Name"), *fn = pstr(o, "Filename");
        if (!nm || !fn) { names = false; break; }
        AampParam *p = aamp_param_get(o, botw_name_hash("Name"));
        if (p->type != AAMP_STRING64) names = false;
        if (i) {
            snprintf(key, sizeof key, "ASDefine_%d", i - 1);
            const char *pv = pstr(aamp_obj_get(defs, botw_name_hash(key)), "Name");
            if (!pv || strcmp(pv, nm) >= 0) sorted = false;
        }
        if (!strncmp(nm, "Face", 4) || !strncmp(nm, "Voice", 5)) names = false;  // all renamed
    }
    check("ASDefines named ASDefine_0..N-1, String64, no Face*/Voice* left", names);
    check("ASDefines sorted by byte order, unique", sorted);
    {
        bool hit = false;
        for (int i = 0; defs && i < defs->nobjs; i++) {
            char key[32];
            snprintf(key, sizeof key, "ASDefine_%d", i);
            AampObj *o = aamp_obj_get(defs, botw_name_hash(key));
            if (!strcmp(pstr(o, "Name") ?: "", "CoopRun") && !strcmp(pstr(o, "Filename") ?: "", "Player_CoopRun")) hit = true;
        }
        check("CoopRun -> Player_CoopRun defined", hit);
        bool face = false;
        for (int i = 0; defs && i < defs->nobjs; i++) {
            char key[32];
            snprintf(key, sizeof key, "ASDefine_%d", i);
            const char *nm = pstr(aamp_obj_get(defs, botw_name_hash(key)), "Name");
            if (nm && !strncmp(nm, "CoopXFace", 9)) face = true;
        }
        check("CoopXFace* names exist", face);
    }
    check("clip .bas parses", aamp_file(&pack, "Actor/AS/Player_CoopRun.bas", &bas));
    {
        AampList *els = aamp_list_get(&bas.root, botw_name_hash("Elements"));
        els = els ? aamp_list_get(els, botw_name_hash("Element0")) : NULL;
        AampObj *par = els ? aamp_obj_get(els, botw_name_hash("Parameters")) : NULL;
        AampParam *fn = par ? aamp_param_get(par, botw_name_hash("FileName")) : NULL;
        check("CoopRun FileName = Nml_Move_Run (String64)", fn && fn->type == AAMP_STRING64 && !strcmp(fn->str, "Nml_Move_Run"));
    }

    // ActorInfo
    size_t izn;
    uint8_t *iraw = out_read(out, "romfs/Actor/ActorInfo.product.byml", &izn);
    check("ActorInfo file is uncompressed BYML", iraw && izn > 4 && iraw[0] == 'Y' && iraw[1] == 'B');
    Byml info = {0};
    check("ActorInfo parses", iraw && byml_read(iraw, izn, &info));
    BymlNode *acts = byml_hash_get(&info.root, "Actors"), *hs = byml_hash_get(&info.root, "Hashes");
    int ent = -1;
    bool hs_sorted = true;
    uint32_t crc = botw_name_hash("Dm_CoopLinkE");
    for (int i = 0; hs && i < hs->v.arr.n; i++) {
        BymlNode *h = &hs->v.arr.items[i];
        uint32_t v = h->type == BYML_UINT ? h->v.u : (uint32_t)h->v.i;
        if (i) {
            BymlNode *g = &hs->v.arr.items[i - 1];
            uint32_t pv = g->type == BYML_UINT ? g->v.u : (uint32_t)g->v.i;
            if (pv >= v) hs_sorted = false;
        }
        if (v == crc) ent = i;
    }
    check("Hashes ascending and contain the crc", hs_sorted && ent >= 0);
    check("Actors and Hashes same length", acts && hs && acts->v.arr.n == hs->v.arr.n);
    BymlNode *me = ent >= 0 && acts ? &acts->v.arr.items[ent] : NULL;
    {
        BymlNode *nm = byml_hash_get(me, "name"), *tr = byml_hash_get(me, "traverseDist"), *is = byml_hash_get(me, "instSize");
        check("entry name/profile/bfres/mainModel",
              nm && nm->type == BYML_STRING && !strcmp(nm->v.str, "Dm_CoopLinkE") &&
                  !strcmp(byml_hash_get(me, "profile")->v.str, "NPC") && !strcmp(byml_hash_get(me, "bfres")->v.str, "Link") &&
                  !strcmp(byml_hash_get(me, "mainModel")->v.str, "Link"));
        check("entry traverseDist float 99999", tr && tr->type == BYML_FLOAT && tr->v.f == 99999.0f);
        BymlNode *mel = byml_hash_get(me, "elink"), *msl = byml_hash_get(me, "slink");
        check("entry has the player's elink / slink", mel && msl && !strcmp(mel->v.str, "Player_GameRom") && !strcmp(msl->v.str, "GameROMPlayer"));
        int si = -1, pl = -1;
        for (int i = 0; acts && i < acts->v.arr.n; i++) {
            BymlNode *s = byml_hash_get(&acts->v.arr.items[i], "name");
            if (s && !strcmp(s->v.str, "Dm_PlayerStole2")) si = i;
            if (s && !strcmp(s->v.str, "GameROMPlayer")) pl = i;
        }
        BymlNode *sis = si >= 0 ? byml_hash_get(&acts->v.arr.items[si], "instSize") : NULL;
        BymlNode *pis = pl >= 0 ? byml_hash_get(&acts->v.arr.items[pl], "instSize") : NULL;
#define NODE_INT(n, none) ((n) ? ((n)->type == BYML_UINT ? (int64_t)(n)->v.u : (int64_t)(n)->v.i) : (none))
        int64_t a = NODE_INT(is, -1), b = NODE_INT(sis, -2), pb = NODE_INT(pis, -3);
        printf("  instSize %lld (stole %lld, player %lld)\n", (long long)a, (long long)b, (long long)pb);
        // (the avatar's heap: the player's, x3 - stole's x3 ran out with three avatars, 2026-11-28)
        check("instSize = max(stole, GameROMPlayer) x 3", a == (pb > b ? pb : b) * 3);
        BymlNode *ab = byml_hash_get(me, "aabbMax"), *pab = pl >= 0 ? byml_hash_get(&acts->v.arr.items[pl], "aabbMax") : NULL;
        BymlNode *abx = ab ? byml_hash_get(ab, "X") : NULL, *pabx = pab ? byml_hash_get(pab, "X") : NULL;
        check("entry has the player's aabbMax", !pab || (abx && pabx && abx->type == pabx->type && abx->v.f == pabx->v.f));
#undef NODE_INT
    }

    // RSTB
    size_t rzn;
    uint8_t *rraw = out_read(out, "romfs/System/Resource/ResourceSizeTable.product.rsizetable", &rzn);
    Rstb rs = {0};
    check("RSTB parses (uncompressed)", rraw && rstb_read(rraw, rzn, &rs));
    uint32_t sz = 0;
    check("RSTB has the pack entry", rstb_get(&rs, "Actor/Pack/Dm_CoopLinkE.bactorpack", &sz) && sz == (((an + 31) & ~(size_t)31) + 0x10000));
    printf("  RSTB pack entry %u\n", sz);
    check("RSTB has an inner entry", rstb_get(&rs, "Actor/ASList/CoopLink.baslist", &sz) && sz >= 0x1000);
    check("RSTB has a clip entry", rstb_get(&rs, "Actor/AS/Player_CoopRun.bas", &sz) && sz >= 0x1000);
    check("RSTB ActorInfo not shrunk", !rstb_get(&rs, "Actor/ActorInfo.product.byml", &sz) || sz >= izn);

    // the AS tree table
    size_t tn;
    uint8_t *tree = out_read(out, "coop_astree.txt", &tn);
    {
        int lines = 0;
        for (size_t i = 0; tree && i < tn; i++) lines += tree[i] == '\n';
        printf("  coop_astree.txt: %d lines\n", lines);
        check("astree header, empty index 0, count", tree && !strncmp((char *)tree, "SWASTREE-ANDROID 1\n\n", 20) && lines == 2 + orig_n);
    }
    uint8_t *ver = out_read(out, "coop_overlay_version.txt", &tn);
    check("version file", ver && tn == strlen(COOP_OVERLAY_VERSION) + 1 && !strncmp((char *)ver, COOP_OVERLAY_VERSION "\n", tn));

    // the AS string table
    {
        size_t sn;
        uint8_t *st = out_read(out, "coop_astrings.txt", &sn);
        check("astrings exists with header + empty index 0", st && !strncmp((char *)st, "SWASTRINGS-ANDROID 1\n\n", 22));
        int count = 0;
        bool ssorted = st != NULL;
        char prev[256] = "";
        for (size_t i = 22; st && i < sn;) {
            size_t j = i;
            while (j < sn && st[j] != '\n') j++;
            char cur[256];
            size_t len = j - i < 255 ? j - i : 255;
            memcpy(cur, st + i, len), cur[len] = 0;
            if (!len || (count && strcmp(prev, cur) >= 0)) ssorted = false;
            memcpy(prev, cur, len + 1);
            count++;
            i = j + 1;
        }
        printf("  coop_astrings.txt: %d strings (+ the empty one)\n", count);
        check("astrings sorted, unique, non-empty, newline-terminated", ssorted && sn && st[sn - 1] == '\n' && count > 50);
        free(st);
    }

    // the armor puppets
    {
        size_t an2;
        uint8_t *arm = out_read(out, "coop_armor.txt", &an2);
        int lines = 0;
        bool asorted = arm && !strncmp((char *)arm, "SWARMOR-ANDROID 1\n", 18);
        char prev[200] = "";
        for (size_t i = 18; arm && i < an2;) {
            size_t j = i;
            while (j < an2 && arm[j] != '\n') j++;
            char cur[200];
            size_t len = j - i < 199 ? j - i : 199;
            memcpy(cur, arm + i, len), cur[len] = 0;
            if (strncmp(cur, "Dm_CoopA_Armor_", 15) || (lines && strcmp(prev, cur) >= 0)) asorted = false;
            memcpy(prev, cur, len + 1);
            lines++;
            i = j + 1;
        }
        printf("  coop_armor.txt: %d puppets\n", lines);
        check("coop_armor.txt header, sorted, unique", asorted && lines > 100);
        bool has_hair = arm && strstr((char *)arm, "Dm_CoopA_Armor_Default_Head\n") != NULL;
        check("hair puppet listed", has_hair);
        free(arm);

        size_t pzn = 0;
        uint8_t *pz = out_read(out, "romfs/Actor/Pack/Dm_CoopA_Armor_001_Upper.sbactorpack", &pzn);
        size_t pn2 = 0;
        uint8_t *praw = pz ? yaz0_decompress(pz, pzn, &pn2) : NULL;
        SarcArchive pp = {0};
        check("Armor_001_Upper puppet pack opens", praw && sarc_read(praw, pn2, false, &pp));
        printf("  Armor_001_Upper pack: %zu bytes, %d files\n", pn2, pp.count);
        bool noas = true;
        int nphys = 0;  // (the real armor's physics files, copied since overlay p3-2)
        for (int i = 0; i < pp.count; i++) {
            if (!strncmp(pp.files[i].name, "Actor/AS/", 9)) noas = false;
            if (!strncmp(pp.files[i].name, "Actor/Physics/", 14) || !strncmp(pp.files[i].name, "Physics/", 8)) nphys++;
        }
        check("puppet pack has 5 files + its physics, and no Actor/AS", pp.count == 5 + nphys && noas);
        {  // the hair: Armor_Default_Head's PhysicsUser, bphysics and cloth
            size_t hzn = 0, hn = 0;
            uint8_t *hz = out_read(out, "romfs/Actor/Pack/Dm_CoopA_Armor_Default_Head.sbactorpack", &hzn);
            uint8_t *hraw = hz ? yaz0_decompress(hz, hzn, &hn) : NULL;
            SarcArchive hp = {0};
            bool hok = hraw && sarc_read(hraw, hn, false, &hp);
            Aamp hl = {0};
            bool lok = hok && aamp_file(&hp, "Actor/ActorLink/Dm_CoopA_Armor_Default_Head.bxml", &hl);
            AampObj *ht = lok ? aamp_obj_get(&hl.root, botw_name_hash("LinkTarget")) : NULL;
            printf("  hair puppet: %d files, PhysicsUser %s\n", hp.count, ht && pstr(ht, "PhysicsUser") ? pstr(ht, "PhysicsUser") : "?");
            check("hair puppet has the hair's physics and cloth",
                  ht && !strcmp(pstr(ht, "PhysicsUser") ?: "", "Armor_Default_Head") &&
                      sarc_find(&hp, "Actor/Physics/Armor_Default_Head.bphysics") &&
                      sarc_find(&hp, "Physics/Cloth/Armor_Default/Armor_Default_Head.hkcl"));
            if (lok) aamp_free(&hl);
            if (hok) sarc_free(&hp);
            free(hraw), free(hz);
        }
        Aamp pk = {0}, pg = {0}, pml = {0};
        check("puppet ActorLink parses", aamp_file(&pp, "Actor/ActorLink/Dm_CoopA_Armor_001_Upper.bxml", &pk));
        AampObj *t = aamp_obj_get(&pk.root, botw_name_hash("LinkTarget"));
        check("puppet LinkTarget",
              t && !strcmp(pstr(t, "GParamUser") ?: "", "Dm_CoopA_Armor_001_Upper") && !strcmp(pstr(t, "ProfileUser") ?: "", "NPC") &&
                  !strcmp(pstr(t, "ModelUser") ?: "", "CoopA_Armor_001_Upper") && !strcmp(pstr(t, "ElinkUser") ?: "", "Dummy") &&
                  !strcmp(pstr(t, "ASUser") ?: "", "CoopArmor"));
        check("puppet GParam parses", aamp_file(&pp, "Actor/GeneralParamList/Dm_CoopA_Armor_001_Upper.bgparamlist", &pg));
        check("puppet ModelList parses", aamp_file(&pp, "Actor/ModelList/CoopA_Armor_001_Upper.bmodellist", &pml));
        AampList *pmd = aamp_list_get(&pml.root, botw_name_hash("ModelData"));
        pmd = pmd ? aamp_list_get(pmd, botw_name_hash("ModelData_0")) : NULL;
        AampList *pun = pmd ? aamp_list_get(pmd, botw_name_hash("Unit")) : NULL;
        check("puppet Folder/UnitName = Armor_001 / Armor_001_Upper",
              pmd && pun && !strcmp(pstr(aamp_obj_get(pmd, botw_name_hash("Base")), "Folder") ?: "", "Armor_001") &&
                  !strcmp(pstr(aamp_obj_get(pun, botw_name_hash("Unit_0")), "UnitName") ?: "", "Armor_001_Upper"));
        check("puppet model list has the slot list", aamp_list_get(&pml.root, 4041283375u) != NULL);
        SarcFile *pa = sarc_find(&pp, "Actor/ASList/CoopArmor.baslist"), *aa = sarc_find(&pack, "Actor/ASList/CoopLink.baslist");
        check("puppet ASList = avatar ASList", pa && aa && pa->size == aa->size && !memcmp(pa->data, aa->data, aa->size));

        // ActorInfo entries of the puppets, and their instSize (max of stole and the real armor, x3)
        int found = 0, bad = 0;
        for (int i = 0; acts && i < acts->v.arr.n; i++) {
            BymlNode *nm = byml_hash_get(&acts->v.arr.items[i], "name");
            if (!nm || strncmp(nm->v.str, "Dm_CoopA_", 9)) continue;
            found++;
            const char *real = nm->v.str + 9;
            int ri = -1, si2 = -1;
            for (int k = 0; k < acts->v.arr.n; k++) {
                BymlNode *x = byml_hash_get(&acts->v.arr.items[k], "name");
                if (x && !strcmp(x->v.str, real)) ri = k;
                if (x && !strcmp(x->v.str, "Dm_PlayerStole2")) si2 = k;
            }
            BymlNode *rn = ri >= 0 ? byml_hash_get(&acts->v.arr.items[ri], "instSize") : NULL;
            BymlNode *sn = byml_hash_get(&acts->v.arr.items[si2], "instSize"), *mine = byml_hash_get(&acts->v.arr.items[i], "instSize");
            int64_t r = rn ? (rn->type == BYML_UINT ? (int64_t)rn->v.u : (int64_t)rn->v.i) : 0;
            int64_t s = sn->type == BYML_UINT ? (int64_t)sn->v.u : (int64_t)sn->v.i;
            int64_t m = mine->type == BYML_UINT ? (int64_t)mine->v.u : (int64_t)mine->v.i;
            if (m != (r > s ? r : s) * 3 || byml_hash_get(&acts->v.arr.items[i], "elink") ||
                strcmp(byml_hash_get(&acts->v.arr.items[i], "profile")->v.str, "NPC"))
                bad++;
            uint32_t c = botw_name_hash(nm->v.str);
            bool in_hashes = false;
            for (int k = 0; k < hs->v.arr.n; k++) {
                BymlNode *h = &hs->v.arr.items[k];
                if ((h->type == BYML_UINT ? h->v.u : (uint32_t)h->v.i) == c) in_hashes = true;
            }
            if (!in_hashes) bad++;
        }
        printf("  ActorInfo puppet entries: %d (bad %d)\n", found, bad);
        check("ActorInfo has an entry per puppet with right instSize", found == lines && bad == 0);
        aamp_free(&pk), aamp_free(&pg), aamp_free(&pml);
        sarc_free(&pp), free(praw), free(pz);
        char cmd[1400];
        snprintf(cmd, sizeof cmd, "du -sb '%s' | cut -f1", out);
        FILE *du = popen(cmd, "r");
        long long bytes = 0;
        if (du) { if (fscanf(du, "%lld", &bytes) != 1) bytes = -1; pclose(du); }
        printf("  overlay size on disk: %lld bytes\n", bytes);
    }

    // the gear puppets
    {
        size_t gn;
        uint8_t *gear = out_read(out, "coop_gear.txt", &gn);
        int lines = 0, nw = 0;
        bool gsorted = gear && !strncmp((char *)gear, "SWGEAR-ANDROID 1\n", 17);
        char prev[200] = "";
        for (size_t i = 17; gear && i < gn;) {
            size_t j = i;
            while (j < gn && gear[j] != '\n') j++;
            char cur[200];
            size_t len = j - i < 199 ? j - i : 199;
            memcpy(cur, gear + i, len), cur[len] = 0;
            if (lines && strcmp(prev, cur) >= 0) gsorted = false;
            if (!strncmp(cur, "Dm_CoopW_", 9)) nw++;
            memcpy(prev, cur, len + 1);
            lines++;
            i = j + 1;
        }
        printf("  coop_gear.txt: %d puppets (%d Dm_CoopW_*)\n", lines, nw);
        check("coop_gear.txt header, sorted, unique", gsorted && lines > 100);
        check("gear lists Dm_CoopSword, Dm_CoopGlider, Dm_CoopW_Slate",
              gear && strstr((char *)gear, "Dm_CoopSword\n") && strstr((char *)gear, "Dm_CoopGlider\n") &&
                  strstr((char *)gear, "Dm_CoopW_Slate\n"));
        free(gear);

        size_t szn = 0, sn = 0;
        uint8_t *sz = out_read(out, "romfs/Actor/Pack/Dm_CoopW_Shield_001.sbactorpack", &szn);
        uint8_t *sraw = sz ? yaz0_decompress(sz, szn, &sn) : NULL;
        SarcArchive sp = {0};
        check("Shield_001 pack opens", sraw && sarc_read(sraw, sn, false, &sp));
        printf("  Shield_001 pack: %zu bytes, %d files\n", sn, sp.count);
        check("Shield_001 pack: 5 files incl. DemoDummy.baslist, no player AS, no slot list",
              sp.count == 5 && sarc_find(&sp, "Actor/ASList/DemoDummy.baslist") && !sarc_find(&sp, "Actor/ASList/CoopArmor.baslist"));
        Aamp sk = {0}, sm = {0}, sg = {0};
        check("Shield_001 link parses", aamp_file(&sp, "Actor/ActorLink/Dm_CoopW_Shield_001.bxml", &sk));
        AampObj *t = aamp_obj_get(&sk.root, botw_name_hash("LinkTarget"));
        check("Shield_001 LinkTarget",
              t && !strcmp(pstr(t, "GParamUser") ?: "", "Dm_CoopW_Shield_001") && !strcmp(pstr(t, "ProfileUser") ?: "", "NPC") &&
                  !strcmp(pstr(t, "ModelUser") ?: "", "CoopW_Shield_001") && !strcmp(pstr(t, "ElinkUser") ?: "", "Dummy"));
        printf("  Shield_001 ASUser = %s\n", pstr(t, "ASUser") ?: "?");
        check("Shield_001 ASUser is stole's (not CoopArmor)", t && strcmp(pstr(t, "ASUser") ?: "", "CoopArmor") != 0);
        check("Shield_001 model list parses", aamp_file(&sp, "Actor/ModelList/CoopW_Shield_001.bmodellist", &sm));
        AampList *smd = aamp_list_get(&sm.root, botw_name_hash("ModelData"));
        smd = smd ? aamp_list_get(smd, botw_name_hash("ModelData_0")) : NULL;
        AampList *sun = smd ? aamp_list_get(smd, botw_name_hash("Unit")) : NULL;
        const char *sf = smd ? pstr(aamp_obj_get(smd, botw_name_hash("Base")), "Folder") : NULL;
        const char *su = sun ? pstr(aamp_obj_get(sun, botw_name_hash("Unit_0")), "UnitName") : NULL;
        printf("  Shield_001 model: %s / %s\n", sf ?: "?", su ?: "?");
        check("Shield_001 model = Weapon_Shield_001 entry bfres / mainModel",
              sf && su && !strcmp(sf, "Weapon_Shield_001") && !strcmp(su, "Weapon_Shield_001"));
        check("Shield_001 GParam", aamp_file(&sp, "Actor/GeneralParamList/Dm_CoopW_Shield_001.bgparamlist", &sg) &&
                                        aamp_obj_get(&sg.root, botw_name_hash("Event")) &&
                                        pstr(aamp_obj_get(&sg.root, botw_name_hash("Event")), "VisibleOffActor1") &&
                                        !*pstr(aamp_obj_get(&sg.root, botw_name_hash("Event")), "VisibleOffActor1"));

        size_t gzn = 0, gsn = 0;
        uint8_t *gz = out_read(out, "romfs/Actor/Pack/Dm_CoopGlider.sbactorpack", &gzn);
        uint8_t *graw = gz ? yaz0_decompress(gz, gzn, &gsn) : NULL;
        SarcArchive gp2 = {0};
        check("Glider pack opens", graw && sarc_read(graw, gsn, false, &gp2));
        printf("  Glider pack: %zu bytes, %d files\n", gsn, gp2.count);
        Aamp gk = {0};
        check("Glider link parses", aamp_file(&gp2, "Actor/ActorLink/Dm_CoopGlider.bxml", &gk));
        AampObj *gt = aamp_obj_get(&gk.root, botw_name_hash("LinkTarget"));
        printf("  Glider ModelUser=%s ElinkUser=%s ASUser=%s\n", pstr(gt, "ModelUser") ?: "?", pstr(gt, "ElinkUser") ?: "?",
               pstr(gt, "ASUser") ?: "?");
        check("Glider LinkTarget: GParamUser/ProfileUser set, stole's ModelUser/ElinkUser kept",
              gt && !strcmp(pstr(gt, "GParamUser") ?: "", "Dm_CoopGlider") && !strcmp(pstr(gt, "ProfileUser") ?: "", "NPC") &&
                  strcmp(pstr(gt, "ModelUser") ?: "", "CoopW_Glider") && strcmp(pstr(gt, "ElinkUser") ?: "", "Dummy") != 0);
        check("Glider pack has stole's PlayerStole2.bmodellist and DemoDummy.baslist",
              sarc_find(&gp2, "Actor/ModelList/PlayerStole2.bmodellist") && sarc_find(&gp2, "Actor/ASList/DemoDummy.baslist"));

        // The collision bodies: physics only (no model / AS list), the capsule files made from Mannequin.bphysics
        for (int hb = 0; hb < 2; hb++) {
            const char *bn = hb ? "Dm_CoopHorseBody" : "Dm_CoopBody", *pn2 = hb ? "CoopHorseBody" : "CoopLinkE";
            char rel[128], in_pack[96];
            size_t bzn = 0, bsn = 0;
            snprintf(rel, sizeof rel, "romfs/Actor/Pack/%s.sbactorpack", bn);
            uint8_t *bz = out_read(out, rel, &bzn), *braw = bz ? yaz0_decompress(bz, bzn, &bsn) : NULL;
            SarcArchive bp = {0};
            Aamp bk = {0}, bf = {0};
            bool bo = braw && sarc_read(braw, bsn, false, &bp);
            snprintf(in_pack, sizeof in_pack, "Actor/ActorLink/%s.bxml", bn);
            bool bl = bo && aamp_file(&bp, in_pack, &bk);
            AampObj *bt = bl ? aamp_obj_get(&bk.root, botw_name_hash("LinkTarget")) : NULL;
            snprintf(in_pack, sizeof in_pack, "Actor/Physics/%s.bphysics", pn2);
            bool bph = bo && aamp_file(&bp, in_pack, &bf);
            printf("  %s: %d files, PhysicsUser=%s ModelUser=%s\n", bn, bp.count, pstr(bt, "PhysicsUser") ?: "?", pstr(bt, "ModelUser") ?: "?");
            check(hb ? "horse body pack: physics only, its own bphysics" : "avatar body pack: physics only, its own bphysics",
                  bt && bph && !strcmp(pstr(bt, "PhysicsUser") ?: "", pn2) && !strcmp(pstr(bt, "ModelUser") ?: "", "Dummy") &&
                      !strcmp(pstr(bt, "ASUser") ?: "", "Dummy") && !sarc_find(&bp, "Actor/ModelList/PlayerStole2.bmodellist") &&
                      !sarc_find(&bp, "Actor/ASList/DemoDummy.baslist"));
            AampList *l = bph ? aamp_list_get(&bf.root, botw_name_hash("ParamSet")) : NULL;
            l = l ? aamp_list_get(l, botw_name_hash("RigidBodySet")) : NULL;
            l = l ? aamp_list_get(l, botw_name_hash("RigidBodySet_0")) : NULL;
            l = l ? aamp_list_get(l, botw_name_hash("RigidBody_0")) : NULL;
            AampObj *so = l ? aamp_obj_get(l, botw_name_hash("ShapeParam_0")) : NULL, *bo2 = l ? aamp_obj_get(l, 948250248u) : NULL;
            AampParam *rad = so ? aamp_param_get(so, botw_name_hash("radius")) : NULL, *nav = bo2 ? aamp_param_get(bo2, botw_name_hash("navmesh")) : NULL;
            float rv = 0;
            if (rad && rad->data && rad->size >= 4) memcpy(&rv, rad->data, 4);
            check(hb ? "horse body capsule: radius 0.55, nav mesh off" : "avatar body capsule: radius 0.4, nav mesh off",
                  rad && nav && nav->str && !strcmp(nav->str, "NOT_USE") && rv > (hb ? 0.54f : 0.39f) && rv < (hb ? 0.56f : 0.41f));
            aamp_free(&bk), aamp_free(&bf);
            if (bo) sarc_free(&bp);
            free(braw), free(bz);
        }

        // ActorInfo: Dm_CoopW_* instSize = max(stole, real weapon) x 3; the glider keeps stole's model and elink
        int found = 0, bad = 0, si2 = -1, fx = 0;
        for (int k = 0; acts && k < acts->v.arr.n; k++) {
            BymlNode *x = byml_hash_get(&acts->v.arr.items[k], "name");
            if (x && !strcmp(x->v.str, "Dm_PlayerStole2")) si2 = k;
        }
        BymlNode *stole_e = &acts->v.arr.items[si2];
        for (int i = 0; acts && i < acts->v.arr.n; i++) {
            BymlNode *me2 = &acts->v.arr.items[i];
            BymlNode *nm = byml_hash_get(me2, "name");
            if (nm && !strcmp(nm->v.str, "Dm_CoopBoom")) {  // (the bomb blast: BarrelBomb's own entry)
                found++;
                continue;
            }
            if (!nm || (strncmp(nm->v.str, "Dm_CoopW_", 9) && strncmp(nm->v.str, "Dm_CoopFx", 9) && strcmp(nm->v.str, "Dm_CoopSword") && strcmp(nm->v.str, "Dm_CoopGlider") && strcmp(nm->v.str, "Dm_CoopBody") && strcmp(nm->v.str, "Dm_CoopHorseBody")))
                continue;
            found++;
            bool isfx = !strncmp(nm->v.str, "Dm_CoopFx", 9);
            char real[100];
            if (!strcmp(nm->v.str, "Dm_CoopSword")) snprintf(real, sizeof real, "Weapon_Sword_001");
            else if (!strcmp(nm->v.str, "Dm_CoopW_Slate")) snprintf(real, sizeof real, "Item_Conductor");
            else if (isfx || !strcmp(nm->v.str, "Dm_CoopGlider") || !strcmp(nm->v.str, "Dm_CoopBody") || !strcmp(nm->v.str, "Dm_CoopHorseBody")) real[0] = 0;
            else snprintf(real, sizeof real, "Weapon_%s", nm->v.str + 9);
            int64_t r = 0;
            for (int k = 0; real[0] && k < acts->v.arr.n; k++) {
                BymlNode *x = byml_hash_get(&acts->v.arr.items[k], "name");
                if (x && !strcmp(x->v.str, real)) {
                    BymlNode *in = byml_hash_get(&acts->v.arr.items[k], "instSize");
                    r = in->type == BYML_UINT ? (int64_t)in->v.u : (int64_t)in->v.i;
                }
            }
            BymlNode *sn2 = byml_hash_get(stole_e, "instSize"), *mine = byml_hash_get(me2, "instSize");
            int64_t s = sn2->type == BYML_UINT ? (int64_t)sn2->v.u : (int64_t)sn2->v.i;
            int64_t m = mine->type == BYML_UINT ? (int64_t)mine->v.u : (int64_t)mine->v.i;
            if (m != (r > s ? r : s) * 3 || strcmp(byml_hash_get(me2, "profile")->v.str, "NPC")) bad++;
            BymlNode *tr = byml_hash_get(me2, "traverseDist");
            if (!tr || tr->type != BYML_FLOAT || tr->v.f != 99999.0f) bad++;
            if (isfx || !strcmp(nm->v.str, "Dm_CoopGlider") || !strcmp(nm->v.str, "Dm_CoopBody") || !strcmp(nm->v.str, "Dm_CoopHorseBody")) {  // (the bodies and emitters keep stole's entry too)
                if (!byml_hash_get(me2, "elink") ||
                    strcmp(byml_hash_get(me2, "bfres")->v.str, byml_hash_get(stole_e, "bfres")->v.str))
                    bad++;
            } else if (byml_hash_get(me2, "elink")) {  // (melee weapons keep theirs: trails, flames; arrows and bombs too)
                const char *w = nm->v.str + 9;
                if (strncmp(w, "Sword_", 6) && strncmp(w, "Lsword_", 7) && strncmp(w, "Spear_", 6) && !strstr(w, "Arrow") && strncmp(w, "RemoteBomb", 10)) bad++;
                else fx++;
            }
            uint32_t c = botw_name_hash(nm->v.str);
            bool in_h = false;
            for (int k = 0; k < hs->v.arr.n; k++) {
                BymlNode *h = &hs->v.arr.items[k];
                if ((h->type == BYML_UINT ? h->v.u : (uint32_t)h->v.i) == c) in_h = true;
            }
            if (!in_h) bad++;
        }
        printf("  ActorInfo gear entries: %d (bad %d, %d with an effect set)\n", found, bad, fx);
        check("melee weapons keep their effect set", fx > 50);
        check("ActorInfo has an entry per gear puppet with right fields", found == lines && bad == 0);
        aamp_free(&sk), aamp_free(&sm), aamp_free(&sg), aamp_free(&gk);
        sarc_free(&sp), sarc_free(&gp2), free(sraw), free(sz), free(graw), free(gz);
        char cmd[1400];
        snprintf(cmd, sizeof cmd, "du -sb '%s' | cut -f1", out);
        FILE *du = popen(cmd, "r");
        long long bytes = 0;
        if (du) { if (fscanf(du, "%lld", &bytes) != 1) bytes = -1; pclose(du); }
        printf("  overlay size on disk (with gear): %lld bytes\n", bytes);
    }

    // p7-1: (1) the effect emitters, (2) the arrows' and bombs' effect sets, (3) the weapons' own AS lists, (4) the weapons without a mainModel
    {
        size_t gn = 0;
        uint8_t *gear = out_read(out, "coop_gear.txt", &gn);
        char *gtxt = gear ? realloc(gear, gn + 1) : NULL;  // (NUL-terminated: the lines are searched as strings)
        if (gtxt) gtxt[gn] = 0;
        // (1)
        static const char *const fxn[][3] = {{"Dm_CoopFxBomb", "Bomb", "RemoteBomb"}, {"Dm_CoopFxBeam", "PlayerBeam", "PlayerBeam"}, {"Dm_CoopFxSign", "Chemical", "Chemical"}};
        for (int k = 0; k < 3; k++) {
            uint8_t *fr = NULL;
            SarcArchive fp = {0};
            bool fo = open_pack(out, "romfs", fxn[k][0], &fr, &fp);
            Aamp fl = {0}, fg = {0};
            char in_pack[128];
            snprintf(in_pack, sizeof in_pack, "Actor/ActorLink/%s.bxml", fxn[k][0]);
            bool lok = fo && aamp_file(&fp, in_pack, &fl);
            AampObj *ft = lok ? aamp_obj_get(&fl.root, botw_name_hash("LinkTarget")) : NULL;
            snprintf(in_pack, sizeof in_pack, "Actor/GeneralParamList/%s.bgparamlist", fxn[k][0]);
            bool gok = fo && aamp_file(&fp, in_pack, &fg);
            bool nophys = fo, nomodel = fo;
            for (int i = 0; fo && i < fp.count; i++) {
                if (!strncmp(fp.files[i].name, "Actor/Physics/", 14) || !strncmp(fp.files[i].name, "Physics/", 8)) nophys = false;
                if (!strncmp(fp.files[i].name, "Actor/ModelList/", 16) || !strncmp(fp.files[i].name, "Actor/AS/", 9)) nomodel = false;
            }
            printf("  %s: %d files, Model=%s Elink=%s Slink=%s AS=%s\n", fxn[k][0], fp.count, pstr(ft, "ModelUser") ?: "?",
                   pstr(ft, "ElinkUser") ?: "?", pstr(ft, "SlinkUser") ?: "?", pstr(ft, "ASUser") ?: "?");
            check("emitter pack: Dummy model / AS, its elink / slink, NPC, no physics / model list / AS files",
                  ft && gok && !strcmp(pstr(ft, "GParamUser") ?: "", fxn[k][0]) && !strcmp(pstr(ft, "ProfileUser") ?: "", "NPC") &&
                      !strcmp(pstr(ft, "ModelUser") ?: "", "Dummy") && !strcmp(pstr(ft, "ASUser") ?: "", "Dummy") &&
                      !strcmp(pstr(ft, "ElinkUser") ?: "", fxn[k][1]) && !strcmp(pstr(ft, "SlinkUser") ?: "", fxn[k][2]) && nophys && nomodel &&
                      sarc_find(&fp, "Actor/AIProgram/DemoDummy.baiprog"));
            const char *ee = entry_str(acts, fxn[k][0], "elink"), *es = entry_str(acts, fxn[k][0], "slink");
            check("emitter ActorInfo entry: elink / slink, NPC", ee && es && !strcmp(ee, fxn[k][1]) && !strcmp(es, fxn[k][2]) &&
                                                                    !strcmp(entry_str(acts, fxn[k][0], "profile") ?: "", "NPC"));
            char line[128];
            snprintf(line, sizeof line, "\n%s\n", fxn[k][0]);
            check("emitter listed in coop_gear.txt", gtxt && strstr(gtxt, line));
            uint32_t want = 0;
            char rn[160];
            snprintf(rn, sizeof rn, "Actor/Pack/%s.bactorpack", fxn[k][0]);
            check("emitter has its RSTB entry", rstb_get(&rs, rn, &want) && want > 0x10000);
            if (lok) aamp_free(&fl);
            if (gok) aamp_free(&fg);
            if (fo) sarc_free(&fp);
            free(fr);
        }
        // (2)
        static const char *const efx[][2] = {{"Dm_CoopW_NormalArrow", "NormalArrow"}, {"Dm_CoopW_BombArrow_A", "BombArrow_A"},
                                              {"Dm_CoopW_AncientArrow", "AncientArrow"}, {"Dm_CoopW_FireArrow", "FireArrow"},
                                              {"Dm_CoopW_IceArrow", "IceArrow"}, {"Dm_CoopW_ElectricArrow", "ElectricArrow"},
                                              {"Dm_CoopW_RemoteBomb", "RemoteBomb"}, {"Dm_CoopW_RemoteBombCube", "RemoteBombCube"}};
        bool efx_ok = true;
        for (size_t k = 0; k < sizeof efx / sizeof efx[0]; k++) {
            const char *re = entry_str(acts, efx[k][1], "elink"), *rsl = entry_str(acts, efx[k][1], "slink");
            const char *pe = entry_str(acts, efx[k][0], "elink"), *ps = entry_str(acts, efx[k][0], "slink");
            uint8_t *pr = NULL;
            SarcArchive pp2 = {0};
            Aamp pl2 = {0};
            char in_pack[128];
            snprintf(in_pack, sizeof in_pack, "Actor/ActorLink/%s.bxml", efx[k][0]);
            bool po = open_pack(out, "romfs", efx[k][0], &pr, &pp2) && aamp_file(&pp2, in_pack, &pl2);
            AampObj *pt = po ? aamp_obj_get(&pl2.root, botw_name_hash("LinkTarget")) : NULL;
            bool good = re && rsl && pe && ps && !strcmp(re, pe) && !strcmp(rsl, ps) && pt && !strcmp(pstr(pt, "ElinkUser") ?: "", re) &&
                        !strcmp(pstr(pt, "SlinkUser") ?: "", rsl);
            printf("  %s: elink %s slink %s (real %s / %s)\n", efx[k][0], pe ?: "-", ps ?: "-", re ?: "-", rsl ?: "-");
            if (!good) efx_ok = false;
            if (po) aamp_free(&pl2), sarc_free(&pp2);
            free(pr);
        }
        check("arrow / bomb puppets keep their real actor's elink / slink (ActorInfo and ActorLink)", efx_ok);

        // (3) coop_weapon_as.txt and the puppets it names
        size_t wn = 0;
        uint8_t *wraw = out_read(out, "coop_weapon_as.txt", &wn);
        char *wtxt = wraw ? realloc(wraw, wn + 1) : NULL;
        if (wtxt) wtxt[wn] = 0;
        int wlines = 0, wbad = 0, w_longest = 0;
        bool has070 = false, has033 = false, has014 = false;
        for (char *ln = wtxt; ln && *ln;) {
            char *nl = strchr(ln, '\n');
            if (!nl) { wbad++; break; }
            *nl = 0;
            char *sp = strchr(ln, ' ');
            if (!sp) { wbad++; ln = nl + 1; continue; }
            *sp = 0;
            const char *real_name = ln;
            char pn[128];
            snprintf(pn, sizeof pn, "Dm_CoopW_%s", real_name + 7);
            uint8_t *pr = NULL, *rr = NULL;
            SarcArchive pp2 = {0}, rp2 = {0};
            Aamp pl2 = {0}, al2 = {0};
            bool po = strncmp(real_name, "Weapon_", 7) == 0 && open_pack(out, "romfs", pn, &pr, &pp2);
            bool ro = po && open_pack(root, "", real_name, &rr, &rp2);
            char in_pack[160];
            snprintf(in_pack, sizeof in_pack, "Actor/ActorLink/%s.bxml", pn);
            bool lok = po && aamp_file(&pp2, in_pack, &pl2);
            AampObj *pt = lok ? aamp_obj_get(&pl2.root, botw_name_hash("LinkTarget")) : NULL;
            const char *user = pt ? pstr(pt, "ASUser") : NULL;
            snprintf(in_pack, sizeof in_pack, "Actor/ASList/%s.baslist", user ?: "?");
            SarcFile *pbl = po ? sarc_find(&pp2, in_pack) : NULL, *rbl = ro ? sarc_find(&rp2, in_pack) : NULL;
            bool good = lok && ro && user && strcmp(user, "Dummy") && pbl && rbl && pbl->size == rbl->size && !memcmp(pbl->data, rbl->data, pbl->size);
            // the list's names in order = the line's names; every AS file of the real pack is in the puppet unchanged
            if (good && aamp_read(pbl->data, pbl->size, &al2)) {
                AampList *defs = aamp_list_get(&al2.root, botw_name_hash("ASDefines"));
                char *p2 = sp + 1;
                for (int k = 0; good && defs && k < defs->nobjs; k++) {
                    char key[32];
                    snprintf(key, sizeof key, "ASDefine_%d", k);
                    const char *nm = pstr(aamp_obj_get(defs, botw_name_hash(key)), "Name");
                    size_t l = nm ? strlen(nm) : 0;
                    if (!nm || strncmp(p2, nm, l) || (p2[l] != ' ' && p2[l] != 0)) good = false;
                    else p2 += l + (p2[l] == ' ');
                }
                if (!defs || !defs->nobjs || *p2) good = false;
                if (defs && defs->nobjs > w_longest) w_longest = defs->nobjs;
                aamp_free(&al2);
            } else good = false;
            for (int k = 0; good && k < rp2.count; k++) {
                if (strncmp(rp2.files[k].name, "Actor/AS/", 9)) continue;
                SarcFile *c = sarc_find(&pp2, rp2.files[k].name);
                if (!c || c->size != rp2.files[k].size || memcmp(c->data, rp2.files[k].data, c->size)) good = false;
            }
            if (!good) { wbad++; printf("  coop_weapon_as: bad line for %s\n", real_name); }
            wlines++;
            has070 |= !strcmp(real_name, "Weapon_Sword_070");
            has033 |= !strcmp(real_name, "Weapon_Sword_033");
            has014 |= !strcmp(real_name, "Weapon_Sword_014");
            if (lok) aamp_free(&pl2);
            if (po) sarc_free(&pp2);
            if (ro) sarc_free(&rp2);
            free(pr), free(rr);
            ln = nl + 1;
        }
        printf("  coop_weapon_as.txt: %d puppets with an AS list (longest list %d)\n", wlines, w_longest);
        check("coop_weapon_as.txt: each puppet's ASUser / list / AS files are the real weapon's, the line has the list's names in order",
              wtxt && wlines > 10 && wbad == 0);
        check("AS lists of Weapon_Sword_070, _033 and _014 kept", has070 && has033 && has014);
        {
            // (the text above was cut at the first space of each line; read it again for the exact lines)
            size_t wn2 = 0;
            uint8_t *w2 = out_read(out, "coop_weapon_as.txt", &wn2);
            char *t2 = w2 ? realloc(w2, wn2 + 1) : NULL;
            if (t2) t2[wn2] = 0;
            check("exact lines: Weapon_Sword_070 and Weapon_Sword_033",
                  t2 && strstr(t2, "Weapon_Sword_033 ChemCharge ChemFull\n") &&
                      strstr(t2, "Weapon_Sword_070 OffTrueForm OnTrueForm\n") && strstr(t2, "Weapon_Sword_014 AttackLeft "));
            // a weapon with the empty list stays as it was: DemoDummy, no AS files
            uint8_t *pr = NULL;
            SarcArchive pp2 = {0};
            bool po = open_pack(out, "romfs", "Dm_CoopW_Sword_001", &pr, &pp2);
            Aamp pl2 = {0};
            bool lok = po && aamp_file(&pp2, "Actor/ActorLink/Dm_CoopW_Sword_001.bxml", &pl2);
            AampObj *pt = lok ? aamp_obj_get(&pl2.root, botw_name_hash("LinkTarget")) : NULL;
            bool noas = po;
            for (int i = 0; po && i < pp2.count; i++)
                if (!strncmp(pp2.files[i].name, "Actor/AS/", 9)) noas = false;
            check("Weapon_Sword_001 (EquipItemCommon, no AS) stays DemoDummy and out of coop_weapon_as.txt",
                  pt && noas && !strcmp(pstr(pt, "ASUser") ?: "", "DemoDummy") && t2 && !strstr(t2, "Weapon_Sword_001 ") && !strstr(t2, "\nWeapon_Sword_001"));
            if (lok) aamp_free(&pl2);
            if (po) sarc_free(&pp2);
            free(pr), free(t2);
        }
        free(wtxt);

        // (4) every Weapon_(Sword|Lsword|Spear|Shield|Bow)_NNN of ActorInfo with a model has a puppet; the amiibo ones have no mainModel
        {
            static const char *const kinds[] = {"Sword_", "Lsword_", "Spear_", "Shield_", "Bow_"};
            int total = 0, with_model = 0, listed = 0, no_unit = 0, nounit_ok = 0, nomodel = 0;
            char nomodel_names[256] = "";
            for (int i = 0; acts && i < acts->v.arr.n; i++) {
                BymlNode *a = &acts->v.arr.items[i];
                BymlNode *nn = byml_hash_get(a, "name");
                const char *nm = nn && nn->type == BYML_STRING ? nn->v.str : "";
                bool wk = false;
                for (int k = 0; k < 5 && !strncmp(nm, "Weapon_", 7); k++) {
                    size_t kl = strlen(kinds[k]);
                    if (strncmp(nm + 7, kinds[k], kl)) continue;
                    const char *d = nm + 7 + kl;
                    wk = *d != 0;
                    for (; *d; d++) wk = wk && *d >= '0' && *d <= '9';
                }
                if (!wk) continue;
                total++;
                const char *bf = entry_str(acts, nm, "bfres"), *mm = entry_str(acts, nm, "mainModel");
                char pn[128], line[160];
                snprintf(pn, sizeof pn, "Dm_CoopW_%s", nm + 7);
                snprintf(line, sizeof line, "\n%s\n", pn);
                bool has_entry = entry_exists(acts, pn), has_list = gtxt && strstr(gtxt, line);
                uint8_t *pr = NULL;
                bool has_pack = false;
                {
                    SarcArchive pp2 = {0};
                    has_pack = open_pack(out, "romfs", pn, &pr, &pp2);
                    if (has_pack && (!bf || !*bf)) has_pack = false;
                    if (has_pack && (!mm || !*mm)) {  // the amiibo weapons: folder only, no Unit list, as the real model list
                        no_unit++;
                        uint8_t *rr = NULL;
                        SarcArchive rp2 = {0};
                        Aamp pm = {0}, rm = {0};
                        char mlp[200];
                        snprintf(mlp, sizeof mlp, "Actor/ModelList/CoopW_%s.bmodellist", nm + 7);
                        bool pk = aamp_file(&pp2, mlp, &pm);
                        AampList *pmd = pk ? aamp_list_get(&pm.root, botw_name_hash("ModelData")) : NULL;
                        pmd = pmd ? aamp_list_get(pmd, botw_name_hash("ModelData_0")) : NULL;
                        const char *pf = pmd ? pstr(aamp_obj_get(pmd, botw_name_hash("Base")), "Folder") : NULL;
                        bool pun = pmd && aamp_list_get(pmd, botw_name_hash("Unit")) == NULL;
                        bool rk = open_pack(root, "", nm, &rr, &rp2);
                        snprintf(mlp, sizeof mlp, "Actor/ModelList/%s.bmodellist", nm);
                        bool rkm = rk && aamp_file(&rp2, mlp, &rm);
                        AampList *rmd = rkm ? aamp_list_get(&rm.root, botw_name_hash("ModelData")) : NULL;
                        rmd = rmd ? aamp_list_get(rmd, botw_name_hash("ModelData_0")) : NULL;
                        const char *rf = rmd ? pstr(aamp_obj_get(rmd, botw_name_hash("Base")), "Folder") : NULL;
                        bool run = rmd && aamp_list_get(rmd, botw_name_hash("Unit")) == NULL;
                        if (pf && pun && (!rk || (rf && run && !strcmp(rf, pf) && !strcmp(pf, bf)))) nounit_ok++;
                        else printf("  no-unit puppet %s wrong (folder %s, real folder %s)\n", pn, pf ?: "?", rf ?: "?");
                        if (pk) aamp_free(&pm);
                        if (rkm) aamp_free(&rm);
                        if (rk) sarc_free(&rp2);
                        free(rr);
                    }
                    if (has_pack) sarc_free(&pp2);
                }
                free(pr);
                if (bf && *bf) {
                    with_model++;
                    if (has_pack && has_entry && has_list) listed++;
                    else printf("  weapon %s has a model (bfres %s) but no complete puppet\n", nm, bf);
                } else {
                    nomodel++;
                    if (strlen(nomodel_names) + strlen(nm) + 2 < sizeof nomodel_names) strcat(strcat(nomodel_names, nm), " ");
                    if (has_pack || has_entry || has_list) listed = -1000;  // (a puppet without a model)
                }
            }
            printf("  weapons in ActorInfo: %d, with a model %d (puppets %d, %d without mainModel), without a model %d: %s\n", total, with_model,
                   listed, no_unit, nomodel, nomodel_names);
            check("every weapon / shield / bow with a model has a puppet (pack, ActorInfo entry, coop_gear.txt); none without one", total > 150 && listed == with_model);
            check("weapons without mainModel (Weapon_Sword_014 ...): model folder alone, no Unit list, as their own model list", no_unit >= 10 && nounit_ok == no_unit);
            char l14[] = "\nDm_CoopW_Sword_014\n";
            check("Dm_CoopW_Sword_014 exists and is listed", gtxt && strstr(gtxt, l14) && entry_exists(acts, "Dm_CoopW_Sword_014"));
        }
        free(gtxt);
    }

    // idempotent
    check("second build ok", coop_overlay_build(rom_read, (void *)root, out, why, sizeof why));
    size_t zn2;
    uint8_t *z2 = out_read(out, "romfs/Actor/Pack/Dm_CoopLinkE.sbactorpack", &zn2);
    size_t in2;
    uint8_t *i2 = out_read(out, "romfs/Actor/ActorInfo.product.byml", &in2);
    size_t rn2;
    uint8_t *r2 = out_read(out, "romfs/System/Resource/ResourceSizeTable.product.rsizetable", &rn2);
    check("second build identical", z2 && i2 && r2 && zn2 == zn && !memcmp(z2, z, zn) && in2 == izn && !memcmp(i2, iraw, izn) &&
                                        rn2 == rzn && !memcmp(r2, rraw, rzn) && coop_overlay_ready(out));

    // a failing read leaves the overlay not ready
    check("failing read reports why and is not ready", !coop_overlay_build(rom_read, (void *)"/nonexistent", out, why, sizeof why) &&
                                                          why[0] && !coop_overlay_ready(out));
    printf("  why: %s\n", why);

    free(z2), free(i2), free(r2), free(ver), free(tree);
    rstb_free(&rs), free(rraw), byml_free(&info), free(iraw);
    aamp_free(&link), aamp_free(&gp), aamp_free(&ml), aamp_free(&al), aamp_free(&bas), aamp_free(&pl), aamp_free(&orig_as);
    sarc_free(&pack), free(raw), free(z), sarc_free(&player), free(player_raw), sarc_free(&ta), free(title);
    printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail != 0;
}
