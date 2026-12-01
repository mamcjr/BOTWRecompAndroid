// Co-op RomFS overlay builder: see coop_overlay.h. Port of the Dm_CoopLinkE variant of SavageWind-Coop's
// Co-op/build_overlay.py (MIT): make_pack(), the ActorInfo entry and the ResourceSizeTable rule of runtime/services/fs.c.
#include "coop_overlay.h"

#include "botw_formats.h"

#include <errno.h>
#include <stdarg.h>
#include <math.h>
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
#define F_HORSE "coop_horse.txt"
#define F_WAS "coop_weapon_as.txt"
#define AVATAR_ELINK "Player_GameRom"  // (the player's own effect and sound sets: splashes, dust, voice...)
#define AVATAR_SLINK "GameROMPlayer"
#define F_WPOWER "coop_weapon_power.txt"
#define F_EARS "coop_ear_rotate.txt"
#define F_EPOWER "coop_enemy_power.txt"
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
           file_exists(out_dir, F_TREE) && file_exists(out_dir, F_STR) && file_exists(out_dir, F_ARM) && file_exists(out_dir, F_GEAR) &&
           file_exists(out_dir, F_HORSE) && file_exists(out_dir, F_WAS) && file_exists(out_dir, F_WPOWER) && file_exists(out_dir, F_EPOWER) && file_exists(out_dir, F_EARS);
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
        !set_str(e, t, "ModelUser", MODEL_USER) || !set_str(e, t, "ElinkUser", AVATAR_ELINK) || !set_str(e, t, "SlinkUser", AVATAR_SLINK) ||
        !set_str(e, t, "ASUser", "CoopLink"))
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
    // the player's per-animation sword trail samples (the blade trail of the other player's weapon reads its wielder's:
    // coop_avsnd.inc). Own name: resources are cached by path. Without the file the avatar is made without them.
    f = sarc_find(player, "Actor/AnimationInfo/GameROMPlayer.baniminfo");
    if (f && set_str(e, t, "AnimationInfo", "CoopLink") &&
        !sarc_add(pack, "Actor/AnimationInfo/CoopLink.baniminfo", f->data, f->size, 0)) {
        fail(e, "out of memory");
        goto done;
    }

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
// elink / slink: the effect and sound sets the puppet keeps ("": none)
typedef struct { char name[96], folder[96], unit[96], real[96], model_user[96], elink[64], slink[64], as_user[64]; bool gear, keep_model, horse, body, fx, no_unit; } Puppet;  // (horse: real = the horse actor; body: a model-less collision body, see make_body_physics; fx: a model-less, physics-less effect emitter (elink / slink only); no_unit: a model list without a Unit list, the real weapon's own (ActorInfo has no mainModel for it); as_user: the real weapon's ASUser, whose list and AS files the puppet keeps)
// The bphysics files of the collision bodies Dm_CoopBody [0] and Dm_CoopHorseBody [1] (malloc'd; NULL: none made, no body actors)
static uint8_t *g_body_phys[2];
static size_t g_body_phys_n[2];

