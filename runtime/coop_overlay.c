// Co-op RomFS overlay builder: see coop_overlay.h. Port of the Dm_CoopLinkE variant of SavageWind-Coop's
// Co-op/build_overlay.py (MIT): make_pack(), the ActorInfo entry and the ResourceSizeTable rule of runtime/services/fs.c.
#include "coop_overlay.h"

#include "botw_formats.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define ACTOR_NAME "Dm_CoopLinkE"
#define MODEL_USER "CoopLink"
#define HEAP_SCALE 3
#define PLAYER_MODELLIST_SLOTS 4041283375u  // raw AAMP name hash of the multi-slot blending list in Player_Link.bmodellist

// Single-clip AS for the avatar (AS name, clip in Player_Animation); build_overlay.py COOP_CLIPS, protocols 14 to 81.
static const struct { const char *as_name, *clip; } COOP_CLIPS[] = {
    {"CoopWait", "Nml_Wait"}, {"CoopWalk", "Nml_Move_Walk"}, {"CoopRun", "Nml_Move_Run"},
    {"CoopDash", "Nml_Move_Dash"}, {"CoopJump", "Nml_Wait_Jump"}, {"CoopFall", "Fall"},
    {"CoopGlide", "Float_Float_F"}, {"CoopSwimWait", "Swim_Wait"}, {"CoopSwim", "Swim_Move_Slow_F"},
    {"CoopSwimFast", "Swim_Move_Dash"}, {"CoopClimbWait", "Climb_Wall_Wait_FootL"},
    {"CoopClimb", "Climb_Wall_Move_U"}, {"CoopCut1", "Sword_Attack_S1"}, {"CoopCut2", "Sword_Attack_S2"},
    {"CoopCut3", "Sword_Attack_S3"}, {"CoopCutFinish", "Sword_Attack_SF"}, {"CoopCutDash", "Sword_Attack_Dash"},
    {"CoopCutSpin", "Sword_Attack_Charge"}, {"CoopSquatWait", "Squat_Wait_FootL"},
    {"CoopSquatMove", "Squat_Move_Walk"}, {"CoopGuard", "Shield_Guard_Wait"}, {"CoopBow", "Bow_Attack_Charge"},
    {"CoopHorseWait", "Horse_Wait"}, {"CoopHorseRun", "Horse_Move_Gear_2"}, {"CoopClimbDown", "Climb_Wall_Move_D"},
    {"CoopClimbLeft", "Climb_Wall_Move_L"}, {"CoopClimbRight", "Climb_Wall_Move_R"},
    {"CoopLsword1", "Lsword_Attack_S1"}, {"CoopLswordFinish", "Lsword_Attack_SF"}, {"CoopSpear1", "Spear_Attack_S1"},
    {"CoopSpearFinish", "Spear_Attack_SF"}, {"CoopGuardJust", "Shield_Guard_Just"},
    {"CoopBackJump", "A_Pose_Lsword_BackJump"}, {"CoopSideHop", "A_Pose_Lsword_Step"},
    {"CoopLand", "A_Pose_Sword_Land"}, {"CoopDamage", "Nml_Damage_L_B"}, {"CoopBowShoot", "Bow_Attack_Shoot"},
    {"CoopDie", "Nml_Die"}, {"CoopLswordSpin", "Lsword_Attack_Charge"}, {"CoopSpearRush", "Spear_Attack_Charge_Rush"},
    {"CoopThrowAim", "Sword_Throw_Charge_Wait"}, {"CoopThrow", "Sword_Throw_Throw"},
    {"CoopLswordThrowAim", "Lsword_Throw_Charge_Wait"}, {"CoopLswordThrow", "Lsword_Throw_Throw"},
    {"CoopSpearThrowAim", "Spear_Throw_Charge_Wait"}, {"CoopSpearThrow", "Spear_Throw_Throw"},
    {"CoopCarry", "Lift_Up_Barrel"}, {"CoopCarryThrow", "Lift_Throw_Barrel"}, {"CoopSurf", "Shield_Board_Go2"},
    {"CoopSurfAir", "Shield_Board_Fall_Loop"}, {"CoopSurfJump", "Shield_Board_Jump"},
    {"CoopSurfLand", "Shield_Board_Land"}, {"CoopSurfOn", "Shield_Board_ON"}, {"CoopSurfOff", "Shield_Board_OFF"},
    {"CoopSurfStagger", "Shield_Board_Stagger_Slope_0"}, {"CoopLadderWait", "Ladder_Wait_FootL"},
    {"CoopLadderUp", "Ladder_Up_FootR"}, {"CoopLadderDown", "Ladder_Down"}, {"CoopSlide", "Slide_F_50"},
    {"CoopRolldown", "Rolldown"}, {"CoopClimbDash", "Wall_Dash_FootL"}, {"CoopPush", "Push_Roll_Walk_ShoulderL"},
    {"CoopTired", "Nml_Tired_Wait"}, {"CoopBrake", "Nml_Move_Run_Brake_FootL"}, {"CoopGet", "Nml_Get"},
    {"CoopChestKick", "Demo_Get_Kick_TreasureBox"}, {"CoopChestOpen", "Demo_Get_Unlock_Treasurebox"},
    {"CoopSlateSet", "Demo_Common_SheikPad_Set_St"}, {"CoopSlateLook", "Demo_Common_SheikPad_LookPad"},
    {"CoopSlateTouch", "Demo_Common_SheikPad_Touch"}, {"CoopSlateDownload", "Demo_Common_SheikPad_DownLoad_Ready_St"},
    {"CoopSlateWaist", "Demo_Common_SheikPad_LookWaist"}, {"CoopCookGood", "Demo_Get_Cooking_Good_Loop"},
    {"CoopCookBad", "Demo_Get_Cooking_Bad_Loop"}, {"CoopLookAround", "Nml_Lookaround"}, {"CoopDive", "Swim_Dive_St"},
    {"CoopRuneAim", "Item_IceMaker_Ready"}, {"CoopBombReady", "Item_Bomb_Ready"}, {"CoopMagne", "MagneCatch_Wait"},
    {"CoopScope", "Item_Scope_Ready"}, {"CoopEquipOn", "Equip_Sword_On_Natural"},
    {"CoopEquipOff", "Equip_Sword_Off_Natural"}, {"CoopWhistle", "Horse_Call"}, {"CoopTalk", "Nml_Talk"},
    {"CoopTalking", "Nml_Talk_Talk_L"}, {"CoopTalkShow", "Nml_Talk_Weapon_Show_Sword"},
    {"CoopTalkSlate", "Nml_Talk_SheikPad_Show_On"}, {"CoopHorseSoothe", "Horse_Move_Soothe"},
    {"CoopHorseRodeo", "Horse_Rodeo"}, {"CoopWakeboard", "WakeBoard_Normal"}, {"CoopWakeboardAir", "WakeBoard_Air"},
    {"CoopFreeze", "Nml_Damage_Freeze"}, {"CoopUnsteady", "Nml_Wait_Unsteady"},
    {"CoopWaterfall", "Swim_Waterfall_Up"}, {"CoopClimbSlip", "Climb_Slip_FootR"},
    {"CoopTalkHello", "Nml_Talk_Hello"}, {"CoopTalkYes", "Nml_Talk_Yes"}, {"CoopTalkSurprise", "Nml_Talk_Surprise"},
    {"CoopTalkEmbarrass", "Nml_Talk_Embarrass"}, {"CoopTalkHandover", "Nml_Talk_HoldOut"},
    {"CoopDoorPush", "Door_Push_R"}, {"CoopDoorSlide", "Door_Slide_R"},
    {"CoopMount", "Horse_Rideon_WaitHorse_Ed_R90"}, {"CoopDismount", "Horse_Dismount_R90"},
    {"CoopHorseJump", "Horse_Jump_Gear_3"}, {"CoopWarp", "Demo_Warp_Nml"}, {"CoopFreezeBreak", "Freeze_Break"},
    {"CoopLandDamage", "Nml_Damage_Land"}, {"CoopStandup", "Nml_Damage_L_F_Standup"},
    {"CoopGuardBreak", "Shield_Guard_Break"}, {"CoopGuardHit", "Shield_Guard_Hit"}, {"CoopSwimDie", "Swim_Die"},
    {"CoopSwimJump", "Swim_Jump_St"}, {"CoopSwimAttack", "Swim_Attack"}, {"CoopClimbJump", "Climb_Wall_Jump_U_FootR"},
    {"CoopClimbEdge", "Climb_Wall_Ed_Edge_L"}, {"CoopParaOn", "Equip_Float_On"}, {"CoopStagger", "Nml_Stagger_U"},
    {"CoopIdleSleepy", "Random_Nml_Wait_Nemui"}, {"CoopIdleRelax", "Random_Nml_Wait_RelaxUpper"},
    {"CoopIdleFlex", "Random_Nml_Wait_Kinnikujiman"}, {"CoopIdleWipe", "Random_Squat_Wait_WipeHand_FootL"},
    {"CoopColdFidget", "Nml_Cold_Wait_Random"}, {"CoopHotFidget", "Nml_Hot_Wait_Random"},
    {"CoopColdWait", "Nml_Cold_Wait"}, {"CoopHotWait", "Nml_Hot_Wait"}, {"CoopLockonWait", "Nml_LockonBattle_Wait"},
    {"CoopHurtWait", "Nml_Damage_Wait"}, {"CoopLockonSword", "Sword_Lockon_Wait"},
    {"CoopLockonLsword", "Lsword_Lockon_Wait"}, {"CoopLockonSpear", "Spear_Lockon_Wait"},
    {"CoopArmSword", "A_Pose_Sword_Wait"}, {"CoopArmLsword", "A_Pose_Lsword_Wait"},
    {"CoopArmSpear", "A_Pose_Spear_Wait"}, {"CoopArmBow", "A_Pose_Bow_Wait"},
    {"CoopCutJumpLoop", "Sword_Attack_Jump_Loop"}, {"CoopCutFall", "Sword_Attack_Fall"},
    {"CoopCutHorseCharge", "Sword_Charge_Horse_Wait"}, {"CoopSelfie", "SelfCameraPose_RaiseHandL"},
    {"CoopDemoLookaround", "Nml_Lookaround"}, {"CoopCutJumpSt", "Sword_Attack_Jump_F_St"},
    {"CoopCutJumpLand", "Sword_Attack_Jump_F_Ed"}, {"CoopCutFallLand", "Sword_Attack_Fall_Ed"},
    {"CoopCutHorse", "Sword_Attack_Horse_R"}, {"CoopHorseCrash", "Horse_Crash"}, {"CoopHorseSlip", "Horse_Move_Slip"},
    {"CoopHorseCourbette", "Horse_Courbette_Gear_3"}, {"CoopHorseDead", "Nml_Die_Horse_R"},
    {"CoopHorseSpur", "Horse_Move_Gear_3_Go"}, {"CoopGrabPut", "Lift_Put_Rock"}, {"CoopParaOff", "Equip_Float_Off"},
    {"CoopLiftPutPouch", "Demo_Lift_Put_Pouch_L"}, {"CoopClimbTreeTop", "Climb_Tree_Top_Sharp_FootL"},
    {"CoopClimbTreeEd", "Climb_Tree_Ed_Sharp"}, {"CoopClimbTreeTurn", "Climb_Tree_Turn_Sharp_R0_FootLtoR"},
    {"CoopGroundDownWall", "Climb_Wall_DownToWall"}, {"CoopLadderJump", "Ladder_Jump_FootL"},
    {"CoopLadderToClimb", "Climb_Wall_Jump_L_FootL"}, {"CoopWallOff", "Climb_Wall_Off_Tired_FootL"},
    {"CoopWallOffSquat", "Climb_WallOff_ToSquat_FootL"}, {"CoopMasterDead", "MasterSwordDead"},
    {"CoopTurn", "Nml_Move_Run_Brake_FootL"}, {"CoopTurnLockon", "Nml_Lockon_Turn_R"},
    {"CoopDemoTurn", "Demo_Turn_Wait90R"}, {"CoopEquipNg", "Equip_Empty_On_Natural"},
    {"CoopBowReload", "Bow_Attack_Load"}, {"CoopThrowCatch", "Sword_Throw_Catch"}, {"CoopItemLOn", "Equip_Item_L_On"},
    {"CoopItemLOff", "Equip_Item_L_Off"}, {"CoopCutJumpLoopLsword", "Lsword_Attack_Jump_Loop"},
    {"CoopCutJumpLoopSpear", "Spear_Attack_Jump_D30"}, {"CoopCutFallLsword", "Lsword_Attack_Jump_Loop"},
    {"CoopCutFallSpear", "Spear_Attack_Fall"}, {"CoopCutHorseChargeLsword", "Lsword_Charge_Horse_Wait"},
    {"CoopCutHorseChargeSpear", "Spear_Charge_Horse_Wait"}, {"CoopSelfieLsword", "SelfCameraPose_Lsword"},
    {"CoopSelfieSpear", "SelfCameraPose_Spear"}, {"CoopCutJumpStLsword", "Lsword_Attack_Jump"},
    {"CoopCutJumpStSpear", "Spear_Attack_Jump_D60"}, {"CoopCutJumpLandLsword", "Lsword_Attack_Jump_Land"},
    {"CoopCutJumpLandSpear", "Spear_Attack_Jump_F_Ed"}, {"CoopCutFallLandLsword", "Lsword_Attack_Jump_Land"},
    {"CoopCutFallLandSpear", "Spear_Attack_Fall_Ed"}, {"CoopCutHorseLsword", "Lsword_Attack_Horse_R"},
    {"CoopCutHorseSpear", "Spear_Attack_Horse_R30"}, {"CoopLswordThrowCatch", "Lsword_Throw_Catch"},
    {"CoopEatFood", "Eat_OneHand_R"}, {"CoopEatDish", "Eat_Normal"}, {"CoopEatSkewer", "Eat_BBQ"},
    {"CoopEatBizarre", "Eat_LookBad"}, {"CoopEatHard", "Eat_Hard"}, {"CoopEatDrink", "Eat_Drink"},
    {"CoopEatFairy", "Eat_Fairy"},
};
#define N_CLIPS (sizeof COOP_CLIPS / sizeof COOP_CLIPS[0])

