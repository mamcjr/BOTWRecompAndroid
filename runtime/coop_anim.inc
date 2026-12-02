// Part of runtime/coop.c (included there, same translation unit): what our Link is doing, as one state (COOP_ANIM_*) and an
// upper-body one (COOP_ANIM_UPPER_*), each with a counter of its action instances, sent in the state packet. The figures play
// the sent AS trees (coop_avatar.inc); the states are what the other rules go by: cut grass (coop_grass.inc), the Korok Leaf's
// gust (coop_gusts.inc), friendly damage (coop_pvp.inc). Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT,
// Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): classify, classify_upper, idle_variant and the
// counters of runtime/coop/avatar.inc. The AS names are read from the layers (as_layer_name), without a guest call.
static bool canim_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

// (protocol 22) Classify upper-body action states for slot 1 concurrent blending
static int canim_upper(const char *as, const char *all, bool holding_carried) {
    if (canim_starts(as, "Dead") || canim_starts(as, "Die") ||
        strstr(as, "Damage") || strstr(as, "Blow") || strstr(as, "Freeze") ||
        strstr(as, "BackJump") || strstr(as, "Step") ||
        canim_starts(as, "Swim") || canim_starts(as, "Climb") ||
        canim_starts(as, "Surfing") || canim_starts(as, "Ladder") || canim_starts(as, "SlippingDown") || canim_starts(as, "WallDash") ||
        canim_starts(as, "Push") || canim_starts(as, "StaminaOut") ||
        canim_starts(as, "Get") || canim_starts(as, "SheikPad") || canim_starts(as, "LookAround") || canim_starts(as, "WaterDive") ||
        canim_starts(as, "Talk") || canim_starts(as, "Door") || canim_starts(as, "Rideon") || canim_starts(as, "Dismount") ||
        canim_starts(as, "WakeBoard") || !strcmp(as, "Warp") || strstr(as, "Unsteady") || !strcmp(as, "GuardBreak") || !strcmp(as, "GuardFailHit") ||
        canim_starts(as, "Motorcycle") || canim_starts(as, "Horse_") ||
        // (protocol 28) full-body states
        !strcmp(as, "GrabPut") || canim_starts(as, "LiftPut") || canim_starts(as, "WallOff") || canim_starts(as, "SelfCamera") ||
        canim_starts(as, "MasterSword") || canim_starts(as, "Demo") || canim_starts(as, "GroundDown") ||
        !strcmp(as, "HorseDead") || strstr(as, "HorseRide") || strstr(as, "ZoraRide") ||
        !strcmp(as, "CutJumpSt") || !strcmp(as, "CutJumpEd") || !strcmp(as, "CutFall") ||
        strstr(as, "Glide") || canim_starts(as, "Para") || canim_starts(as, "Float") ||
        (canim_starts(as, "Cut") && !canim_starts(as, "CutChargeWait") && !canim_starts(as, "CutChargeMove"))) {
        return COOP_ANIM_UPPER_NONE;
    }
    // (protocol 28) one-shot upper-body actions; before the general Bow / WeaponThrow / WeaponEquip rules
    if (strstr(all, "WeaponEquipNG")) return COOP_ANIM_UPPER_EQUIP_NG;
    if (strstr(all, "BowReload")) return COOP_ANIM_UPPER_BOW_RELOAD;
    if (strstr(all, "WeaponThrowCatch")) return COOP_ANIM_UPPER_THROW_CATCH;
    if (strstr(all, "ItemEquipLeftOn")) return COOP_ANIM_UPPER_ITEM_L_ON;
    if (strstr(all, "ItemEquipLeftOff")) return COOP_ANIM_UPPER_ITEM_L_OFF;
    if (strstr(as, "WeaponThrowCharge") || strstr(all, "WeaponThrowCharge")) return COOP_ANIM_UPPER_THROW_AIM;
    if (strstr(as, "WeaponThrow") || strstr(all, "WeaponThrow")) return COOP_ANIM_UPPER_THROW;
    if (canim_starts(as, "GrabThrow") || strstr(all, "GrabThrow")) return COOP_ANIM_UPPER_CARRY_THROW;
    if (holding_carried || canim_starts(as, "Grab") || strstr(all, "GrabWait") || strstr(all, "GrabReady") || strstr(all, "GrabUp") || strstr(all, "GrabStand")) {
        return COOP_ANIM_UPPER_CARRY;
    }
    // (protocol 24) runes and items; AS names from the player's AS list, in any slot
    if (strstr(all, "MagneCatch")) return COOP_ANIM_UPPER_MAGNE;
    if (strstr(all, "ItemBombReady") || strstr(all, "ItemBombStart")) return COOP_ANIM_UPPER_BOMB_READY;
    if (strstr(all, "ItemCommonReady") || strstr(all, "ItemCommonStart")) return COOP_ANIM_UPPER_RUNE_AIM;
    if (strstr(all, "ItemScopeReady")) return COOP_ANIM_UPPER_SCOPE;
    if (strstr(all, "CallComeon") || strstr(all, "CallStay")) return COOP_ANIM_UPPER_WHISTLE;
    if (strstr(all, "WeaponEquipOn")) return COOP_ANIM_UPPER_EQUIP_ON;
    if (strstr(all, "WeaponEquipOff")) return COOP_ANIM_UPPER_EQUIP_OFF;
    if (strstr(as, "BowShoot") || strstr(all, "BowShoot")) return COOP_ANIM_UPPER_BOW_SHOOT;
    if (strstr(as, "Bow") || strstr(all, "Bow")) return COOP_ANIM_UPPER_BOW;
    if (strstr(as, "GuardJust") || strstr(all, "GuardJust")) return COOP_ANIM_UPPER_GUARD_JUST;
    if (strstr(as, "Guard") || strstr(all, "Guard") || strstr(all, "AttentionUpper")) return COOP_ANIM_UPPER_GUARD;
    return COOP_ANIM_UPPER_NONE;
}