static int puppet_cmp(const void *a, const void *b) {
    const Puppet *x = a, *y = b;
    int gx = x->horse ? 2 : x->gear, gy = y->horse ? 2 : y->gear;
    if (gx != gy) return gx - gy;  // armor puppets first, then the gear, then the horses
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

// ------------------------------------------------------------------ names of the actors worth a look (from ActorInfo)
typedef struct { char **v; int n, cap; } NameList;
static bool names_add(NameList *l, const char *s) {
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 128;
        char **nv = realloc(l->v, (size_t)nc * sizeof *nv);
        if (!nv) return false;
        l->v = nv, l->cap = nc;
    }
    if (!(l->v[l->n] = dup(s))) return false;
    l->n++;
    return true;
}
static void names_free(NameList *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}
static bool word_chars(const char *s) {
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_')) return false;
    return true;
}
// The horse actors a player can ride and their parts (the lengths are what runtime/coop_horse.inc can send:
// CoopHorse.body 23, mane 31, saddle / reins 23 characters). 0 not a horse actor, 1 body, 2 mane, 3 saddle, 4 reins.
static int horse_kind(const char *n) {
    size_t len = strlen(n);
    if (!word_chars(n)) return 0;
    if (!strncmp(n, "GameRomHorseSaddle_", 19)) return len < 24 ? 3 : 0;
    if (!strncmp(n, "GameRomHorseReins_", 18)) return len < 24 ? 4 : 0;
    if (!strncmp(n, "GameRomHorse", 12)) return len < 24 ? 1 : 0;
    // the other mounts (runtime/coop_mounts.inc; MOUNT_RE of the reference): their own model and AS list, as a body
    if (!strcmp(n, "Npc_ZoraB001") || !strcmp(n, "GameROMMotorcycle")) return 1;
    if (!strncmp(n, "Animal_Sunazarashi", 18)) return len < 24 ? 1 : 0;
    static const char *const wild[] = {"Animal_Deer_", "Animal_Doe_", "Animal_Bear_"};
    for (int i = 0; i < 3; i++) {
        size_t wl = strlen(wild[i]);
        if (!strncmp(n, wild[i], wl) && len == wl + 1 && n[wl] >= 'A' && n[wl] <= 'Z') return 1;
    }
    if (!strncmp(n, "Horse_Link_Mane", 15) && !strstr(n, "Grabbed") && (!n[15] || n[15] == '_')) return len < 32 ? 2 : 0;
    return 0;
}
// The body whose AS list and AnmTarget an accessory plays (horse_body_for of the reference)
static const char *horse_body_for(const char *acc) {
    if (strstr(acc, "00L")) return "GameRomHorse00L";
    if (strstr(acc, "00S")) return "GameRomHorse00S";
    return "GameRomHorse01";
}
static bool is_power_weapon(const char *n) {  // Weapon_(Sword|Lsword|Spear|Bow)_<digits>
    static const char *kinds[] = {"Sword_", "Lsword_", "Spear_", "Bow_"};
    if (strncmp(n, "Weapon_", 7)) return false;
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        size_t kl = strlen(kinds[k]);
        if (strncmp(n + 7, kinds[k], kl)) continue;
        const char *d = n + 7 + kl;
        if (!*d) return false;
        for (; *d; d++)
            if (*d < '0' || *d > '9') return false;
        return true;
    }
    return false;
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
static bool make_actorinfo(Err *e, const uint8_t *src, size_t n, Puppet **list_out, int *np, NameList *weapons, NameList *enemies,
                           uint8_t **out, size_t *out_n) {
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
    // the horses (body, mane, saddle, reins) with a model, and the names whose attack power the runtime reads
    for (int i = 0; i < acts->v.arr.n; i++) {
        BymlNode *a = &acts->v.arr.items[i];
        const char *nm = node_str(a, "name"), *bf = node_str(a, "bfres"), *mm = node_str(a, "mainModel");
        if (!nm) continue;
        if (is_power_weapon(nm) && !names_add(weapons, nm)) { fail(e, "out of memory"); goto done; }
        if (!strncmp(nm, "Enemy_", 6) && strlen(nm) < 80 && !names_add(enemies, nm)) { fail(e, "out of memory"); goto done; }
        if (!horse_kind(nm) || !bf || !mm || !*bf || !*mm) continue;
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        char pn[96];
        snprintf(pn, sizeof pn, "Dm_CoopH_%s", nm);
        puppet_set(np_, pn, bf, mm, nm);
        np_->horse = true;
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
        // (no mainModel but a bfres: the amiibo / Guardian weapons, whose own model list has the folder and no Unit list: 13 in 1.0.0)
        if (!nm || !bf || !*bf || !weapon_name_ok(nm)) continue;
        bool nounit = !mm || !*mm;
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        char pn[96], mu[96];
        snprintf(pn, sizeof pn, "Dm_CoopW_%s", nm + 7);
        snprintf(mu, sizeof mu, "CoopW_%s", nm + 7);
        puppet_set(np_, pn, bf, nounit ? "" : mm, nm);
        snprintf(np_->model_user, sizeof np_->model_user, "%s", mu);
        np_->gear = true, np_->no_unit = nounit;
        // a melee weapon keeps its effect set (trails, flames), every weapon its sound set (swings)
        const char *el = node_str(a, "elink"), *sl = node_str(a, "slink");
        bool melee = !strncmp(nm + 7, "Sword_", 6) || !strncmp(nm + 7, "Lsword_", 7) || !strncmp(nm + 7, "Spear_", 6);
        if (melee && el && strcmp(el, "Dummy")) snprintf(np_->elink, sizeof np_->elink, "%s", el);
        if (sl && strcmp(sl, "Dummy")) snprintf(np_->slink, sizeof np_->slink, "%s", sl);
    }
    // what the player can hold from the pouch (fruit, ore, meat, monster parts...): Dm_CoopW_<actor name> (coop_avatar.inc)
    for (int i = 0; i < acts->v.arr.n; i++) {
        BymlNode *a = &acts->v.arr.items[i];
        const char *nm = node_str(a, "name"), *pr = node_str(a, "profile"), *bf = node_str(a, "bfres"), *mm = node_str(a, "mainModel");
        if (!nm || !pr || !bf || !mm || !*bf || !*mm || strncmp(nm, "Item_", 5) || strcmp(pr, "Item") || strlen(nm) > 31) continue;
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        char pn[96], mu[96];
        snprintf(pn, sizeof pn, "Dm_CoopW_%s", nm);
        snprintf(mu, sizeof mu, "CoopW_%s", nm);
        puppet_set(np_, pn, bf, mm, "");
        snprintf(np_->model_user, sizeof np_->model_user, "%s", mu);
        np_->gear = true;
    }
    {
        // name, folder, unit, real actor, model user ("" keep_model: the glider), the actor whose elink / slink the puppet keeps (6th: optional)
        static const char *const extra[][6] = {
            {"Dm_CoopSword", "Weapon_Sword_001", "Weapon_Sword_001", "Weapon_Sword_001", "CoopSword"},
            {"Dm_CoopW_Slate", "Item_Conductor", "Item_Conductor", "Item_Conductor", "CoopW_Slate"},
            {"Dm_CoopGlider", "", "", "", ""},
            // carried props (protocol 21) and the arrows on the string / enemy shots (build_overlay.py carried_props)
            {"Dm_CoopW_RemoteBomb", "Item_RemoteBomb", "Item_RemoteBomb", "", "CoopW_RemoteBomb", "RemoteBomb"},
            {"Dm_CoopW_RemoteBombCube", "Item_RemoteBombCube", "Item_RemoteBombCube", "", "CoopW_RemoteBombCube", "RemoteBombCube"},
            {"Dm_CoopW_RemoteBomb2", "Item_RemoteBomb", "Item_RemoteBomb", "", "CoopW_RemoteBomb2", "RemoteBomb2"},
            {"Dm_CoopW_RemoteBombCube2", "Item_RemoteBombCube", "Item_RemoteBombCube", "", "CoopW_RemoteBombCube2", "RemoteBombCube2"},
            {"Dm_CoopW_Barrel", "Obj_Barrel_A", "Obj_Barrel_A", "", "CoopW_Barrel"},
            {"Dm_CoopW_BarrelBomb", "Obj_BarrelBomb_A", "Obj_BarrelBomb_A_01", "", "CoopW_BarrelBomb"},
            {"Dm_CoopW_Pot", "Obj_Pot_A", "Obj_Pot_A_01", "", "CoopW_Pot"},
            {"Dm_CoopW_KorokStone", "FldObj_KorokStone_A", "FldObj_KorokStone_A_03", "", "CoopW_KorokStone"},
            {"Dm_CoopW_FldObj_KorokStoneLift_A_01", "FldObj_KorokStone_A", "FldObj_KorokStone_A_03", "",
             "CoopW_FldObj_KorokStoneLift_A_01"},
            {"Dm_CoopW_NormalArrow", "Weapon_Arrow_001", "Weapon_Arrow_001", "", "CoopW_NormalArrow", "NormalArrow"},
            {"Dm_CoopW_BombArrow_A", "Weapon_Arrow_002", "Weapon_Arrow_002", "", "CoopW_BombArrow_A", "BombArrow_A"},
            {"Dm_CoopW_ElectricArrow", "Weapon_Arrow_004", "Weapon_Arrow_004", "", "CoopW_ElectricArrow", "ElectricArrow"},
            {"Dm_CoopW_FireArrow", "Weapon_Arrow_005", "Weapon_Arrow_005", "", "CoopW_FireArrow", "FireArrow"},
            {"Dm_CoopW_IceArrow", "Weapon_Arrow_006", "Weapon_Arrow_006", "", "CoopW_IceArrow", "IceArrow"},
            {"Dm_CoopW_AncientArrow", "Weapon_Arrow_007", "Weapon_Arrow_007", "", "CoopW_AncientArrow", "AncientArrow"},
            {"Dm_CoopW_OctRock", "Enemy_Octarock", "Octarock_Rock", "", "CoopW_OctRock"},
            {"Dm_CoopW_OctRockSnow", "Enemy_Octarock", "Octarock_RockSnow", "", "CoopW_OctRockSnow"},
            {"Dm_CoopW_RockWeapon", "Obj_Rock_Weapon", "Rock_Weapon", "", "CoopW_RockWeapon"},
            {"Dm_CoopW_GiantRock", "Enemy_Giant", "Enemy_Giant_Stone", "", "CoopW_GiantRock"},
        };
        for (size_t k = 0; k < sizeof extra / sizeof extra[0]; k++) {
            Puppet *np_ = puppet_push(&list, &cnt, &cap);
            if (!np_) { fail(e, "out of memory"); goto done; }
            puppet_set(np_, extra[k][0], extra[k][1], extra[k][2], extra[k][3]);
            snprintf(np_->model_user, sizeof np_->model_user, "%s", extra[k][4]);
            np_->gear = true;
            np_->keep_model = !extra[k][1][0];
            int fr = extra[k][5] ? find_actor(acts, extra[k][5]) : -1;  // (the real actor's effect and sound sets: the arrow's trail, the bomb's fuse)
            const char *fe = fr >= 0 ? node_str(&acts->v.arr.items[fr], "elink") : NULL, *fs = fr >= 0 ? node_str(&acts->v.arr.items[fr], "slink") : NULL;
            if (fe && strcmp(fe, "Dummy") && strlen(fe) < sizeof np_->elink) snprintf(np_->elink, sizeof np_->elink, "%s", fe);
            if (fs && strcmp(fs, "Dummy") && strlen(fs) < sizeof np_->slink) snprintf(np_->slink, sizeof np_->slink, "%s", fs);
        }
    }
    {  // the effect emitters (the bomb's and the Guardian beam's effect sets): no model, no physics, only an elink / slink
        static const char *const fxs[][3] = {{"Dm_CoopFxBeam", "PlayerBeam", "PlayerBeam"}, {"Dm_CoopFxBomb", "Bomb", "RemoteBomb"}, {"Dm_CoopFxSign", "Chemical", "Chemical"}};
        for (size_t k = 0; k < sizeof fxs / sizeof fxs[0]; k++) {
            Puppet *np_ = puppet_push(&list, &cnt, &cap);
            if (!np_) { fail(e, "out of memory"); goto done; }
            puppet_set(np_, fxs[k][0], "", "", "");
            snprintf(np_->elink, sizeof np_->elink, "%s", fxs[k][1]);
            snprintf(np_->slink, sizeof np_->slink, "%s", fxs[k][2]);
            np_->gear = true, np_->keep_model = true, np_->fx = true;  // (as the bodies: Dm_PlayerStole2's entry, its model replaced by Dummy in the pack)
        }
    }
    // the other player's collision bodies (runtime/coop_collide.inc): physics only, no model; only when their physics were made
    for (int k = 0; k < 2 && g_body_phys[k]; k++) {
        Puppet *np_ = puppet_push(&list, &cnt, &cap);
        if (!np_) { fail(e, "out of memory"); goto done; }
        puppet_set(np_, k ? "Dm_CoopHorseBody" : "Dm_CoopBody", "", "", "");
        np_->gear = true, np_->keep_model = true, np_->body = true;  // (gear: listed in coop_gear.txt; keep_model: Dm_PlayerStole2's entry as it is)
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
        int gp = find_actor(acts, "GameROMPlayer");
        const char *pe = gp >= 0 ? node_str(&acts->v.arr.items[gp], "elink") : NULL, *ps = gp >= 0 ? node_str(&acts->v.arr.items[gp], "slink") : NULL;
        if (pe) snprintf(list[0].elink, sizeof list[0].elink, "%s", pe);
        if (ps) snprintf(list[0].slink, sizeof list[0].slink, "%s", ps);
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
        if (p->horse) {  // (the real horse's bounds, as the reference)
            int ri = find_actor(acts, p->real);
            static const char *const keys[] = {"aabbMin", "aabbMax", "boundingForTraverse"};
            for (size_t k = 0; ri >= 0 && k < sizeof keys / sizeof keys[0]; k++) {
                BymlNode *dst = byml_hash_get(&entry, keys[k]), *src = byml_hash_get(&acts->v.arr.items[ri], keys[k]);
                BymlNode tmp = {0};
                if (!dst || !src || !byml_node_clone(&tmp, src)) continue;
                byml_node_free(dst);
                *dst = tmp;
            }
        }
        if (!p->keep_model) byml_hash_remove(&entry, "elink");  // (the glider keeps the paraglider's effect set and model)
        if ((p->elink[0] && !byml_hash_set_string(&entry, "elink", p->elink)) || (p->slink[0] && !byml_hash_set_string(&entry, "slink", p->slink))) {
            byml_node_free(&entry);
            fail(e, "out of memory");
            goto done;
        }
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
    {  // the bomb blast (build_boom): BarrelBomb's entry under another name, as the reference
        int bi = find_actor(acts, "BarrelBomb");
        BymlNode entry = {0};
        if (bi >= 0 && byml_node_clone(&entry, &acts->v.arr.items[bi])) {
            uint32_t crc = botw_name_hash("Dm_CoopBoom");
            int at = 0;
            while (at < hashes->v.arr.n && (uint32_t)node_int(&hashes->v.arr.items[at]) < crc) at++;
            BymlNode h = {0};
            if (crc > 0x7FFFFFFFu) h.type = BYML_UINT, h.v.u = crc;
            else h.type = BYML_INT, h.v.i = (int32_t)crc;
            if (!byml_hash_set_string(&entry, "name", "Dm_CoopBoom") || !byml_hash_set_float(&entry, "traverseDist", 99999.0f) ||
                !byml_arr_insert(hashes, at, &h) || !byml_arr_insert(acts, at, &entry))
                byml_node_free(&entry);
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
    if (!p->keep_model && (!set_str(e, t, "ModelUser", model_user) || !set_str(e, t, "ElinkUser", p->elink[0] ? p->elink : "Dummy"))) goto done;
    if (p->slink[0] && !set_str(e, t, "SlinkUser", p->slink)) goto done;
    if (!p->gear && !set_str(e, t, "ASUser", "CoopArmor")) goto done;  // (gear keeps stole's ASUser: DemoDummy)
    if (!aamp_from_sarc(e, stole, "Actor/GeneralParamList/Dm_PlayerStole2.bgparamlist", &gparam)) goto done;
    if (!p->keep_model) {
        AampObj *ev = need_obj(e, &gparam.root, "Event");
        if (!ev || !set_str(e, ev, "VisibleOffActor1", "")) goto done;
    }

    if (p->fx) {  // an effect emitter: no model, no physics, no AS; its elink / slink and stole's AI program
        if (!set_str(e, t, "ModelUser", "Dummy") || !set_str(e, t, "ElinkUser", p->elink) || !set_str(e, t, "ASUser", "Dummy")) goto done;
        goto links;
    }
    if (p->body) {  // a collision body: only physics (no model, effects or AS; stole's AI program stays)
        int hb = !strcmp(p->name, "Dm_CoopHorseBody");
        char phys[32];
        snprintf(phys, sizeof phys, "%s", hb ? "CoopHorseBody" : "CoopLinkE");
        if (!g_body_phys[hb] || !set_str(e, t, "ModelUser", "Dummy") || !set_str(e, t, "ElinkUser", "Dummy") ||
            !set_str(e, t, "ASUser", "Dummy") || !set_str(e, t, "PhysicsUser", phys))
            goto done;
        snprintf(path, sizeof path, "Actor/Physics/%s.bphysics", phys);
        if (!sarc_add(pack, path, g_body_phys[hb], g_body_phys_n[hb], 0)) { fail(e, "out of memory"); goto done; }
        goto links;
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
    if (!base || !u0 || !set_str(e, base, "Folder", p->folder)) goto done;
    if (p->no_unit) {  // (the real model list has none: the folder's model alone)
        for (int i = 0; i < md->nlists; i++)
            if (md->lists[i].name == botw_name_hash("Unit")) {
                aamp_list_free_contents(&md->lists[i]);
                memmove(&md->lists[i], &md->lists[i + 1], (size_t)(md->nlists - i - 1) * sizeof md->lists[0]);
                md->nlists--;
                break;
            }
    } else if (!set_str(e, u0, "UnitName", p->unit)) goto done;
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
        if (p->as_user[0] && real) {  // a weapon with animations of its own (Master Sword's true form, the Guardian swords...): its list and AS files, unchanged
            snprintf(path, sizeof path, "Actor/ASList/%s.baslist", p->as_user);
            SarcFile *rl = sarc_find(real, path);
            if (!rl || !set_str(e, t, "ASUser", p->as_user) || !sarc_add(pack, path, rl->data, rl->size, 0)) {
                if (!rl) fail(e, "weapon pack lacks %s", path);
                else if (!e->why || !e->why[0]) fail(e, "out of memory");
                goto done;
            }
            for (int i = 0; i < real->count; i++) {
                const SarcFile *s = &real->files[i];
                if (strncmp(s->name, "Actor/AS/", 9)) continue;
                if (!sarc_add(pack, s->name, s->data, s->size, 0)) { fail(e, "out of memory"); goto done; }
            }
        }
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

// ------------------------------------------------------------------ horse puppet packs
// Dm_CoopH_<real>: a physics-free NPC puppet (AI DemoDummy) with the real horse actor's model and the horse BODY's AS
// list and AS files, so it plays the horse's own AS sent by the other game (runtime/coop_horse.inc). Mane, saddle and
// reins are separate actors in the game (bound to the horse's skeleton in code): each puppet gets the body's AnmTarget
// (slots) and AS list. A mane also gets the mane's own Collar* AS (the coat colour). Port of make_horse_pack and
// cloth_physics of build_overlay.py; an accessory keeps its cloth (the mane, tail, reins sway) as a cloth-only copy of
// its physics.
static const char *aamp_str(AampObj *o, const char *name) {
    AampParam *p = o ? aamp_param_get(o, botw_name_hash(name)) : NULL;
    return p && p->str ? p->str : NULL;
}

// The puppet's cloth: a cloth-only copy of the real actor's physics (rigid bodies, ragdoll, controller and contacts
// off), under its own name, and the cloth files. A puppet with PhysicsUser Dummy hangs stiff. Best effort: no cloth, no change.
static void horse_cloth(SarcArchive *rp, AampObj *real_lt, AampObj *t, SarcArchive *pack) {
    const char *pu = aamp_str(real_lt, "PhysicsUser");
    char path[256], own[128];
    Aamp pio = {0};
    if (!pu || !*pu || !strcmp(pu, "Dummy") || strlen(pu) > 100) return;
    snprintf(path, sizeof path, "Actor/Physics/%s.bphysics", pu);
    SarcFile *f = sarc_find(rp, path);
    if (!f || !aamp_read(f->data, f->size, &pio)) goto done;
    AampList *ps = aamp_list_get(&pio.root, botw_name_hash("ParamSet"));
    AampObj *flags = ps && ps->nobjs ? &ps->objs[0] : NULL;
    AampParam *uc = flags ? aamp_param_get(flags, botw_name_hash("use_cloth")) : NULL;
    if (!uc || uc->type != AAMP_BOOL || !uc->data || !uc->data[0] || !aamp_list_get(ps, botw_name_hash("Cloth"))) goto done;
    static const char *const off[] = {"use_rigid_body_set_num", "use_ragdoll", "use_support_bone", "use_character_controller",
                                      "use_contact_info", "use_edge_rigid_body_num"};
    for (size_t k = 0; k < sizeof off / sizeof off[0]; k++) {
        AampParam *p = aamp_param_get(flags, botw_name_hash(off[k]));
        if (!p) continue;
        if (p->type == AAMP_BOOL) aamp_param_set_bool(p, false);
        else if (p->type == AAMP_INT || p->type == AAMP_U32) aamp_param_set_int(p, 0);
    }
    uint32_t cloth = botw_name_hash("Cloth");
    int keep = 0;
    for (int i = 0; i < ps->nlists; i++) {  // (every list but Cloth goes)
        if (ps->lists[i].name == cloth) ps->lists[keep++] = ps->lists[i];
        else aamp_list_free_contents(&ps->lists[i]);
    }
    ps->nlists = keep;
    snprintf(own, sizeof own, "CoopH_%s", pu);
    AampParam *mine = aamp_param_get(t, botw_name_hash("PhysicsUser"));
    if (!mine || !aamp_param_set_string(mine, own)) goto done;
    size_t n;
    uint8_t *d = aamp_write(&pio, &n);
    if (!d) { aamp_param_set_string(mine, "Dummy"); goto done; }
    snprintf(path, sizeof path, "Actor/Physics/%s.bphysics", own);
    bool ok = sarc_add(pack, path, d, n, 0);
    free(d);
    for (int i = 0; ok && i < rp->count; i++)
        if (!strncmp(rp->files[i].name, "Physics/Cloth/", 14))
            ok = sarc_add(pack, rp->files[i].name, rp->files[i].data, rp->files[i].size, strstr(rp->files[i].name, ".hk") ? 0x1000 : 0);
    if (!ok) aamp_param_set_string(mine, "Dummy");  // (the cloth is not all there: stiff, as without)
done:
    aamp_free(&pio);
}

// The body's AS list plus the mane's Collar* defines and anim resources (sorted by name: the game binary-searches them)
static bool horse_mane_aslist(Err *e, SarcArchive *bp, const char *body_as, SarcArchive *rp, const char *real_as, Aamp *out) {
    Aamp ml = {0};
    char path[256];
    AsRow *rows = NULL;
    int nrows = 0;
    bool ok = false;
    snprintf(path, sizeof path, "Actor/ASList/%s.baslist", body_as);
    if (!aamp_from_sarc(e, bp, path, out)) return false;
    snprintf(path, sizeof path, "Actor/ASList/%s.baslist", real_as);
    if (!aamp_from_sarc(e, rp, path, &ml)) goto done;
    AampList *reses = need_list(e, &out->root, "AddReses"), *mres = aamp_list_get(&ml.root, botw_name_hash("AddReses"));
    AampList *defs = need_list(e, &out->root, "ASDefines"), *mdefs = aamp_list_get(&ml.root, botw_name_hash("ASDefines"));
    if (!reses || !defs) goto done;
    uint32_t anim = botw_name_hash("Anim");
    for (int i = 0; mres && i < mres->nobjs; i++) {
        AampParam *ma = aamp_param_get(&mres->objs[i], anim);
        bool have = false;
        for (int j = 0; ma && ma->str && j < reses->nobjs && !have; j++) {
            AampParam *a = aamp_param_get(&reses->objs[j], anim);
            have = a && a->str && !strcmp(a->str, ma->str);
        }
        if (have || !ma) continue;
        AampObj tmp = {0};
        char key[32];
        snprintf(key, sizeof key, "AddRes_%d", reses->nobjs);
        if (!aamp_obj_clone(&tmp, &mres->objs[i])) { fail(e, "out of memory"); goto done; }
        AampObj *no = aamp_list_add_obj(reses, botw_name_hash(key));
        if (!no) { fail(e, "out of memory"); goto done; }
        *no = tmp;
        no->name = botw_name_hash(key);
    }
    rows = calloc((size_t)(defs->nobjs + (mdefs ? mdefs->nobjs : 0) + 1), sizeof *rows);
    if (!rows) { fail(e, "out of memory"); goto done; }
    for (int pass = 0; pass < 2; pass++) {
        AampList *src = pass ? mdefs : defs;
        for (int i = 0; src && i < src->nobjs; i++) {
            const char *nm = aamp_str(&src->objs[i], "Name"), *fn = aamp_str(&src->objs[i], "Filename");
            if (!nm || !fn || (pass && strncmp(nm, "Collar", 6))) continue;
            bool dup_name = false;
            for (int j = 0; j < nrows && !dup_name; j++) dup_name = !strcmp(rows[j].name, nm);
            if (dup_name) continue;
            rows[nrows].name = dup(nm), rows[nrows].file = dup(fn);
            nrows++;
            if (!rows[nrows - 1].name || !rows[nrows - 1].file) { fail(e, "out of memory"); goto done; }
        }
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
            goto done;
        }
    }
    ok = true;
done:
    for (int i = 0; i < nrows; i++) free(rows[i].name), free(rows[i].file);
    free(rows);
    aamp_free(&ml);
    if (!ok) aamp_free(out);
    return ok;
}

// real: the horse actor's pack (rp); body: the pack whose AS list it plays (bp; the same pack for a body)
static bool make_horse_pack(Err *e, SarcArchive *stole, const char *real, SarcArchive *rp, const char *body, SarcArchive *bp,
                            SarcArchive *pack) {
    bool ok = false;
    Aamp rl = {0}, bl = {0}, link = {0}, gparam = {0}, models = {0}, bm = {0}, aslist = {0};
    char path[300], name[112], own_model[112], own_as[240];
    snprintf(name, sizeof name, "Dm_CoopH_%s", real);
    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", real);
    if (!aamp_from_sarc(e, rp, path, &rl)) goto done;
    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", body);
    if (!aamp_from_sarc(e, bp, path, &bl)) goto done;
    AampObj *rt = need_obj(e, &rl.root, "LinkTarget"), *bt = need_obj(e, &bl.root, "LinkTarget");
    const char *model_user = aamp_str(rt, "ModelUser"), *real_as = aamp_str(rt, "ASUser"), *as_user = aamp_str(bt, "ASUser"),
               *body_model = aamp_str(bt, "ModelUser");
    if (!model_user || !as_user || !body_model || !real_as) { fail(e, "no ModelUser / ASUser in the ActorLink"); goto done; }
    bool accessory = strcmp(real, body) != 0, mane = accessory && !strncmp(real, "Horse_Link_Mane", 15);
    snprintf(own_model, sizeof own_model, "CoopH_%s", real);
    if (mane) snprintf(own_as, sizeof own_as, "CoopH_%s_%s", as_user, real);
    else snprintf(own_as, sizeof own_as, "CoopH_%s", as_user);

    sarc_init(pack);
    pack->hash_mul = stole->hash_mul;
    SarcFile *f = sarc_find(stole, "Actor/AIProgram/DemoDummy.baiprog");
    if (!f) { fail(e, "stole pack has no DemoDummy.baiprog"); goto fail_pack; }
    if (!sarc_add(pack, "Actor/AIProgram/DemoDummy.baiprog", f->data, f->size, 0)) { fail(e, "out of memory"); goto fail_pack; }

    if (!aamp_from_sarc(e, stole, "Actor/ActorLink/Dm_PlayerStole2.bxml", &link)) goto fail_pack;
    AampObj *t = need_obj(e, &link.root, "LinkTarget");
    if (!t || !set_str(e, t, "GParamUser", name) || !set_str(e, t, "ProfileUser", "NPC") || !set_str(e, t, "ElinkUser", "Dummy") ||
        !set_str(e, t, "ModelUser", own_model) || !set_str(e, t, "ASUser", own_as))
        goto fail_pack;
    if (!aamp_from_sarc(e, stole, "Actor/GeneralParamList/Dm_PlayerStole2.bgparamlist", &gparam)) goto fail_pack;
    AampObj *ev = need_obj(e, &gparam.root, "Event");
    if (!ev || !set_str(e, ev, "VisibleOffActor1", "")) goto fail_pack;

    // the real model list, no lock-on / talk prompt; an accessory takes the body's animation targets (slots)
    snprintf(path, sizeof path, "Actor/ModelList/%s.bmodellist", model_user);
    if (!aamp_from_sarc(e, rp, path, &models)) goto fail_pack;
    AampObj *att = aamp_obj_get(&models.root, botw_name_hash("Attention"));
    AampParam *ia = att ? aamp_param_get(att, botw_name_hash("IsEnableAttention")) : NULL;
    if (ia && ia->type == AAMP_BOOL) aamp_param_set_bool(ia, false);
    if (accessory) {
        snprintf(path, sizeof path, "Actor/ModelList/%s.bmodellist", body_model);
        if (!aamp_from_sarc(e, bp, path, &bm)) goto fail_pack;
        AampList *src = need_list(e, &bm.root, "AnmTarget"), copy;
        if (!src) goto fail_pack;
        if (!aamp_list_clone(&copy, src)) { aamp_list_free_contents(&copy); fail(e, "out of memory"); goto fail_pack; }
        AampList *dst = aamp_list_get(&models.root, botw_name_hash("AnmTarget"));
        if (dst) aamp_list_free_contents(dst);
        else dst = aamp_list_add_list(&models.root, botw_name_hash("AnmTarget"));
        if (!dst) { aamp_list_free_contents(&copy); fail(e, "out of memory"); goto fail_pack; }
        *dst = copy;
    }
    snprintf(path, sizeof path, "Actor/ModelList/%s.bmodellist", own_model);
    if (!add_aamp_file(e, pack, path, &models)) goto fail_pack;

    // the AS list and the AS files of the body (a mane: and its Collar* files)
    snprintf(path, sizeof path, "Actor/ASList/%s.baslist", own_as);
    if (mane) {
        if (!horse_mane_aslist(e, bp, as_user, rp, real_as, &aslist) || !add_aamp_file(e, pack, path, &aslist)) goto fail_pack;
    } else {
        char src[256];
        snprintf(src, sizeof src, "Actor/ASList/%s.baslist", as_user);
        SarcFile *al = sarc_find(bp, src);
        if (!al) { fail(e, "no %s", src); goto fail_pack; }
        if (!sarc_add(pack, path, al->data, al->size, 0)) { fail(e, "out of memory"); goto fail_pack; }
    }
    for (int i = 0; i < bp->count; i++)
        if (!strncmp(bp->files[i].name, "Actor/AS/", 9) && !sarc_add(pack, bp->files[i].name, bp->files[i].data, bp->files[i].size, 0)) {
            fail(e, "out of memory");
            goto fail_pack;
        }
    for (int i = 0; mane && i < rp->count; i++)
        if (!strncmp(rp->files[i].name, "Actor/AS/", 9) && strstr(rp->files[i].name, "_Collar") &&
            !sarc_add(pack, rp->files[i].name, rp->files[i].data, rp->files[i].size, 0)) {
            fail(e, "out of memory");
            goto fail_pack;
        }
    if (accessory) horse_cloth(rp, rt, t, pack);

    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", name);
    if (!add_aamp_file(e, pack, path, &link)) goto fail_pack;
    snprintf(path, sizeof path, "Actor/GeneralParamList/%s.bgparamlist", name);
    if (!add_aamp_file(e, pack, path, &gparam)) goto fail_pack;
    ok = true;
    goto done;
fail_pack:
    sarc_free(pack);
done:
    aamp_free(&rl), aamp_free(&bl), aamp_free(&link), aamp_free(&gparam), aamp_free(&models), aamp_free(&bm), aamp_free(&aslist);
    return ok;
}

// One actor pack of the game, opened (read() + Yaz0 + SARC; the buffers stay until rom_pack_close)
typedef struct { uint8_t *raw; SarcArchive a; bool open; } RomPack;
static bool rom_pack_open(CoopRomRead read, void *ud, const char *actor, RomPack *p) {
    char rp[200];
    size_t zn = 0, n = 0;
    memset(p, 0, sizeof *p);
    snprintf(rp, sizeof rp, "Actor/Pack/%s.sbactorpack", actor);
    uint8_t *z = read(ud, rp, &zn);
    if (!z) return false;
    p->raw = yaz0_decompress(z, zn, &n);
    free(z);
    p->open = p->raw && sarc_read(p->raw, n, false, &p->a);
    return p->open;
}
static void rom_pack_close(RomPack *p) {
    if (p->open) sarc_free(&p->a);
    free(p->raw);
    memset(p, 0, sizeof *p);
}

// A real actor's pack: in TitleBG.pack (where the game keeps the bombs, the arrows, the player) or a file of its own.
static bool real_pack_open(CoopRomRead read, void *ud, SarcArchive *title, const char *actor, uint8_t **raw, SarcArchive *out) {
    char rp[200];
    size_t n = 0, zn = 0;
    snprintf(rp, sizeof rp, "Actor/Pack/%s.sbactorpack", actor);
    SarcFile *tf = sarc_find(title, rp);
    uint8_t *z = NULL;
    *raw = NULL;
    if (tf) *raw = yaz0_decompress(tf->data, tf->size, &n);
    else if ((z = read(ud, rp, &zn))) *raw = yaz0_decompress(z, zn, &n);
    free(z);
    if (*raw && sarc_read(*raw, n, false, out)) return true;
    free(*raw);
    *raw = NULL;
    return false;
}

typedef struct { char *v; size_t n, cap; } TextBuf;
static bool text_add(TextBuf *b, const char *s) {
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->n + l + 1) nc *= 2;
        char *nv = realloc(b->v, nc);
        if (!nv) return false;
        b->v = nv, b->cap = nc;
    }
    memcpy(b->v + b->n, s, l + 1);
    b->n += l;
    return true;
}

// The AS list of a real weapon (its pack in real): when the ActorLink's ASUser has a list with defines (the common "EquipItemCommon"
// has none), p->as_user is set and "<real actor> <AS name>..." (list order) goes to *tb. 1 found, 0 none, -1 out of memory.
static int weapon_as(SarcArchive *real, Puppet *p, TextBuf *tb) {
    char path[256];
    snprintf(path, sizeof path, "Actor/ActorLink/%s.bxml", p->real);
    SarcFile *f = sarc_find(real, path);
    Aamp rl = {0};
    if (!f || !aamp_read(f->data, f->size, &rl)) return 0;
    AampObj *lt = aamp_obj_get(&rl.root, botw_name_hash("LinkTarget"));
    AampParam *au = lt ? aamp_param_get(lt, botw_name_hash("ASUser")) : NULL;
    char user[64] = "";
    if (au && au->str && strlen(au->str) < 32) snprintf(user, sizeof user, "%s", au->str);
    aamp_free(&rl);
    if (!*user || !strcmp(user, "Dummy") || !word_chars(user)) return 0;
    snprintf(path, sizeof path, "Actor/ASList/%s.baslist", user);
    SarcFile *bf = sarc_find(real, path);
    Aamp al = {0};
    if (!bf || !aamp_read(bf->data, bf->size, &al)) return 0;
    AampList *defs = aamp_list_get(&al.root, botw_name_hash("ASDefines"));
    int r = 0;
    size_t mark = tb->n;
    if (defs && defs->nobjs > 0) {
        bool good = text_add(tb, p->real);
        r = good ? 1 : -1;
        for (int k = 0; good && k < defs->nobjs; k++) {
            char key[32];
            snprintf(key, sizeof key, "ASDefine_%d", k);
            AampObj *o = aamp_obj_get(defs, botw_name_hash(key));
            AampParam *np = o ? aamp_param_get(o, botw_name_hash("Name")) : NULL;
            if (!np || !np->str || !*np->str || !word_chars(np->str)) { r = 0; break; }  // (a list this cannot name: the puppet keeps DemoDummy)
            if (!text_add(tb, " ") || !text_add(tb, np->str)) { r = -1; break; }
        }
        if (r == 1 && !text_add(tb, "\n")) r = -1;
        if (r == 1) snprintf(p->as_user, sizeof p->as_user, "%s", user);
        else if (tb->v) tb->v[tb->n = mark] = 0;
    }
    aamp_free(&al);
    return r;
}

// ---- the collision bodies (build_overlay.py avatar_physics / horse_body_physics; runtime/coop_collide.inc)
static bool phys_vec3(AampObj *o, const char *name, float x, float y, float z) {
    AampParam *p = o ? aamp_param_get(o, botw_name_hash(name)) : NULL;
    if (!p || p->type != AAMP_VEC3 || !p->data || p->size < 12) return false;
    float v[3] = {x, y, z};
    memcpy(p->data, v, 12);  // (little-endian floats, as the file keeps them: the target is little-endian too)
    return true;
}
// Mannequin.bphysics (one Keyframed capsule r 0.4 from the feet to 1.9 m, layer EntityObject) with the nav mesh cutting off;
// horse: the same capsule 0.55 m thick lying along +z from the chest (z 1.1) to the rump (z -0.8) at 1.25 m. A body that cannot
// be made leaves g_body_phys empty: the overlay then has no body actors and the runtime goes without collision.
static void make_body_physics(CoopRomRead read, void *ud) {
    RomPack rp;
    for (int k = 0; k < 2; k++) free(g_body_phys[k]), g_body_phys[k] = NULL, g_body_phys_n[k] = 0;
    if (!rom_pack_open(read, ud, "Mannequin_001_Head", &rp)) return;
    SarcFile *f = sarc_find(&rp.a, "Actor/Physics/Mannequin.bphysics");
    for (int k = 0; f && k < 2; k++) {
        Aamp a = {0};
        bool ok = aamp_read(f->data, f->size, &a);
        AampList *l = ok ? aamp_list_get(&a.root, botw_name_hash("ParamSet")) : NULL;
        l = l ? aamp_list_get(l, botw_name_hash("RigidBodySet")) : NULL;
        l = l ? aamp_list_get(l, botw_name_hash("RigidBodySet_0")) : NULL;
        l = l ? aamp_list_get(l, botw_name_hash("RigidBody_0")) : NULL;
        AampObj *body = l ? aamp_obj_get(l, 948250248u) : NULL;
        AampObj *shape = l ? aamp_obj_get(l, botw_name_hash("ShapeParam_0")) : NULL;
        AampParam *nav = body ? aamp_param_get(body, botw_name_hash("navmesh")) : NULL;
        ok = ok && body && shape && nav && aamp_param_set_string(nav, "NOT_USE");  // (a moving player must not cut the nav mesh enemies walk on)
        if (ok && k) {
            AampParam *rad = aamp_param_get(shape, botw_name_hash("radius"));
            ok = phys_vec3(body, "center_of_mass", 0.0f, 1.25f, 0.15f) && phys_vec3(body, "bounding_center", 0.0f, 1.25f, 0.15f) &&
                 phys_vec3(body, "bounding_extents", 1.1f, 1.1f, 3.0f) && phys_vec3(shape, "translate_0", 0.0f, 1.25f, 1.1f) &&
                 phys_vec3(shape, "translate_1", 0.0f, 1.25f, -0.8f) && rad && aamp_param_set_f32(rad, 0.55f);
        }
        if (ok) g_body_phys[k] = aamp_write(&a, &g_body_phys_n[k]);
        aamp_free(&a);
        if (!g_body_phys[k]) {  // (both or none: the runtime's two bodies are one feature)
            free(g_body_phys[0]), g_body_phys[0] = NULL, g_body_phys_n[0] = 0;
            break;
        }
    }
    rom_pack_close(&rp);
}

// Builds every horse puppet pack (one at a time: written, sized, freed) and lists the names of those that worked. A horse
// that cannot be built is skipped (its ActorInfo entry stays, unused). False only on a write error.
// The three bodies the accessories play (GameRomHorse01 / 00L / 00S) stay open; the others are read when their turn comes.
static bool build_horses(Err *e, CoopRomRead read, void *ud, const char *out_dir, SarcArchive *stole, Rstb *rstb,
                         const Puppet *pups, int npups, NameList *built, int *n_skipped) {
    RomPack shared[3];
    static const char *const shared_name[3] = {"GameRomHorse01", "GameRomHorse00L", "GameRomHorse00S"};
    memset(shared, 0, sizeof shared);
    bool ok = true;
    for (int i = 0; ok && i < npups; i++) {
        if (!pups[i].horse) continue;
        const char *real = pups[i].real, *body = horse_kind(real) == 1 ? real : horse_body_for(real);
        RomPack rp, own, *bp = NULL;
        bool have_rp = rom_pack_open(read, ud, real, &rp), have_own = false;
        int si = -1;
        for (int k = 0; k < 3; k++)
            if (!strcmp(body, shared_name[k])) si = k;
        if (have_rp) {
            if (!strcmp(body, real)) bp = &rp;
            else if (si >= 0) {
                if (!shared[si].open) rom_pack_open(read, ud, body, &shared[si]);
                if (shared[si].open) bp = &shared[si];
            } else if ((have_own = rom_pack_open(read, ud, body, &own))) bp = &own;
        }
        char why[160] = "";
        Err sub = {why, sizeof why};
        SarcArchive pp;
        bool made = bp && make_horse_pack(&sub, stole, real, &rp.a, body, &bp->a, &pp);
        if (made) {
            size_t ppn = 0, ppzn = 0;
            uint8_t *raw = sarc_write(&pp, &ppn), *z = raw ? yaz0_store(raw, ppn, &ppzn) : NULL;
            char rel[200];
            snprintf(rel, sizeof rel, "romfs/Actor/Pack/%s.sbactorpack", pups[i].name);
            ok = z && rstb_add_pack(rstb, pups[i].name, ppn, &pp) && write_file(e, out_dir, rel, z, ppzn);
            if (!z) fail(e, "cannot write %s", pups[i].name);
            if (ok && !names_add(built, pups[i].name)) ok = fail(e, "out of memory");
            free(z), free(raw);
            sarc_free(&pp);
        } else {
            (*n_skipped)++;
            if (why[0]) fprintf(stderr, "[coop overlay] %s skipped: %s\n", pups[i].name, why);
        }
        if (have_own) rom_pack_close(&own);
        if (have_rp) rom_pack_close(&rp);
    }
    for (int k = 0; k < 3; k++) rom_pack_close(&shared[k]);
    return ok;
}

// "<actor> <Attack.Power>" for each name, for the runtime's friendly damage (coop_weapon_power.txt / coop_enemy_power.txt;
// the reference's format, no header). A pack without an Attack power is left out.
static bool write_powers(Err *e, CoopRomRead read, void *ud, const char *out_dir, const char *file, NameList *names) {
    size_t cap = 64, at = 0;
    char *buf = malloc(cap);
    if (!buf) return fail(e, "out of memory");
    buf[0] = 0;
    qsort(names->v, (size_t)names->n, sizeof *names->v, str_cmp);
    for (int i = 0; i < names->n; i++) {
        RomPack p;
        if (!rom_pack_open(read, ud, names->v[i], &p)) { rom_pack_close(&p); continue; }
        for (int k = 0; k < p.a.count; k++) {
            SarcFile *f = &p.a.files[k];
            if (strncmp(f->name, "Actor/GeneralParamList/", 23)) continue;
            Aamp a = {0};
            if (aamp_read(f->data, f->size, &a)) {
                AampObj *atk = aamp_obj_get(&a.root, botw_name_hash("Attack"));
                AampParam *pw = atk ? aamp_param_get(atk, botw_name_hash("Power")) : NULL;
                if (pw && (pw->type == AAMP_INT || pw->type == AAMP_U32) && pw->size >= 4) {
                    int32_t v;
                    memcpy(&v, pw->data, 4);
                    if (at + strlen(names->v[i]) + 16 > cap) {
                        cap = cap * 2 + strlen(names->v[i]) + 16;
                        char *nb = realloc(buf, cap);
                        if (!nb) { aamp_free(&a); rom_pack_close(&p); free(buf); return fail(e, "out of memory"); }
                        buf = nb;
                    }
                    at += (size_t)snprintf(buf + at, cap - at, "%s %d\n", names->v[i], (int)v);
                }
            }
            aamp_free(&a);
            break;  // (the first parameter list, as the reference)
        }
        rom_pack_close(&p);
    }
    bool ok = write_file(e, out_dir, file, (const uint8_t *)buf, at);
    free(buf);
    return ok;
}

// "<head armor> x y z": how a hood folds Link's ears (ArmorHead.EarRotate, degrees; runtime/coop_avatar.inc avx_ears_load)
static bool write_ears(Err *e, CoopRomRead read, void *ud, const char *out_dir, const Puppet *pups, int npups) {
    size_t cap = 64, at = 0;
    char *buf = malloc(cap);
    if (!buf) return fail(e, "out of memory");
    for (int i = 0; i < npups; i++) {
        const char *nm = pups[i].real;
        if (pups[i].horse || pups[i].gear || strncmp(nm, "Armor_", 6) || !strstr(nm, "_Head")) continue;
        RomPack p;
        bool oom = false;
        if (rom_pack_open(read, ud, nm, &p)) {
            for (int k = 0; k < p.a.count; k++) {
                SarcFile *f = &p.a.files[k];
                if (strncmp(f->name, "Actor/GeneralParamList/", 23)) continue;
                Aamp a = {0};
                if (aamp_read(f->data, f->size, &a)) {
                    AampObj *o = aamp_obj_get(&a.root, botw_name_hash("ArmorHead"));
                    AampParam *r = o ? aamp_param_get(o, botw_name_hash("EarRotate")) : NULL;
                    float v[3] = {0, 0, 0};
                    if (r && r->type == AAMP_VEC3 && r->data && r->size >= 12) memcpy(v, r->data, 12);
                    if (isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]) && fabsf(v[0]) + fabsf(v[1]) + fabsf(v[2]) > 0.01f) {
                        char *nb = at + strlen(nm) + 64 > cap ? realloc(buf, cap = cap * 2 + strlen(nm) + 64) : buf;
                        if (nb) buf = nb, at += (size_t)snprintf(buf + at, cap - at, "%s %g %g %g\n", nm, v[0], v[1], v[2]);
                        else oom = true;
                    }
                }
                aamp_free(&a);
                break;
            }
        }
        rom_pack_close(&p);
        if (oom) { free(buf); return fail(e, "out of memory"); }
    }
    bool ok = write_file(e, out_dir, F_EARS, (const uint8_t *)buf, at);
    free(buf);
    return ok;
}