typedef struct {
    char *why;
    size_t why_size;
} Err;

static bool fail(Err *e, const char *fmt, ...) {
    if (e->why && e->why_size) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(e->why, e->why_size, fmt, ap);
        va_end(ap);
    }
    return false;
}

// ------------------------------------------------------------------ files
static bool mkdir_p(const char *dir) {
    char tmp[1024];
    size_t n = strlen(dir);
    if (!n || n >= sizeof tmp) return false;
    memcpy(tmp, dir, n + 1);
    for (size_t i = 1; i <= n; i++) {
        if (tmp[i] == '/' || tmp[i] == 0) {
            char c = tmp[i];
            tmp[i] = 0;
            if (mkdir(tmp, 0777) && errno != EEXIST) {
                struct stat sb;
                if (stat(tmp, &sb) || !S_ISDIR(sb.st_mode)) return false;
            }
            tmp[i] = c;
        }
    }
    return true;
}

// Writes dir/rel through name.tmp + rename; makes the folders.
static bool write_file(Err *e, const char *dir, const char *rel, const uint8_t *d, size_t n) {
    char path[1100], tmp[1110];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    char *slash = strrchr(path, '/');
    if (slash) {
        *slash = 0;
        if (!mkdir_p(path)) return fail(e, "cannot create folder %s", path);
        *slash = '/';
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return fail(e, "cannot write %s", tmp);
    bool ok = (n == 0 || fwrite(d, 1, n, f) == n);
    ok = (fclose(f) == 0) && ok;
    if (!ok) {
        remove(tmp);
        return fail(e, "write failed for %s", tmp);
    }
    if (rename(tmp, path)) {
        remove(tmp);
        return fail(e, "cannot rename %s", tmp);
    }
    return true;
}

static bool file_exists(const char *dir, const char *rel) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    struct stat sb;
    return stat(path, &sb) == 0 && S_ISREG(sb.st_mode);
}