// The avatar's state from the player's AS and speed (m/s; ground speed, and up/down speed).
// all: every slot's AS ("0.0=Wait 1.0=BowCharge ...", as_list). lateral: sideways speed, + = to the right.
static int canim_classify(const char *as, const char *all, float ground, float vertical, float lateral) {
    float speed3 = sqrtf(ground * ground + vertical * vertical);
    {
        if (canim_starts(as, "Dead") || canim_starts(as, "Die")) return COOP_ANIM_DIE;
        // (protocol 28) jump / fall / horseback sword attacks, horse extras, putting down, climb extras, selfie, turns
        if (canim_starts(as, "Cut")) {
            if (!strcmp(as, "CutJumpSt") || !strcmp(as, "CutJumpHorseRide")) return COOP_ANIM_CUT_JUMP_ST;
            if (!strcmp(as, "CutJumpEd")) return COOP_ANIM_CUT_JUMP_LOOP;
            if (canim_starts(as, "CutJumpLand")) return COOP_ANIM_CUT_JUMP_LAND;
            if (!strcmp(as, "CutFall")) return COOP_ANIM_CUT_FALL;
            if (!strcmp(as, "CutFallLand")) return COOP_ANIM_CUT_FALL_LAND;
            if (!strcmp(as, "CutChargeWaitHorseRide")) return COOP_ANIM_CUT_HORSE_CHARGE;
            if (!strcmp(as, "CutHorseRide") || !strcmp(as, "CutChargeHorseRide") || !strcmp(as, "CutZoraRide"))
                return COOP_ANIM_CUT_HORSE;
        }
        if (!strcmp(as, "Horse_Crash")) return COOP_ANIM_HORSE_CRASH;
        if (!strcmp(as, "Horse_Move_Slip")) return COOP_ANIM_HORSE_SLIP;
        if (canim_starts(as, "Horse_Courbette")) return COOP_ANIM_HORSE_COURBETTE;
        if (!strcmp(as, "HorseDead")) return COOP_ANIM_HORSE_DEAD;
        if (canim_starts(as, "Horse_Move_Gear_") && strstr(as, "_Go")) return COOP_ANIM_HORSE_SPUR;
        if (!strcmp(as, "GrabPut")) return COOP_ANIM_GRAB_PUT;
        if (!strcmp(as, "ParaEquipOff")) return COOP_ANIM_PARA_OFF;
        if (!strcmp(as, "LiftPutPouchL")) return COOP_ANIM_LIFT_PUT_POUCH;
        if (!strcmp(as, "ClimbTreeTopSharp")) return COOP_ANIM_CLIMB_TREE_TOP;
        if (!strcmp(as, "ClimbTreeEdSharp")) return COOP_ANIM_CLIMB_TREE_ED;
        if (!strcmp(as, "ClimbTreeTurnSharp")) return COOP_ANIM_CLIMB_TREE_TURN;
        if (!strcmp(as, "GroundDownToWall")) return COOP_ANIM_GROUND_DOWN_WALL;
        if (!strcmp(as, "LadderJump")) return COOP_ANIM_LADDER_JUMP;
        if (!strcmp(as, "LadderToClimb")) return COOP_ANIM_LADDER_TO_CLIMB;
        if (!strcmp(as, "WallOff")) return COOP_ANIM_WALL_OFF;
        if (!strcmp(as, "WallOffSquat")) return COOP_ANIM_WALL_OFF_SQUAT;
        if (canim_starts(as, "SelfCameraPause")) return COOP_ANIM_SELFIE;
        if (!strcmp(as, "MasterSwordDead")) return COOP_ANIM_MASTER_DEAD;
        if (!strcmp(as, "Turn") && ground < 1.0f) return COOP_ANIM_TURN;
        if (!strcmp(as, "TurnAttention")) return COOP_ANIM_TURN_LOCKON;
        if (canim_starts(as, "DemoTurn")) return COOP_ANIM_DEMO_TURN;
        if (!strcmp(as, "Demo318_0")) return COOP_ANIM_DEMO_LOOKAROUND;
        // (protocol 26) the rest of the player's AS list; before the general Damage / Horse / Swim / Climb rules
        if (canim_starts(as, "Talk")) {
            if (canim_starts(as, "Talking")) return COOP_ANIM_TALKING;
            if (!strcmp(as, "TalkHello")) return COOP_ANIM_TALK_HELLO;
            if (!strcmp(as, "TalkYes")) return COOP_ANIM_TALK_YES;
            if (!strcmp(as, "TalkSurprise")) return COOP_ANIM_TALK_SURPRISE;
            if (!strcmp(as, "TalkEmbarrass")) return COOP_ANIM_TALK_EMBARRASS;
            if (!strcmp(as, "TalkHandOver")) return COOP_ANIM_TALK_HANDOVER;
            if (canim_starts(as, "TalkWeaponShow")) return COOP_ANIM_TALK_SHOW;
            if (canim_starts(as, "TalkSheikPadShow")) return COOP_ANIM_TALK_SLATE;
            return COOP_ANIM_TALK;
        }
        if (canim_starts(as, "DoorPush") || canim_starts(as, "DoorPull")) return COOP_ANIM_DOOR_PUSH;
        if (canim_starts(as, "DoorSlide")) return COOP_ANIM_DOOR_SLIDE;
        if (canim_starts(as, "Rideon")) return COOP_ANIM_MOUNT;
        if (!strcmp(as, "DismountHorse")) return COOP_ANIM_DISMOUNT;
        if (!strcmp(as, "Horse_Move_Soothe") || !strcmp(as, "Horse_Rodeo_Soothe")) return COOP_ANIM_HORSE_SOOTHE;
        if (!strcmp(as, "Horse_Rodeo")) return COOP_ANIM_HORSE_RODEO;
        if (canim_starts(as, "Horse_Jump")) return COOP_ANIM_HORSE_JUMP;
        if (canim_starts(as, "WakeBoard")) {  // (sand-seal surfing)
            if (!strcmp(as, "WakeBoardCrash")) return COOP_ANIM_DAMAGE;
            return !strcmp(as, "WakeBoardAir") ? COOP_ANIM_WAKEBOARD_AIR : COOP_ANIM_WAKEBOARD;
        }
        if (!strcmp(as, "Warp")) return COOP_ANIM_WARP;
        if (!strcmp(as, "Freeze")) return COOP_ANIM_FREEZE;
        if (!strcmp(as, "FreezeBreak")) return COOP_ANIM_FREEZE_BREAK;
        if (!strcmp(as, "WaitUnsteady") || !strcmp(as, "DemoUnsteady")) return COOP_ANIM_UNSTEADY;
        if (!strcmp(as, "LandDamage")) return COOP_ANIM_LAND_DAMAGE;
        if (!strcmp(as, "LandDamageStand") || !strcmp(as, "DamageLStand")) return COOP_ANIM_STANDUP;
        if (!strcmp(as, "GuardBreak")) return COOP_ANIM_GUARD_BREAK;
        if (!strcmp(as, "GuardFailHit")) return COOP_ANIM_GUARD_HIT;
        if (!strcmp(as, "SwimDead")) return COOP_ANIM_SWIM_DIE;
        if (canim_starts(as, "SwimWaterfall")) return COOP_ANIM_WATERFALL;
        if (canim_starts(as, "SwimJump")) return COOP_ANIM_SWIM_JUMP;
        if (!strcmp(as, "SwimAttack")) return COOP_ANIM_SWIM_ATTACK;
        if (!strcmp(as, "SwimHangClimb") || !strcmp(as, "ClimbEd")) return COOP_ANIM_CLIMB_EDGE;
        if (canim_starts(as, "ClimbJumpOff")) return COOP_ANIM_JUMP;
        if (!strcmp(as, "ClimbJump")) return COOP_ANIM_CLIMB_JUMP;
        if (!strcmp(as, "ClimbSlip")) return COOP_ANIM_CLIMB_SLIP;
        if (!strcmp(as, "ParaEquipOn")) return COOP_ANIM_PARA_ON;
        if (!strcmp(as, "JumpStagger")) return COOP_ANIM_STAGGER;
        // (the Master Cycle's own clips are not in Player_Animation: the riding pose stands in)
        if (canim_starts(as, "Motorcycle")) return ground > 2.0f ? COOP_ANIM_HORSE_RUN : COOP_ANIM_HORSE_WAIT;
        if (!strcmp(as, "WaitDamage")) return COOP_ANIM_HURT_WAIT;  // (protocol 27: low on hearts, standing)
        // (a hurt Link opens a chest with GetTreasurebox_Kick_Damage: a chest, not damage)
        bool chest_as = canim_starts(as, "GetTreasurebox");
        if (!chest_as && (strstr(as, "Damage") || strstr(as, "Blow") || strstr(as, "Freeze"))) return COOP_ANIM_DAMAGE;
        if (strstr(as, "BackJumpLand") || strstr(as, "StepLand") || canim_starts(as, "Land")) return COOP_ANIM_LAND;
        if (strstr(as, "BackJump")) return COOP_ANIM_BACKJUMP;
        if (strstr(as, "Step")) return COOP_ANIM_SIDEHOP;
    }
    {  // (protocol 23) movement family; AS names from the player's AS list
        if (canim_starts(as, "Surfing")) {
            if (canim_starts(as, "SurfingOn")) return COOP_ANIM_SURF_ON;  // (On, OnFall, OnPara: getting on the shield)
            if (!strcmp(as, "SurfingOff")) return COOP_ANIM_SURF_OFF;
            if (!strcmp(as, "SurfingJump")) return COOP_ANIM_SURF_JUMP;
            if (!strcmp(as, "SurfingAir")) return COOP_ANIM_SURF_AIR;
            if (!strcmp(as, "SurfingLand")) return COOP_ANIM_SURF_LAND;
            if (!strcmp(as, "SurfingStagger")) return COOP_ANIM_SURF_STAGGER;
            return COOP_ANIM_SURF;  // (Slide, NG)
        }
        if (canim_starts(as, "Ladder") && strcmp(as, "LadderJump") && strcmp(as, "LadderToClimb")) {
            if (canim_starts(as, "LadderUp") && strcmp(as, "LadderUpReadySt")) return COOP_ANIM_LADDER_UP;
            if (canim_starts(as, "LadderDown")) return COOP_ANIM_LADDER_DOWN;
            return COOP_ANIM_LADDER_WAIT;  // (Wait, UpReadySt, Land)
        }
        if (canim_starts(as, "SlippingDown")) return COOP_ANIM_ROLLDOWN;
        if (!strcmp(as, "Slide") || !strcmp(as, "SlideBrake")) return COOP_ANIM_SLIDE;
        if (canim_starts(as, "WallDash")) return COOP_ANIM_CLIMB_DASH;
        if (canim_starts(as, "Push")) return COOP_ANIM_PUSH;
        if (canim_starts(as, "StaminaOut")) return COOP_ANIM_TIRED;
        if (!strcmp(as, "Brake")) return COOP_ANIM_BRAKE;
        // (protocol 24) items and the Sheikah Slate
        if (!strcmp(as, "Get")) return COOP_ANIM_GET;
        if (canim_starts(as, "GetTreasurebox_Kick")) return COOP_ANIM_CHEST_KICK;
        if (canim_starts(as, "GetTreasurebox_Unlock")) return COOP_ANIM_CHEST_OPEN;
        if (canim_starts(as, "GetCooking")) return !strcmp(as, "GetCookingBad") ? COOP_ANIM_COOK_BAD : COOP_ANIM_COOK_GOOD;
        if (canim_starts(as, "SheikPadSet")) return COOP_ANIM_SLATE_SET;
        if (canim_starts(as, "SheikPadDownLoad")) return COOP_ANIM_SLATE_DOWNLOAD;
        if (canim_starts(as, "SheikPadTouch")) return COOP_ANIM_SLATE_TOUCH;
        if (!strcmp(as, "SheikPadLookWaist")) return COOP_ANIM_SLATE_WAIST;
        if (canim_starts(as, "SheikPadLook")) return COOP_ANIM_SLATE_LOOK;
        if (canim_starts(as, "LookAround")) return COOP_ANIM_LOOK_AROUND;
        if (!strcmp(as, "WaterDiveJump")) return COOP_ANIM_DIVE;
    }
    if (canim_starts(as, "Swim")) return ground > 4.0f ? COOP_ANIM_SWIM_FAST : ground > 0.3f ? COOP_ANIM_SWIM : COOP_ANIM_SWIM_WAIT;
    if (canim_starts(as, "Climb")) {
        if (speed3 < 0.3f) return COOP_ANIM_CLIMB_WAIT;
        if (fabsf(vertical) >= fabsf(lateral)) return vertical >= 0 ? COOP_ANIM_CLIMB : COOP_ANIM_CLIMB_DOWN;
        return lateral > 0 ? COOP_ANIM_CLIMB_RIGHT : COOP_ANIM_CLIMB_LEFT;
    }
    if (strstr(as, "Glide") || canim_starts(as, "Para") || canim_starts(as, "Float")) return COOP_ANIM_GLIDE;
    // riding (HorseWait, HorseRun*, Rideon*, JumpHorseRide...): no horse under the avatar, but the pose
    if (strstr(as, "Horse") && !strstr(as, "Call") && !strstr(as, "Dead"))
        return ground > 2.0f ? COOP_ANIM_HORSE_RUN : COOP_ANIM_HORSE_WAIT;
    if (canim_starts(as, "Squat")) return ground > 0.3f ? COOP_ANIM_SQUAT_MOVE : COOP_ANIM_SQUAT_WAIT;
    // Sword attacks (the player's Cut* AS; jumping ones stay jump/fall below). One-handed sword clips stand in for
    // every weapon type.
    // (CutChargeWait / CutChargeMove*: Y held before the spin, also the first frames of every swing: stay on the
    // walk/wait states.)
    if (canim_starts(as, "Cut") && !strstr(as, "Jump") && !strstr(as, "Fall") && !strstr(as, "Horse") &&
        !canim_starts(as, "CutChargeWait") && !canim_starts(as, "CutChargeMove")) {
        if (!strcmp(as, "CutS2")) return COOP_ANIM_CUT2;
        if (!strcmp(as, "CutS3") || !strcmp(as, "CutS4")) return COOP_ANIM_CUT3;
        if (!strcmp(as, "CutSF") || strstr(as, "Finish")) return COOP_ANIM_CUT_FINISH;
        if (!strcmp(as, "CutDash")) return COOP_ANIM_CUT_DASH;
        if (canim_starts(as, "CutCharge")) return COOP_ANIM_CUT_SPIN;
        return COOP_ANIM_CUT1;
    }
    if (strstr(as, "Jump")) return vertical > 0 ? COOP_ANIM_JUMP : COOP_ANIM_FALL;
    if (strstr(as, "Fall") || strstr(as, "SkyDive") || vertical < -4.0f) return COOP_ANIM_FALL;
    // ground speeds measured on 1.9.0: walk 0.5-3, run ~6.0-6.2, dash (B held) ~7.2 m/s.
    // When the game's AS is Move or Turn, the player is actively moving their feet even during
    // initial acceleration or micro-stick taps. Never clamp to Wait just because speed is low.
    if (canim_starts(as, "Move") || canim_starts(as, "Turn") || strstr(as, "Move")) {
        if (ground > 6.6f) return COOP_ANIM_DASH;
        if (ground > 3.0f) return COOP_ANIM_RUN;
        return COOP_ANIM_WALK;
    }
    // Deceleration: if the stick was released and AS became Wait, but Link is still sliding/gliding
    // to a stop (> 1.0 m/s), keep walking/running so the legs continue moving instead of ice-skating.
    if (ground > 1.0f) return ground > 3.0f ? COOP_ANIM_RUN : COOP_ANIM_WALK;
    // Settled at rest (or decelerated below 0.4 m/s in Wait)
    if (ground < 0.4f || !strcmp(as, "Wait") || !strcmp(as, "WaitAttention")) return COOP_ANIM_WAIT;
    if (ground < 3.0f) return COOP_ANIM_WALK;
    if (ground < 6.6f) return COOP_ANIM_RUN;
    return COOP_ANIM_DASH;
}