// ------------------------------------------------------------------ the other player's bomb blast (Dm_CoopBoom)
// Port of make_boom of build_overlay.py (protocol 33): a copy of BarrelBomb whose physics has no attack sensor (the Atk rigid
// body set, AtkExplode: it hurts and breaks nothing here, the runtime applies the blast's damage itself) and whose own body
// touches nothing (EntityNoHit, keyframed). AI, effects and sounds stay BarrelBomb's. The ActorInfo entry is made in
// make_actorinfo; the runtime (coop_runes.inc) sets it off. Its name goes into coop_gear.txt, which tells the runtime it is here.
#define BOOM_ACTOR "Dm_CoopBoom"
static bool boom_physics(Err *e, Aamp *ph) {
    AampList *ps = aamp_list_get(&ph->root, botw_name_hash("ParamSet"));
    AampList *rbs = ps ? aamp_list_get(ps, botw_name_hash("RigidBodySet")) : NULL;
    if (!rbs) return fail(e, "BarrelBomb.bphysics has no RigidBodySet");
    uint32_t h_name = botw_name_hash("set_name"), h_layer = botw_name_hash("layer"), h_motion = botw_name_hash("motion_type"),
             h_navmesh = botw_name_hash("navmesh");
    int keep = 0;
    for (int i = 0; i < rbs->nlists; i++) {  // (the sets named Atk go)
        AampList *s = &rbs->lists[i];
        bool atk = false;
        for (int k = 0; k < s->nobjs; k++) {
            AampParam *p = aamp_param_get(&s->objs[k], h_name);
            if (p && p->str && !strcmp(p->str, "Atk")) atk = true;
        }
        if (atk) {
            aamp_list_free_contents(s);
            continue;
        }
        if (keep != i) rbs->lists[keep] = *s;
        keep++;
    }
    rbs->nlists = keep;
    for (int i = 0; i < ps->nobjs; i++) {
        AampParam *p = aamp_param_get(&ps->objs[i], botw_name_hash("use_rigid_body_set_num"));
        if (p) aamp_param_set_int(p, keep);
    }
    for (int i = 0; i < rbs->nlists; i++) {  // (sets are read as RigidBodySet_<n>: numbered from 0 again)
        uint32_t want = 0, have = rbs->lists[i].name;
        char nm[40];
        snprintf(nm, sizeof nm, "RigidBodySet_%d", i);
        want = botw_name_hash(nm);
        for (int k = 0; k < 16 && have != want; k++) {
            snprintf(nm, sizeof nm, "RigidBodySet_%d", k);
            if (botw_name_hash(nm) == have) rbs->lists[i].name = want;
        }
        AampList *s = &rbs->lists[i];
        for (int r = 0; r < s->nlists; r++)
            for (int k = 0; k < s->lists[r].nobjs; k++) {
                AampObj *o = &s->lists[r].objs[k];
                AampParam *l = aamp_param_get(o, h_layer);
                if (!l || !l->str || strcmp(l->str, "EntityObject")) continue;
                aamp_param_set_string(l, "EntityNoHit");
                AampParam *m = aamp_param_get(o, h_motion), *nv = aamp_param_get(o, h_navmesh);
                if (m) aamp_param_set_string(m, "Keyframed");
                if (nv) aamp_param_set_string(nv, "NOT_USE");
            }
    }
    return true;
}
// BarrelBomb's pack made into Dm_CoopBoom's, written and sized. *built: it was (false: BarrelBomb could not be read or edited, the
// blast is then simply not offered; only a write error fails).
static bool build_boom(Err *e, CoopRomRead read, void *ud, const char *out_dir, Rstb *rstb, bool *built) {
    RomPack bp;
    Aamp link = {0}, ph = {0};
    char why[160] = "";
    Err sub = {why, sizeof why};
    bool ok = true;
    *built = false;
    if (!rom_pack_open(read, ud, "BarrelBomb", &bp)) {
        fprintf(stderr, "[coop overlay] BarrelBomb is not readable: no bomb blast actor\n");
        return true;
    }
    SarcFile *ai = sarc_find(&bp.a, "Actor/AIProgram/BarrelBomb.baiprog");
    AampObj *t = NULL;
    bool good = ai && aamp_from_sarc(&sub, &bp.a, "Actor/ActorLink/BarrelBomb.bxml", &link) &&
                (t = need_obj(&sub, &link.root, "LinkTarget")) && set_str(&sub, t, "AIProgramUser", "CoopBoom") &&
                set_str(&sub, t, "PhysicsUser", "CoopBoom") && aamp_from_sarc(&sub, &bp.a, "Actor/Physics/BarrelBomb.bphysics", &ph) &&
                boom_physics(&sub, &ph) && sarc_add(&bp.a, "Actor/AIProgram/CoopBoom.baiprog", ai->data, ai->size, 0) &&
                add_aamp_file(&sub, &bp.a, "Actor/ActorLink/" BOOM_ACTOR ".bxml", &link) &&
                add_aamp_file(&sub, &bp.a, "Actor/Physics/CoopBoom.bphysics", &ph);
    if (good) {
        sarc_remove(&bp.a, "Actor/AIProgram/BarrelBomb.baiprog");
        sarc_remove(&bp.a, "Actor/ActorLink/BarrelBomb.bxml");
        sarc_remove(&bp.a, "Actor/Physics/BarrelBomb.bphysics");
        size_t n = 0, zn = 0;
        uint8_t *raw = sarc_write(&bp.a, &n), *z = raw ? yaz0_store(raw, n, &zn) : NULL;
        if (!z) {
            ok = fail(e, "cannot write " BOOM_ACTOR);
        } else if (!rstb_add_pack(rstb, BOOM_ACTOR, n, &bp.a) || !write_file(e, out_dir, "romfs/Actor/Pack/" BOOM_ACTOR ".sbactorpack", z, zn)) {
            ok = false;
            if (!e->why || !e->why[0]) fail(e, "cannot write " BOOM_ACTOR);
        } else {
            *built = true;
        }
        free(z), free(raw);
    } else {
        fprintf(stderr, "[coop overlay] %s skipped: %s\n", BOOM_ACTOR, why[0] ? why : "BarrelBomb has no AI program");
    }
    aamp_free(&link), aamp_free(&ph);
    rom_pack_close(&bp);
    return ok;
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
    NameList weapons = {0}, enemies = {0}, horses_built = {0};
    TextBuf was = {0};  // coop_weapon_as.txt
    int horses_skipped = 0;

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

    make_body_physics(read, ud);  // (the collision bodies' physics; none made: no body actors, nothing fails)
    info_z = read(ud, "Actor/ActorInfo.product.sbyml", &info_zn);
    if (!info_z) { fail(e, "cannot read ActorInfo.product.sbyml"); goto done; }
    info_raw = yaz0_decompress(info_z, info_zn, &info_n);
    if (!info_raw) { fail(e, "ActorInfo is not Yaz0"); goto done; }
    if (!make_actorinfo(e, info_raw, info_n, &pups, &npups, &weapons, &enemies, &info_new, &info_new_n)) goto done;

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
            if (pups[i].horse) continue;  // (build_horses)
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
            } else if (pups[i].gear && !strncmp(pups[i].name, "Dm_CoopW_", 9) && !strncmp(pups[i].real, "Weapon_", 7)) {
                // a weapon: its own AS list, when it has one (a pack that cannot be read: the puppet stays as it was)
                if (real_pack_open(read, ud, &title_a, pups[i].real, &real_raw, &real)) {
                    have_real = true;
                    int wa = weapon_as(&real, &pups[i], &was);
                    if (wa < 0) { sarc_free(&real); free(real_raw); fail(e, "out of memory"); good = false; break; }
                }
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
        if (!write_file(e, out_dir, F_WAS, (const uint8_t *)(was.v ? was.v : ""), was.n)) goto done;
    }
    // the horse puppets (one at a time), then the names of the ones built and the attack power tables
    if (!build_horses(e, read, ud, out_dir, &stole, &rstb, pups, npups, &horses_built, &horses_skipped)) goto done;
    bool boom_ok = false;  // (the bomb blast: build_boom, listed in coop_gear.txt)
    if (!build_boom(e, read, ud, out_dir, &rstb, &boom_ok)) goto done;
    {
        size_t cap = 64;
        for (int i = 0; i < horses_built.n; i++) cap += strlen(horses_built.v[i]) + 1;
        char *hn = malloc(cap);
        if (!hn) { fail(e, "out of memory"); goto done; }
        size_t at = (size_t)snprintf(hn, cap, "SWHORSE-ANDROID 1\n");
        for (int i = 0; i < horses_built.n; i++) at += (size_t)snprintf(hn + at, cap - at, "%s\n", horses_built.v[i]);
        bool w = write_file(e, out_dir, F_HORSE, (const uint8_t *)hn, at);
        free(hn);
        if (!w) goto done;
    }
    if (!write_powers(e, read, ud, out_dir, F_WPOWER, &weapons) || !write_powers(e, read, ud, out_dir, F_EPOWER, &enemies) ||
        !write_ears(e, read, ud, out_dir, pups, npups)) goto done;
    for (int gear = 0; gear < 2; gear++) {  // coop_armor.txt / coop_gear.txt: the puppet names, sorted (the runtime checks a name is here)
        size_t cap = 64;
        for (int i = 1; i < npups; i++) cap += strlen(pups[i].name) + 1;
        char *arm = malloc(cap);
        if (!arm) { fail(e, "out of memory"); goto done; }
        size_t at = (size_t)snprintf(arm, cap, gear ? "SWGEAR-ANDROID 1\n" : "SWARMOR-ANDROID 1\n");
        bool boom_due = gear && boom_ok;  // (Dm_CoopBoom goes in its sorted place: the runtime looks names up by bisection)
        for (int i = 1; i < npups; i++)
            if (!pups[i].horse && pups[i].gear == (bool)gear) {
                if (boom_due && strcmp(BOOM_ACTOR, pups[i].name) < 0) at += (size_t)snprintf(arm + at, cap - at, "%s\n", BOOM_ACTOR), boom_due = false;
                at += (size_t)snprintf(arm + at, cap - at, "%s\n", pups[i].name);
            }
        if (boom_due) at += (size_t)snprintf(arm + at, cap - at, "%s\n", BOOM_ACTOR);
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
    for (int k = 0; k < 2; k++) free(g_body_phys[k]), g_body_phys[k] = NULL, g_body_phys_n[k] = 0;
    names_free(&weapons), names_free(&enemies), names_free(&horses_built);
    free(was.v);
    free(pups), free(strs), free(tree), free(rstb_new), free(pack_z), free(pack_raw), free(info_new), free(info_raw), free(info_z);
    free(rstb_raw), free(rstb_z), free(stole_raw), free(stole_z), free(player_raw), free(title);
    if (have_rstb) rstb_free(&rstb);
    if (have_pack) sarc_free(&pack);
    if (have_stole) sarc_free(&stole);
    if (have_player) sarc_free(&player);
    if (have_title) sarc_free(&title_a);
    return ok;
}