#define F_PACK "romfs/Actor/Pack/Dm_CoopLinkE.sbactorpack"
#define F_INFO "romfs/Actor/ActorInfo.product.byml"
#define F_RSTB "romfs/System/Resource/ResourceSizeTable.product.rsizetable"
#define F_TREE "coop_astree.txt"
#define F_STR "coop_astrings.txt"
#define F_ARM "coop_armor.txt"
#define F_GEAR "coop_gear.txt"
#define F_VER "coop_overlay_version.txt"

bool coop_overlay_ready(const char *out_dir) {
    if (!out_dir) return false;
    char path[1100], buf[64] = {0};
    snprintf(path, sizeof path, "%s/%s", out_dir, F_VER);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    if (strcmp(buf, COOP_OVERLAY_VERSION "\n")) return false;
    return file_exists(out_dir, F_PACK) && file_exists(out_dir, F_INFO) && file_exists(out_dir, F_RSTB) &&
           file_exists(out_dir, F_TREE) && file_exists(out_dir, F_STR) && file_exists(out_dir, F_ARM) && file_exists(out_dir, F_GEAR);
}

// ------------------------------------------------------------------ AAMP helpers
static bool aamp_from_sarc(Err *e, SarcArchive *a, const char *name, Aamp *out) {
    SarcFile *f = sarc_find(a, name);
    if (!f) return fail(e, "%s not in the archive", name);
    if (!aamp_read(f->data, f->size, out)) return fail(e, "cannot parse %s", name);
    return true;
}

static bool set_str(Err *e, AampObj *o, const char *param, const char *val) {
    AampParam *p = o ? aamp_param_get(o, botw_name_hash(param)) : NULL;
    if (!p) return fail(e, "missing parameter %s", param);
    if (!aamp_param_set_string(p, val)) return fail(e, "cannot set %s", param);
    return true;
}

static AampObj *need_obj(Err *e, AampList *l, const char *name) {
    AampObj *o = l ? aamp_obj_get(l, botw_name_hash(name)) : NULL;
    if (!o) fail(e, "missing object %s", name);
    return o;
}
static AampList *need_list(Err *e, AampList *l, const char *name) {
    AampList *r = l ? aamp_list_get(l, botw_name_hash(name)) : NULL;
    if (!r) fail(e, "missing list %s", name);
    return r;
}

static bool add_aamp_file(Err *e, SarcArchive *pack, const char *name, Aamp *a) {
    size_t n;
    uint8_t *d = aamp_write(a, &n);
    if (!d) return fail(e, "cannot write %s", name);
    bool ok = sarc_add(pack, name, d, n, 0);
    free(d);
    return ok || fail(e, "cannot add %s", name);
}

// ------------------------------------------------------------------ AS list rows
typedef struct { char *name, *file; } AsRow;

static int row_cmp(const void *a, const void *b) {
    return strcmp(((const AsRow *)a)->name, ((const AsRow *)b)->name);  // strcmp: unsigned byte order
}
static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static char *dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *r = malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