// (protocol 27) Idles. The player's random idle fidgets, and the hot / cold ones, show in the face slot's AS name
// ("3.0=FaceRandomNemui"): that is how the standing state is told apart. Plain hot / cold standing (WaitHotCold) has
// no name of its own for hot or cold: the kind last seen in a fidget is kept (plain standing until one was seen).
static int canim_idle(int anim, const char *as, const char *all) {
    static int hotcold;  // 0 unknown, 1 cold, 2 hot
    if (strstr(all, "FaceColdWaitRandom")) hotcold = 1;
    if (strstr(all, "FaceHotWaitRandom")) hotcold = 2;
    if (anim == COOP_ANIM_SQUAT_WAIT && strstr(all, "FaceRandomWipeHand")) return COOP_ANIM_IDLE_WIPE;
    if (anim != COOP_ANIM_WAIT) return anim;
    if (strstr(all, "FaceRandomNemui")) return COOP_ANIM_IDLE_SLEEPY;
    if (strstr(all, "FaceRandomRelaxUpper")) return COOP_ANIM_IDLE_RELAX;
    if (strstr(all, "FaceRandomKinnikujiman")) return COOP_ANIM_IDLE_FLEX;
    if (strstr(all, "FaceColdWaitRandom")) return COOP_ANIM_COLD_FIDGET;
    if (strstr(all, "FaceHotWaitRandom")) return COOP_ANIM_HOT_FIDGET;
    if (!strcmp(as, "WaitHotCold")) return hotcold == 1 ? COOP_ANIM_COLD_WAIT : hotcold == 2 ? COOP_ANIM_HOT_WAIT : anim;
    hotcold = 0;  // (a plain Wait again: the weather passed)
    if (!strcmp(as, "WaitAttention")) return COOP_ANIM_LOCKON_WAIT;
    return anim;
}