// ------------------------------------------------------------------ the pack
// Builds the actor pack into *pack_out (SARC archive, files owned) and the sorted original AS names into *as_names.
static bool make_pack(Err *e, SarcArchive *player, SarcArchive *stole, SarcArchive *pack, char ***as_names, int *n_as_names) {
    bool ok = false;
    Aamp link = {0}, gparam = {0}, models = {0}, pmodels = {0}, aslist = {0}, tmpl = {0};
    AsRow *rows = NULL;
    int nrows = 0;
    SarcFile *f;

    sarc_init(pack);
    pack->hash_mul = stole->hash_mul;

    f = sarc_find(stole, "Actor/AIProgram/DemoDummy.baiprog");
    if (!f) return fail(e, "stole pack has no DemoDummy.baiprog");
    if (!sarc_add(pack, "Actor/AIProgram/DemoDummy.baiprog", f->data, f->size, 0)) return fail(e, "out of memory");

    // ActorLink
    if (!aamp_from_sarc(e, stole, "Actor/ActorLink/Dm_PlayerStole2.bxml", &link)) goto done;
    AampObj *t = need_obj(e, &link.root, "LinkTarget");
    if (!t || !set_str(e, t, "GParamUser", ACTOR_NAME) || !set_str(e, t, "ProfileUser", "NPC") ||
        !set_str(e, t, "ModelUser", MODEL_USER) || !set_str(e, t, "ElinkUser", "Dummy") || !set_str(e, t, "ASUser", "CoopLink"))
        goto done;

    // GeneralParamList
    if (!aamp_from_sarc(e, stole, "Actor/GeneralParamList/Dm_PlayerStole2.bgparamlist", &gparam)) goto done;
    AampObj *ev = need_obj(e, &gparam.root, "Event");
    if (!ev || !set_str(e, ev, "VisibleOffActor1", "")) goto done;

    // ModelList: Link's model, plus the player's multi-slot blending list
    if (!aamp_from_sarc(e, stole, "Actor/ModelList/PlayerStole2.bmodellist", &models)) goto done;
    AampList *md = need_list(e, &models.root, "ModelData");
    md = md ? need_list(e, md, "ModelData_0") : NULL;
    AampObj *base = md ? need_obj(e, md, "Base") : NULL;
    AampList *unit = md ? need_list(e, md, "Unit") : NULL;
    AampObj *u0 = unit ? need_obj(e, unit, "Unit_0") : NULL;
    if (!base || !u0 || !set_str(e, base, "Folder", "Link") || !set_str(e, u0, "UnitName", "Link")) goto done;
    if (!aamp_from_sarc(e, player, "Actor/ModelList/Player_Link.bmodellist", &pmodels)) goto done;
    AampList *slots = aamp_list_get(&pmodels.root, PLAYER_MODELLIST_SLOTS);
    if (!slots) {
        fail(e, "Player_Link.bmodellist has no slot list %u", PLAYER_MODELLIST_SLOTS);
        goto done;
    }
    {
        AampList copy;
        if (!aamp_list_clone(&copy, slots)) {
            aamp_list_free_contents(&copy);
            fail(e, "out of memory cloning the slot list");
            goto done;
        }
        AampList *dst = aamp_list_get(&models.root, PLAYER_MODELLIST_SLOTS);
        if (dst) {
            aamp_list_free_contents(dst);
            *dst = copy;
        } else {
            dst = aamp_list_add_list(&models.root, PLAYER_MODELLIST_SLOTS);
            if (!dst) {
                aamp_list_free_contents(&copy);
                fail(e, "out of memory");
                goto done;
            }
            *dst = copy;
        }
    }
    if (!add_aamp_file(e, pack, "Actor/ModelList/" MODEL_USER ".bmodellist", &models)) goto done;

    // the player's AS files, as they are
    for (int i = 0; i < player->count; i++) {
        SarcFile *pf = &player->files[i];
        if (!strncmp(pf->name, "Actor/AS/", 9) && !sarc_add(pack, pf->name, pf->data, pf->size, 0)) {
            fail(e, "out of memory");
            goto done;
        }
    }

    // single-clip AS: the player's Player_SquatBowWait.bas with another FileName
    if (!aamp_from_sarc(e, player, "Actor/AS/Player_SquatBowWait.bas", &tmpl)) goto done;
    AampList *els = need_list(e, &tmpl.root, "Elements");
    els = els ? need_list(e, els, "Element0") : NULL;
    AampObj *par = els ? need_obj(e, els, "Parameters") : NULL;
    AampParam *fn = par ? aamp_param_get(par, botw_name_hash("FileName")) : NULL;
    if (!fn || fn->type != AAMP_STRING64) {
        fail(e, "Player_SquatBowWait.bas has no String64 FileName");
        goto done;
    }

    // AS list: the player's defines (Face* / Voice* renamed CoopX*) + one per clip, sorted by byte order of the name
    if (!aamp_from_sarc(e, player, "Actor/ASList/Player.baslist", &aslist)) goto done;
    AampList *defs = need_list(e, &aslist.root, "ASDefines");
    if (!defs) goto done;
    int total = defs->nobjs + (int)N_CLIPS;
    rows = calloc((size_t)total, sizeof *rows);
    if (!rows) {
        fail(e, "out of memory");
        goto done;
    }
    char **orig = calloc((size_t)defs->nobjs + 1, sizeof *orig);
    if (!orig) {
        fail(e, "out of memory");
        goto done;
    }
    for (int i = 0; i < defs->nobjs; i++) {
        AampParam *pn = aamp_param_get(&defs->objs[i], botw_name_hash("Name"));
        AampParam *pf = aamp_param_get(&defs->objs[i], botw_name_hash("Filename"));
        if (!pn || !pf || !pn->str || !pf->str) {
            fail(e, "ASDefine without Name / Filename");
            goto done_orig;
        }
        orig[i] = dup(pn->str);
        char nm[128];
        if (!strncmp(pn->str, "Face", 4) || !strncmp(pn->str, "Voice", 5)) snprintf(nm, sizeof nm, "CoopX%s", pn->str);
        else snprintf(nm, sizeof nm, "%s", pn->str);
        if (strlen(nm) > 63 || strlen(pf->str) > 63) {
            fail(e, "AS define too long: %s", nm);
            goto done_orig;
        }
        rows[nrows].name = dup(nm);
        rows[nrows].file = dup(pf->str);
        nrows++;
    }
    qsort(orig, (size_t)defs->nobjs, sizeof *orig, str_cmp);
    for (size_t i = 0; i < N_CLIPS; i++) {
        char file[128], path[160];
        if (!aamp_param_set_string(fn, COOP_CLIPS[i].clip)) {
            fail(e, "clip name too long: %s", COOP_CLIPS[i].clip);
            goto done_orig;
        }
        snprintf(path, sizeof path, "Actor/AS/Player_%s.bas", COOP_CLIPS[i].as_name);
        if (!add_aamp_file(e, pack, path, &tmpl)) goto done_orig;
        snprintf(file, sizeof file, "Player_%s", COOP_CLIPS[i].as_name);
        rows[nrows].name = dup(COOP_CLIPS[i].as_name);
        rows[nrows].file = dup(file);
        nrows++;
    }
    qsort(rows, (size_t)nrows, sizeof *rows, row_cmp);
    aamp_list_clear_objs(defs);
    for (int i = 0; i < nrows; i++) {
        char key[32];
        snprintf(key, sizeof key, "ASDefine_%d", i);
        AampObj *o = aamp_list_add_obj(defs, botw_name_hash(key));
        if (!o || !aamp_obj_add_string(o, botw_name_hash("Name"), AAMP_STRING64, rows[i].name) ||
            !aamp_obj_add_string(o, botw_name_hash("Filename"), AAMP_STRING64, rows[i].file)) {
            fail(e, "out of memory");
            goto done_orig;
        }
    }
    if (!add_aamp_file(e, pack, "Actor/ASList/CoopLink.baslist", &aslist)) goto done_orig;

    if (!add_aamp_file(e, pack, "Actor/ActorLink/" ACTOR_NAME ".bxml", &link) ||
        !add_aamp_file(e, pack, "Actor/GeneralParamList/" ACTOR_NAME ".bgparamlist", &gparam))
        goto done_orig;

    *as_names = orig;
    *n_as_names = 0;
    while (orig[*n_as_names]) (*n_as_names)++;
    orig = NULL;
    ok = true;
done_orig:
    if (orig) {
        for (int i = 0; orig[i]; i++) free(orig[i]);
        free(orig);
    }
done:
    for (int i = 0; i < nrows; i++) free(rows[i].name), free(rows[i].file);
    free(rows);
    aamp_free(&link), aamp_free(&gparam), aamp_free(&models), aamp_free(&pmodels), aamp_free(&aslist), aamp_free(&tmpl);
    if (!ok) sarc_free(pack);
    return ok;
}

// ------------------------------------------------------------------ AS string table
// AS element types whose inputs are string selectors (astree_tables.py STRING_SELECTORS)
static bool is_string_selector(int64_t k) {
    static const int ks[] = {2, 3, 4, 8, 18, 20, 24, 31, 33, 38, 45, 46, 47, 50, 84, 87, 94, 97, 98, 99};
    for (size_t i = 0; i < sizeof ks / sizeof ks[0]; i++)
        if (ks[i] == k) return true;
    return false;
}

// "SWASTRINGS-ANDROID 1", an empty line (index 0), then the selector strings of the player's AS trees, sorted, unique.
static bool make_strings(Err *e, SarcArchive *player, char **out, size_t *out_n) {
    bool ok = false;
    Aamp al = {0};
    char **v = NULL;
    size_t nv = 0, cap = 0;
    char *buf = NULL;
    if (!aamp_from_sarc(e, player, "Actor/ASList/Player.baslist", &al)) return false;
    AampList *defs = need_list(e, &al.root, "ASDefines");
    if (!defs) goto done;
    for (int i = 0; i < defs->nobjs; i++) {
        AampParam *pf = aamp_param_get(&defs->objs[i], botw_name_hash("Filename"));
        if (!pf || !pf->str) continue;
        char path[160];
        snprintf(path, sizeof path, "Actor/AS/%s.bas", pf->str);
        Aamp bas = {0};
        SarcFile *f = sarc_find(player, path);
        if (!f || !aamp_read(f->data, f->size, &bas)) {  // (a define without a file: skipped)
            aamp_free(&bas);
            continue;
        }
        AampList *els = aamp_list_get(&bas.root, botw_name_hash("Elements"));
        for (int j = 0; els && j < els->nlists; j++) {
            AampList *el = &els->lists[j];
            AampObj *par = aamp_obj_get(el, botw_name_hash("Parameters"));
            AampParam *ti = par ? aamp_param_get(par, botw_name_hash("TypeIndex")) : NULL;
            if (!ti || (ti->type != AAMP_INT && ti->type != AAMP_U32) || ti->size < 4) continue;
            int32_t kind;
            memcpy(&kind, ti->data, 4);
            if (!is_string_selector(kind)) continue;
            AampList *ext = aamp_list_get(el, botw_name_hash("Extend"));
            AampList *sa = ext ? aamp_list_get(ext, botw_name_hash("StringArray")) : NULL;
            AampObj *s0 = sa ? aamp_obj_get(sa, botw_name_hash("StringArray0")) : NULL;
            for (int k = 0; s0 && k < s0->n; k++) {
                const char *s = s0->params[k].str;
                if (!s || !*s || !strcmp(s, "default")) continue;
                if (nv == cap) {
                    cap = cap ? cap * 2 : 256;
                    char **nvp = realloc(v, cap * sizeof *v);
                    if (!nvp) { aamp_free(&bas); fail(e, "out of memory"); goto done; }
                    v = nvp;
                }
                if (!(v[nv] = dup(s))) { aamp_free(&bas); fail(e, "out of memory"); goto done; }
                nv++;
            }
        }
        aamp_free(&bas);
    }
    qsort(v, nv, sizeof *v, str_cmp);
    size_t total = 64;
    for (size_t i = 0; i < nv; i++) total += strlen(v[i]) + 1;
    buf = malloc(total);
    if (!buf) { fail(e, "out of memory"); goto done; }
    size_t at = (size_t)snprintf(buf, total, "SWASTRINGS-ANDROID 1\n\n");
    for (size_t i = 0; i < nv; i++) {
        if (i && !strcmp(v[i], v[i - 1])) continue;
        at += (size_t)snprintf(buf + at, total - at, "%s\n", v[i]);
    }
    *out = buf, *out_n = at;
    buf = NULL;
    ok = true;
done:
    for (size_t i = 0; i < nv; i++) free(v[i]);
    free(v), free(buf);
    aamp_free(&al);
    return ok;
}

// ------------------------------------------------------------------ puppets
// An actor this overlay adds: the avatar (index 0 of the list make_actorinfo returns) and one puppet per armor.
// gear: a weapon / shield / bow / slate / glider puppet (no player AS); keep_model: the glider, which keeps Dm_PlayerStole2's model.
typedef struct { char name[96], folder[96], unit[96], real[96], model_user[96]; bool gear, keep_model; } Puppet;

static int puppet_cmp(const void *a, const void *b) {
    const Puppet *x = a, *y = b;
    if (x->gear != y->gear) return x->gear ? 1 : -1;  // armor puppets first, then the gear
    return strcmp(x->name, y->name);
}

static bool weapon_name_ok(const char *s) {
    static const char *kinds[] = {"Sword_", "Lsword_", "Spear_", "Shield_", "Bow_"};
    if (strncmp(s, "Weapon_", 7)) return false;
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        size_t kl = strlen(kinds[k]);
        if (strncmp(s + 7, kinds[k], kl)) continue;
        const char *d = s + 7 + kl;
        if (!*d || strlen(s) >= 80) return false;
        for (; *d; d++)
            if (*d < '0' || *d > '9') return false;
        return true;
    }
    return false;
}

static Puppet *puppet_push(Puppet **list, int *cnt, int *cap) {
    if (*cnt == *cap) {
        int nc = *cap ? *cap * 2 : 64;
        Puppet *nl = realloc(*list, (size_t)nc * sizeof **list);
        if (!nl) return NULL;
        *list = nl, *cap = nc;
    }
    Puppet *p = &(*list)[(*cnt)++];
    memset(p, 0, sizeof *p);
    return p;
}

static bool armor_name_ok(const char *s) {
    if (strncmp(s, "Armor_", 6) || !strncmp(s, "Armor_Default", 13)) return false;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_')) return false;
    return strlen(s) < 80;
}

static void puppet_set(Puppet *p, const char *name, const char *folder, const char *unit, const char *real) {
    memset(p, 0, sizeof *p);
    snprintf(p->model_user, sizeof p->model_user, "CoopA_%s", name + 9);  // (armor puppets; gear sets its own)
    snprintf(p->name, sizeof p->name, "%s", name);
    snprintf(p->folder, sizeof p->folder, "%s", folder);
    snprintf(p->unit, sizeof p->unit, "%s", unit);
    snprintf(p->real, sizeof p->real, "%s", real);
}

// ------------------------------------------------------------------ ActorInfo
static const char *node_str(BymlNode *h, const char *key) {
    BymlNode *n = byml_hash_get(h, key);
    return n && n->type == BYML_STRING ? n->v.str : NULL;
}

static int64_t node_int(BymlNode *n) {
    if (!n) return 0;
    if (n->type == BYML_UINT) return n->v.u;
    if (n->type == BYML_INT) return n->v.i;
    return 0;
}

static int find_actor(BymlNode *acts, const char *name) {
    for (int i = 0; i < acts->v.arr.n; i++) {
        const char *s = node_str(&acts->v.arr.items[i], "name");
        if (s && !strcmp(s, name)) return i;
    }
    return -1;
}