// Every game frame (net_frame, before coop_net_set_local); p: our position this frame
static void canim_publish(uint64_t pa, const float p[3], CoopState *s) {
    static float last[3];
    static uint64_t last_ns;
    static uint8_t seq, useq;
    static char act_as[64];
    static int act = -1, uact = -1;
    uint64_t now = plat_now_ns();
    float dt = last_ns ? (float)((double)(now - last_ns) / 1e9) : 0, ground = 0, vertical = 0, lateral = 0;
    if (dt > 0.005f && dt < 0.5f) {
        float dx = (p[0] - last[0]) / dt, dz = (p[2] - last[2]) / dt, a = s->yaw * 3.14159265f / 180;
        ground = sqrtf(dx * dx + dz * dz), vertical = (p[1] - last[1]) / dt;
        lateral = -dx * cosf(a) + dz * sinf(a);  // (+ = to the right; yaw 0 = +z)
        if (ground > 60) ground = vertical = lateral = 0;  // (a warp)
    }
    memcpy(last, p, sizeof last), last_ns = now;
    s->anim_seq = seq, s->anim_upper_seq = useq;
    if (!in_window(pa)) return;
    char as[64], all[256];
    snprintf(as, sizeof as, "%.63s", as_layer_name(as_layer_rec(pa, 0, 0)));
    size_t n = 0;
    all[0] = 0;
    for (int i = 0; i < COOP_AS_SLOTS * COOP_AS_LAYERS && n + 48 < sizeof all; i++) {
        const char *nm = as_layer_name(as_layer_rec(pa, i / COOP_AS_LAYERS, i % COOP_AS_LAYERS));
        if (nm[0]) n += (size_t)snprintf(all + n, sizeof all - n, "%d.%d=%.40s ", i / COOP_AS_LAYERS, i % COOP_AS_LAYERS, nm);
    }
    int a = canim_idle(canim_classify(as, all, ground, vertical, lateral), as, all);
    int u = canim_upper(as, all, s->gear[COOP_GEAR_CARRIED].bone != 0);
    if (a < 0 || a >= COOP_ANIM_COUNT) a = COOP_ANIM_WAIT;
    if (u < 0 || u >= COOP_ANIM_UPPER_COUNT) u = COOP_ANIM_UPPER_NONE;
    if (coop_anim_is_action(a)) {  // (each action / attack started is one instance)
        if (a != act || strcmp(as, act_as)) {
            if (!++seq) seq = 1;
            snprintf(act_as, sizeof act_as, "%s", as), act = a;
        }
    } else {
        act_as[0] = 0, act = -1;
    }
    if (coop_anim_upper_is_action(u)) {
        if (u != uact) {
            if (!++useq) useq = 1;
            uact = u;
        }
    } else {
        uact = -1;
    }
    s->anim = (uint16_t)a, s->anim_upper = (uint16_t)u, s->anim_seq = seq, s->anim_upper_seq = useq;
}