// Adds the Dm_CoopLinkE and armor puppet entries to the decompressed ActorInfo; *out is the new (uncompressed) BYML.
// *list_out (malloc'd, *np entries): [0] the avatar, then the puppets sorted by name (the hair puppet included).
static bool make_actorinfo(Err *e, const uint8_t *src, size_t n, Puppet **list_out, int *np, uint8_t **out, size_t *out_n) {
    Byml info;
    bool ok = false;
    Puppet *list = NULL;
    int cnt = 0, cap = 0;
    if (!byml_read(src, n, &info)) return fail(e, "cannot parse ActorInfo");
    BymlNode *acts = byml_hash_get(&info.root, "Actors"), *hashes = byml_hash_get(&info.root, "Hashes");
    if (!acts || !hashes || acts->type != BYML_ARRAY || hashes->type != BYML_ARRAY ||
        acts->v.arr.n != hashes->v.arr.n) {
        fail(e, "ActorInfo has no matching Actors / Hashes");
        goto done;
    }
    // the puppets: every armor piece with a model, then Link's hair (the "no head armor" actor)
    for (int i = 0; i < acts->v.arr.n; i++) {
        BymlNode *a = &acts->v.arr.items[i];
        const char *nm = node_str(a, "name"), *pr = node_str(a, "profile"), *bf = node_str(a, "bfres"), *mm = node_str(a, "mainModel");
        if (!nm || !pr || !bf || !mm || !*bf || !*mm || !armor_name_ok(nm)) continue;
        if (strcmp(pr, "ArmorHead") && strcmp(pr, "ArmorUpper") && strcmp(pr, "ArmorLower")) continue;
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        char pn[96];
        snprintf(pn, sizeof pn, "Dm_CoopA_%s", nm);
        puppet_set(np_, pn, bf, mm, nm);
    }
    {
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        puppet_set(np_, "Dm_CoopA_Armor_Default_Head", "Armor_Default", "Armor_Default_Head", "Armor_Default_Head");
    }
    // gear: one per weapon / shield / bow (model from its ActorInfo entry), the fallback sword, the slate, the glider
    for (int i = 0; i < acts->v.arr.n; i++) {
        BymlNode *a = &acts->v.arr.items[i];
        const char *nm = node_str(a, "name"), *bf = node_str(a, "bfres"), *mm = node_str(a, "mainModel");
        if (!nm || !bf || !mm || !*bf || !*mm || !weapon_name_ok(nm)) continue;
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        char pn[96], mu[96];
        snprintf(pn, sizeof pn, "Dm_CoopW_%s", nm + 7);
        snprintf(mu, sizeof mu, "CoopW_%s", nm + 7);
        puppet_set(np_, pn, bf, mm, nm);
        snprintf(np_->model_user, sizeof np_->model_user, "%s", mu);
        np_->gear = true;
    }
    {
        static const char *const extra[][5] = {  // name, folder, unit, real actor, model user ("" keep_model: the glider)
            {"Dm_CoopSword", "Weapon_Sword_001", "Weapon_Sword_001", "Weapon_Sword_001", "CoopSword"},
            {"Dm_CoopW_Slate", "Item_Conductor", "Item_Conductor", "Item_Conductor", "CoopW_Slate"},
            {"Dm_CoopGlider", "", "", "", ""},
        };
        for (size_t k = 0; k < sizeof extra / sizeof extra[0]; k++) {
            Puppet *np_ = puppet_push(&list, &cnt, &cap);
            if (!np_) { fail(e, "out of memory"); goto done; }
            puppet_set(np_, extra[k][0], extra[k][1], extra[k][2], extra[k][3]);
            snprintf(np_->model_user, sizeof np_->model_user, "%s", extra[k][4]);
            np_->gear = true;
            np_->keep_model = !extra[k][1][0];
        }
    }
    qsort(list, (size_t)cnt, sizeof *list, puppet_cmp);
    {
        Puppet *np_ = puppet_push(&list, &cnt, &cap);  // (the avatar, moved to index 0)
        if (!np_) { fail(e, "out of memory"); goto done; }
        memmove(list + 1, list, (size_t)(cnt - 1) * sizeof *list);
        // (heap: the player's own, GameROMPlayer's instSize x HEAP_SCALE, as upstream's 'player' entry. Dm_PlayerStole2's
        // 86728 x 3 ran out with three avatars up: an AS node allocation got a null block, host and guest crashed
        // together, 2026-11-28)
        puppet_set(&list[0], ACTOR_NAME, "Link", "Link", "GameROMPlayer");
    }

    for (int pi = 0; pi < cnt; pi++) {
        Puppet *p = &list[pi];
        BymlNode entry = {0};
        int old = find_actor(acts, p->name);  // (already there: a mod; replaced)
        if (old >= 0) byml_arr_remove(acts, old), byml_arr_remove(hashes, old);
        int si = find_actor(acts, "Dm_PlayerStole2");
        if (si < 0) { fail(e, "ActorInfo has no Dm_PlayerStole2"); goto done; }
        if (!byml_node_clone(&entry, &acts->v.arr.items[si])) { fail(e, "out of memory"); goto done; }
        BymlNode *inst = byml_hash_get(&entry, "instSize");
        if (!inst || (inst->type != BYML_INT && inst->type != BYML_UINT)) {
            byml_node_free(&entry);
            fail(e, "Dm_PlayerStole2 has no instSize");
            goto done;
        }
        int64_t inst_new = node_int(inst);
        if (p->real[0]) {  // a puppet gets at least its real item's heap size
            int ri = find_actor(acts, p->real);
            BymlNode *ri_n = ri >= 0 ? byml_hash_get(&acts->v.arr.items[ri], "instSize") : NULL;
            if (ri_n && node_int(ri_n) > inst_new) inst_new = node_int(ri_n);
        }
        inst_new *= HEAP_SCALE;
        if (!strcmp(p->name, ACTOR_NAME)) {  // (the avatar: the player's bounds too, as upstream's 'player' entry)
            int pl = find_actor(acts, "GameROMPlayer");
            static const char *const keys[] = {"aabbMin", "aabbMax", "boundingForTraverse"};
            for (size_t k = 0; pl >= 0 && k < sizeof keys / sizeof keys[0]; k++) {
                BymlNode *dst = byml_hash_get(&entry, keys[k]), *src = byml_hash_get(&acts->v.arr.items[pl], keys[k]);
                BymlNode tmp = {0};
                if (!dst || !src || !byml_node_clone(&tmp, src)) continue;
                byml_node_free(dst);
                *dst = tmp;
            }
        }
        if (!p->keep_model) byml_hash_remove(&entry, "elink");  // (the glider keeps the paraglider's effect set and model)
        if (!byml_hash_set_string(&entry, "name", p->name) || !byml_hash_set_float(&entry, "traverseDist", 99999.0f) ||
            !byml_hash_set_string(&entry, "profile", "NPC") ||
            (!p->keep_model && (!byml_hash_set_string(&entry, "bfres", p->folder) ||
                                !byml_hash_set_string(&entry, "mainModel", p->unit))) ||
            !byml_hash_set_int(&entry, "instSize", inst_new)) {
            byml_node_free(&entry);
            fail(e, "cannot edit the ActorInfo entry");
            goto done;
        }
        uint32_t crc = botw_name_hash(p->name);
        int at = 0;
        while (at < hashes->v.arr.n && (uint32_t)node_int(&hashes->v.arr.items[at]) < crc) at++;
        BymlNode h = {0};
        if (crc > 0x7FFFFFFFu) h.type = BYML_UINT, h.v.u = crc;
        else h.type = BYML_INT, h.v.i = (int32_t)crc;
        if (!byml_arr_insert(hashes, at, &h) || !byml_arr_insert(acts, at, &entry)) {
            byml_node_free(&entry);
            fail(e, "cannot insert into ActorInfo");
            goto done;
        }
    }
    *out = byml_write(&info, out_n);
    if (!*out) { fail(e, "cannot write ActorInfo"); goto done; }
    *list_out = list, *np = cnt;
    list = NULL;
    ok = true;
done:
    free(list);
    byml_free(&info);
    return ok;
}

// ------------------------------------------------------------------ armor puppet pack (slim: no Actor/AS files)
// The real armor's physics on its puppet: its PhysicsUser and the files under Actor/Physics/ and Physics/ (the cloth,
// .hkcl - Link's hair, hoods, capes - and the support bones, .bphyssb), so the hair moves in the wind on the other
// players' Links as on ours (2026-11-28). No physics, or none to copy: the puppet keeps stole's (none).
static bool puppet_physics(Err *e, SarcArchive *real, const char *real_name, AampObj *t, SarcArchive *pack) {
    char path[256];
    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", real_name);
    SarcFile *f = sarc_find(real, path);
    Aamp rl = {0};
    if (!f || !aamp_read(f->data, f->size, &rl)) return true;
    AampObj *rt = aamp_obj_get(&rl.root, botw_name_hash("LinkTarget"));
    AampParam *pu = rt ? aamp_param_get(rt, botw_name_hash("PhysicsUser")) : NULL;
    AampParam *mine = aamp_param_get(t, botw_name_hash("PhysicsUser"));
    const char *phys = pu && pu->str ? pu->str : "";
    bool ok = true;
    snprintf(path, sizeof path, "Actor/Physics/%s.bphysics", phys);
    if (*phys && strcmp(phys, "Dummy") && mine && sarc_find(real, path)) {
        ok = aamp_param_set_string(mine, phys) || fail(e, "cannot set PhysicsUser %s", phys);
        for (int i = 0; ok && i < real->count; i++) {
            const SarcFile *s = &real->files[i];
            if (strncmp(s->name, "Actor/Physics/", 14) && strncmp(s->name, "Physics/", 8)) continue;
            // (Havok data at a page: what alignment the game's own packs give it is not known here, and 4 KB is safe)
            uint32_t al = strstr(s->name, ".hk") ? 0x1000 : 0;
            if (!sarc_add(pack, s->name, s->data, s->size, al)) ok = fail(e, "cannot add %s", s->name);
        }
    }
    aamp_free(&rl);
    return ok;
}

static bool make_puppet(Err *e, SarcArchive *stole, AampList *slots, const Puppet *p, const uint8_t *aslist,
                        size_t aslist_n, SarcArchive *real, SarcArchive *pack) {
    bool ok = false;
    Aamp link = {0}, gparam = {0}, models = {0};
    char model_user[128], path[256];
    snprintf(model_user, sizeof model_user, "%s", p->model_user);
    sarc_init(pack);
    pack->hash_mul = stole->hash_mul;
    SarcFile *f = sarc_find(stole, "Actor/AIProgram/DemoDummy.baiprog");
    if (!f) { sarc_free(pack); return fail(e, "stole pack has no DemoDummy.baiprog"); }
    if (!sarc_add(pack, "Actor/AIProgram/DemoDummy.baiprog", f->data, f->size, 0)) { sarc_free(pack); return fail(e, "out of memory"); }

    if (!aamp_from_sarc(e, stole, "Actor/ActorLink/Dm_PlayerStole2.bxml", &link)) goto done;
    AampObj *t = need_obj(e, &link.root, "LinkTarget");
    if (!t || !set_str(e, t, "GParamUser", p->name) || !set_str(e, t, "ProfileUser", "NPC")) goto done;
    if (!p->keep_model && (!set_str(e, t, "ModelUser", model_user) || !set_str(e, t, "ElinkUser", "Dummy"))) goto done;
    if (!p->gear && !set_str(e, t, "ASUser", "CoopArmor")) goto done;  // (gear keeps stole's ASUser: DemoDummy)
    if (!aamp_from_sarc(e, stole, "Actor/GeneralParamList/Dm_PlayerStole2.bgparamlist", &gparam)) goto done;
    if (!p->keep_model) {
        AampObj *ev = need_obj(e, &gparam.root, "Event");
        if (!ev || !set_str(e, ev, "VisibleOffActor1", "")) goto done;
    }

    if (p->keep_model) {  // the glider: stole's model list and AS list as they are
        SarcFile *ml = sarc_find(stole, "Actor/ModelList/PlayerStole2.bmodellist");
        SarcFile *dl = sarc_find(stole, "Actor/ASList/DemoDummy.baslist");
        if (!ml || !dl) { fail(e, "stole pack lacks its model / AS list"); goto done; }
        if (!sarc_add(pack, "Actor/ModelList/PlayerStole2.bmodellist", ml->data, ml->size, 0) ||
            !sarc_add(pack, "Actor/ASList/DemoDummy.baslist", dl->data, dl->size, 0)) { fail(e, "out of memory"); goto done; }
        goto links;
    }
    if (!aamp_from_sarc(e, stole, "Actor/ModelList/PlayerStole2.bmodellist", &models)) goto done;
    AampList *md = need_list(e, &models.root, "ModelData");
    md = md ? need_list(e, md, "ModelData_0") : NULL;
    AampObj *base = md ? need_obj(e, md, "Base") : NULL;
    AampList *unit = md ? need_list(e, md, "Unit") : NULL;
    AampObj *u0 = unit ? need_obj(e, unit, "Unit_0") : NULL;
    if (!base || !u0 || !set_str(e, base, "Folder", p->folder) || !set_str(e, u0, "UnitName", p->unit)) goto done;
    if (!p->gear) {  // the armor puppets get the player's multi-slot blending list too
        AampList copy;
        if (!aamp_list_clone(&copy, slots)) {
            aamp_list_free_contents(&copy);
            fail(e, "out of memory cloning the slot list");
            goto done;
        }
        AampList *dst = aamp_list_get(&models.root, PLAYER_MODELLIST_SLOTS);
        if (dst) aamp_list_free_contents(dst);
        else dst = aamp_list_add_list(&models.root, PLAYER_MODELLIST_SLOTS);
        if (!dst) { aamp_list_free_contents(&copy); fail(e, "out of memory"); goto done; }
        *dst = copy;
    }
    snprintf(path, sizeof path, "Actor/ModelList/%s.bmodellist", model_user);
    if (!add_aamp_file(e, pack, path, &models)) goto done;
    if (p->gear) {
        SarcFile *dl = sarc_find(stole, "Actor/ASList/DemoDummy.baslist");
        if (!dl || !sarc_add(pack, "Actor/ASList/DemoDummy.baslist", dl->data, dl->size, 0)) { fail(e, "no DemoDummy.baslist"); goto done; }
    } else if (!sarc_add(pack, "Actor/ASList/CoopArmor.baslist", aslist, aslist_n, 0)) {
        fail(e, "out of memory");
        goto done;
    }
    if (!p->gear && real && !puppet_physics(e, real, p->real, t, pack)) goto done;
links:
    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", p->name);
    if (!add_aamp_file(e, pack, path, &link)) goto done;
    snprintf(path, sizeof path, "Actor/GeneralParamList/%s.bgparamlist", p->name);
    if (!add_aamp_file(e, pack, path, &gparam)) goto done;
    ok = true;
done:
    aamp_free(&link), aamp_free(&gparam), aamp_free(&models);
    if (!ok) sarc_free(pack);
    return ok;
}

// ------------------------------------------------------------------ RSTB
static bool rstb_grow(Rstb *t, const char *name, uint32_t need, bool add_missing) {
    uint32_t cur;
    if (rstb_get(t, name, &cur)) return cur >= need || rstb_set(t, name, need);
    return !add_missing || rstb_set(t, name, need);
}

// The pack's own entry, and an entry for every file inside it that has none (add_only: the game's own stay).
static bool rstb_add_pack(Rstb *t, const char *actor, size_t pack_n, const SarcArchive *pack) {
    char name[160], path[160];
    snprintf(path, sizeof path, "Actor/Pack/%s.sbactorpack", actor);
    rstb_name_from_path(path, name, sizeof name);
    if (!rstb_grow(t, name, (uint32_t)(((pack_n + 31) & ~(size_t)31) + 0x10000), true)) return false;
    for (int i = 0; i < pack->count; i++) {
        uint32_t cur, need = (uint32_t)(pack->files[i].size * 10);
        if (need < 0x1000) need = 0x1000;
        if (!rstb_get(t, pack->files[i].name, &cur) && !rstb_set(t, pack->files[i].name, need)) return false;
    }
    return true;
}

// ------------------------------------------------------------------ build
bool coop_overlay_build(CoopRomRead read, void *ud, const char *out_dir, char *why, size_t why_size) {
    Err er = {why, why_size}, *e = &er;
    bool ok = false;
    uint8_t *title = NULL, *player_raw = NULL, *stole_z = NULL, *stole_raw = NULL, *info_z = NULL,
            *info_raw = NULL, *rstb_z = NULL, *rstb_raw = NULL, *pack_raw = NULL, *pack_z = NULL, *info_new = NULL,
            *rstb_new = NULL;
    size_t title_n = 0, stole_zn = 0, stole_n = 0, player_n = 0, info_zn = 0, info_n = 0, rstb_zn = 0, rstb_n = 0,
           pack_n = 0, pack_zn = 0, info_new_n = 0, rstb_new_n = 0;
    SarcArchive title_a = {0}, player = {0}, stole = {0}, pack = {0};
    bool have_title = false, have_player = false, have_stole = false, have_pack = false;
    Rstb rstb = {0};
    bool have_rstb = false;
    char **as_names = NULL;
    int n_as = 0;
    Puppet *pups = NULL;
    int npups = 0;
    char *tree = NULL, *strs = NULL;
    size_t strs_n = 0;

    if (why && why_size) why[0] = 0;
    if (!read || !out_dir || !*out_dir) return fail(e, "bad arguments");
    if (!mkdir_p(out_dir)) return fail(e, "cannot create %s", out_dir);
    {  // an unfinished build must not look ready
        char vp[1100];
        snprintf(vp, sizeof vp, "%s/%s", out_dir, F_VER);
        remove(vp);
    }

    title = read(ud, "Pack/TitleBG.pack", &title_n);
    if (!title) { fail(e, "cannot read Pack/TitleBG.pack"); goto done; }
    if (!sarc_read(title, title_n, false, &title_a)) { fail(e, "TitleBG.pack is not a SARC"); goto done; }
    have_title = true;
    SarcFile *pf = sarc_find(&title_a, "Actor/Pack/GameROMPlayer.sbactorpack");
    if (!pf) { fail(e, "TitleBG.pack has no GameROMPlayer.sbactorpack"); goto done; }
    player_raw = yaz0_decompress(pf->data, pf->size, &player_n);
    if (!player_raw || !sarc_read(player_raw, player_n, false, &player)) { fail(e, "cannot open GameROMPlayer pack"); goto done; }
    have_player = true;

    stole_z = read(ud, "Actor/Pack/Dm_PlayerStole2.sbactorpack", &stole_zn);
    if (!stole_z) { fail(e, "cannot read Dm_PlayerStole2.sbactorpack"); goto done; }
    stole_raw = yaz0_decompress(stole_z, stole_zn, &stole_n);
    if (!stole_raw || !sarc_read(stole_raw, stole_n, false, &stole)) { fail(e, "cannot open Dm_PlayerStole2 pack"); goto done; }
    have_stole = true;

    if (!make_pack(e, &player, &stole, &pack, &as_names, &n_as)) goto done;
    have_pack = true;
    pack_raw = sarc_write(&pack, &pack_n);
    if (!pack_raw) { fail(e, "cannot write the pack"); goto done; }
    pack_z = yaz0_store(pack_raw, pack_n, &pack_zn);
    if (!pack_z) { fail(e, "out of memory"); goto done; }

    info_z = read(ud, "Actor/ActorInfo.product.sbyml", &info_zn);
    if (!info_z) { fail(e, "cannot read ActorInfo.product.sbyml"); goto done; }
    info_raw = yaz0_decompress(info_z, info_zn, &info_n);
    if (!info_raw) { fail(e, "ActorInfo is not Yaz0"); goto done; }
    if (!make_actorinfo(e, info_raw, info_n, &pups, &npups, &info_new, &info_new_n)) goto done;

    rstb_z = read(ud, "System/Resource/ResourceSizeTable.product.srsizetable", &rstb_zn);
    if (!rstb_z) { fail(e, "cannot read ResourceSizeTable"); goto done; }
    rstb_raw = yaz0_decompress(rstb_z, rstb_zn, &rstb_n);
    if (!rstb_raw || !rstb_read(rstb_raw, rstb_n, &rstb)) { fail(e, "cannot parse ResourceSizeTable"); goto done; }
    have_rstb = true;
    {
        char name[160];
        bool good = rstb_add_pack(&rstb, ACTOR_NAME, pack_n, &pack);
        rstb_name_from_path("Actor/ActorInfo.product.sbyml", name, sizeof name);
        good = good && rstb_grow(&rstb, name, (uint32_t)(((info_new_n + 31) & ~(size_t)31) + 0x10000), false);
        if (!good) { fail(e, "cannot update ResourceSizeTable"); goto done; }
    }

    // the armor puppets (and the hair): slim packs sharing the avatar's AS list, written and sized one by one
    {
        SarcFile *asl = sarc_find(&pack, "Actor/ASList/CoopLink.baslist");
        Aamp pm = {0};
        bool good = asl && aamp_from_sarc(e, &player, "Actor/ModelList/Player_Link.bmodellist", &pm);
        AampList *slots = good ? aamp_list_get(&pm.root, PLAYER_MODELLIST_SLOTS) : NULL;
        if (good && !slots) good = fail(e, "Player_Link.bmodellist has no slot list");
        for (int i = 1; good && i < npups; i++) {
            SarcArchive pp, real = {0};
            size_t ppn = 0, ppzn = 0;
            // (the real armor's pack, for its physics: in TitleBG.pack or on its own; none found: no physics)
            uint8_t *real_z = NULL, *real_raw = NULL;
            size_t real_zn = 0, real_n = 0;
            bool have_real = false;
            if (!pups[i].gear && pups[i].real[0]) {
                char rp[200];
                snprintf(rp, sizeof rp, "Actor/Pack/%s.sbactorpack", pups[i].real);
                SarcFile *tf = sarc_find(&title_a, rp);
                if (tf) real_raw = yaz0_decompress(tf->data, tf->size, &real_n);
                else if ((real_z = read(ud, rp, &real_zn))) real_raw = yaz0_decompress(real_z, real_zn, &real_n);
                have_real = real_raw && sarc_read(real_raw, real_n, false, &real);
            }
            bool made = make_puppet(e, &stole, slots, &pups[i], asl->data, asl->size, have_real ? &real : NULL, &pp);
            if (have_real) sarc_free(&real);
            free(real_raw), free(real_z);
            if (!made) { good = false; break; }
            uint8_t *raw = sarc_write(&pp, &ppn), *z = raw ? yaz0_store(raw, ppn, &ppzn) : NULL;
            char rel[200];
            snprintf(rel, sizeof rel, "romfs/Actor/Pack/%s.sbactorpack", pups[i].name);
            good = z && rstb_add_pack(&rstb, pups[i].name, ppn, &pp) && write_file(e, out_dir, rel, z, ppzn);
            if (!z) fail(e, "cannot write %s", pups[i].name);
            free(z), free(raw);
            sarc_free(&pp);
        }
        aamp_free(&pm);
        if (!good) { if (!why || !why[0]) fail(e, "cannot build the armor puppets"); goto done; }
    }
    for (int gear = 0; gear < 2; gear++) {  // coop_armor.txt / coop_gear.txt: the puppet names, sorted (the runtime checks a name is here)
        size_t cap = 64;
        for (int i = 1; i < npups; i++) cap += strlen(pups[i].name) + 1;
        char *arm = malloc(cap);
        if (!arm) { fail(e, "out of memory"); goto done; }
        size_t at = (size_t)snprintf(arm, cap, gear ? "SWGEAR-ANDROID 1\n" : "SWARMOR-ANDROID 1\n");
        for (int i = 1; i < npups; i++)
            if (pups[i].gear == (bool)gear) at += (size_t)snprintf(arm + at, cap - at, "%s\n", pups[i].name);
        bool w = write_file(e, out_dir, gear ? F_GEAR : F_ARM, (const uint8_t *)arm, at);
        free(arm);
        if (!w) goto done;
    }
    rstb_new = rstb_write(&rstb, &rstb_new_n);
    if (!rstb_new) { fail(e, "cannot write ResourceSizeTable"); goto done; }

    // the AS index table: line 1 header, line 2 empty (index 0 = none), then the player's own AS names, sorted
    {
        size_t cap = 64;
        for (int i = 0; i < n_as; i++) cap += strlen(as_names[i]) + 1;
        tree = malloc(cap);
        if (!tree) { fail(e, "out of memory"); goto done; }
        size_t at = (size_t)snprintf(tree, cap, "SWASTREE-ANDROID 1\n\n");
        for (int i = 0; i < n_as; i++) at += (size_t)snprintf(tree + at, cap - at, "%s\n", as_names[i]);
        if (!write_file(e, out_dir, "romfs/Actor/Pack/Dm_CoopLinkE.sbactorpack", pack_z, pack_zn) ||
            !write_file(e, out_dir, F_INFO, info_new, info_new_n) || !write_file(e, out_dir, F_RSTB, rstb_new, rstb_new_n) ||
            !write_file(e, out_dir, F_TREE, (const uint8_t *)tree, at) ||
            !make_strings(e, &player, &strs, &strs_n) || !write_file(e, out_dir, F_STR, (const uint8_t *)strs, strs_n))
            goto done;
    }
    if (!write_file(e, out_dir, F_VER, (const uint8_t *)(COOP_OVERLAY_VERSION "\n"), sizeof COOP_OVERLAY_VERSION)) goto done;
    ok = true;
done:
    if (as_names) {
        for (int i = 0; i < n_as; i++) free(as_names[i]);
        free(as_names);
    }
    free(pups), free(strs), free(tree), free(rstb_new), free(pack_z), free(pack_raw), free(info_new), free(info_raw), free(info_z);
    free(rstb_raw), free(rstb_z), free(stole_raw), free(stole_z), free(player_raw), free(title);
    if (have_rstb) rstb_free(&rstb);
    if (have_pack) sarc_free(&pack);
    if (have_stole) sarc_free(&stole);
    if (have_player) sarc_free(&player);
    if (have_title) sarc_free(&title_a);
    return ok;
}
