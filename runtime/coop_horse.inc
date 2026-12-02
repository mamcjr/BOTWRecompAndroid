// Part of runtime/coop.c (included there after coop_share.inc, same translation unit): the horse the other player rides.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/horse.inc (horse_publish, horse_frame, the coat, the reins' hands). Elsewhere: the
// other mounts (sand seal, Sidon, Master Cycle, wild deer / bear: coop_mounts.inc, with cyclefx.inc), the horse's collision body
// (Dm_CoopHorseBody: coop_collide.inc). Not ported: the AS input re-write after the NPC class's update (astree_npc_hook: no
// such hook here, so the inputs are written once at the start of the frame, like the avatar's in figure_animate), the
// AS restart by time object (a new AS instance on the layer is the only restart sign, as astree_send), dev commands.
//
// The real horse is a Horse actor (GameRomHorse01..23, Epona, ...) with AI and physics; its mane, saddle and reins are
// separate actors (Horse_Link_Mane*, GameRomHorseSaddle_*, GameRomHorseReins_*) that the game binds to its skeleton in
// code. The player sits on it: while riding, the player's matrix follows the horse's Saddle_Root bone.
//
// Sender (horse_publish, every frame): while our Link rides (slot-0 AS with "Horse" in it, or Rideon*; the rodeo AS
// counts) the nearest horse body within HORSE_FIND_M is tracked, its accessories are the nearest ones within HORSE_ACC_M
// of it. Each frame the state packet gets a CoopHorse: the names, the horse's matrix and velocity, the AS each of its
// first COOP_HORSE_SLOTS slots plays (index into horse_as_names, with a restart counter), its AS input values, its coat,
// and our Link's matrix relative to its Saddle_Root bone. After a dismount it keeps being sent while it stays within
// HORSE_KEEP_M of us, up to HORSE_KEEP_S seconds; a saddled horse (a registered one) within HORSE_OWN_M is sent even
// before mounting. Receiver (horse_frame, once per figure, after the figure's matrix is written and before its armor and
// gear are placed): per figure (every other player, not only the partner: coop_net_view(pid)) puppets
// Dm_CoopH_<real actor> for the body and each accessory, placed on the sent matrix (smoothed), playing the sent AS in
// the same frame on all of them, with the sent inputs. While RIDDEN the figure's Link is put on the puppet's Saddle_Root
// bone times the sent relative matrix (overriding net_frame's plain placement), so its armor and gear follow it.
//
// Rules: nothing is sent, applied or touched while a save loads (load_on) or before the world has been up for
// SHARE_SETTLE_NS (share_in_world); a load or an area change drops every pointer; during an event or a menu puppets are
// neither created nor deleted. Puppets need the overlay (coop_overlay.c): see HORSE_NAMES below.
// SAVAGEWIND_COOP_HORSE=0: off (nothing sent, nothing shown). SAVAGEWIND_COOP_HORSEOWN=0: only after mounting.
// SAVAGEWIND_COOP_HORSECOAT=0: no coat colour. SAVAGEWIND_COOP_REINS=0: the reins stay where the horse puts them.
// LARECOMP_COOP_HORSELOG=1: log each AS change.
//
// Game side (1.9.0): an actor's AS controller is actor+0x560 (as_layer_rec); a horse body keeps its coat frame at +0xb78
// (CollarType) and socks frame at +0xb7c (FootType) shown by AS of Rate 0 held at that frame: the colour AS at slot 0
// layer 4, "Foot_Visibility" at layer 5; its mane plays "Collar<suffix>" in step. 0x70014a2424(as, slot, layer, default
// arg *(0x7001d66e68), 0, frame in s0) sets the frame of a layer. The HorseReins actor's byte +0x868 (bit 0 left, bit 1
// right) says which hands hold the reins. 0x7000f77260(model, SafeString) = bone << 16 | unit index of a bone; the model
// unit's vtable +0x48 (unit, Matrix34f, Vec3f scale, bone) sets a bone's matrix relative to the skeleton's root.

#define A_AS_SET_FRAME 0x70014a2424ull
#define A_AS_SET_FRAME_ARG 0x7001d66e68ull
#define A_BONE_INDEX 0x7000f77260ull

#define HORSE_NAMES "coop_horse.txt"  // overlay table: "SWHORSE-ANDROID 1", then every Dm_CoopH_<actor> built, sorted
#define HORSE_PREFIX "Dm_CoopH_"
#define HORSE_FIND_M 4.0f    // a horse body this close to the player when riding starts is the one ridden
#define HORSE_ACC_M 3.0f     // a mane / saddle / reins this close to the horse is its own
#define HORSE_OWN_M 120.0f   // a saddled horse this close is sent before mounting
#define HORSE_OWN_MAX 16
#define HORSE_KEEP_M 150.0f  // after a dismount: sent while this close to the player...
#define HORSE_KEEP_S 120.0   // ...for at most this long
#define HORSE_PARTS 4        // body, mane, saddle, reins
#define HORSE_LAYERS 3       // layers 0..2 of a slot take turns for the main AS (layer 3: the Horseshoe overlay)
static const char *const horse_part_name[HORSE_PARTS] = {"body", "mane", "saddle", "reins"};

static const char *const horse_as_names[COOP_HORSE_AS_COUNT] = {
    "", "Appear_Epona", "AttackFront", "Before_Event", "Collar_Shader", "Collar_Shader_Coward", "Collar_Shader_EponaHorse",
    "Collar_Shader_Impatient", "Collar_Shader_ZeldaHorse", "Courbette", "Courbette_For_Rodeo", "Crash", "Crying", "Damage",
    "Dead", "Dislike", "Dislike_For_Charge", "Drown", "Eat", "Eat_High", "Eyeblink", "Fall", "FallDown", "Foot_Visibility",
    "GotOff_From_Wild", "Hit_BottomArea", "Horseshoe", "Jump_Gear3", "Jump_Gear3_S", "Jump_Gear4", "Jump_Gear4_S",
    "KickBack", "KickBackWait", "Move_Back", "Move_Gear1", "Move_Gear2", "Move_Gear3", "Move_Gear4", "Move_Shift",
    "Move_Shift_Brake", "Rodeo", "Shake", "Slip", "SlipPost", "Sprain_Gear1", "Stagger", "Surprised", "Swim", "TurnBack",
    "Wait", "Wait_Curve_L", "Wait_Curve_R", "Wait_Light", "Wait_Search", "Warp_In"};
_Static_assert(sizeof horse_as_names / sizeof horse_as_names[0] == COOP_HORSE_AS_COUNT, "horse AS table");
static const char *const horse_coat_as[COOP_HORSE_COAT_KINDS] = {
    "Collar_Shader", "Collar_Shader_Coward", "Collar_Shader_Impatient", "Collar_Shader_EponaHorse", "Collar_Shader_ZeldaHorse"};
static const char *const horse_mane_as[COOP_HORSE_COAT_KINDS] = {
    "Collar", "Collar_Coward", "Collar_Impatient", "Collar_EponaHorse", "Collar_ZeldaHorse"};

static bool horse_on(void) {
    static int on = -1;
    if (on < 0) {
        on = share_sw("SAVAGEWIND_COOP_HORSE");
        LOG("[coop] horse: the other players' horses shown (and ours sent): %s\n", on ? "on" : "off");
    }
    return on;
}
static bool horse_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_HORSELOG") != NULL;
    return on;
}

static bool horse_starts(const char *n, const char *p) { return !strncmp(n, p, strlen(p)); }
static bool horse_body_name(const char *n) {
    return horse_starts(n, "GameRomHorse") && !horse_starts(n, "GameRomHorseSaddle_") && !horse_starts(n, "GameRomHorseReins_") &&
           strlen(n) < 24;
}
static int horse_acc_kind(const char *n) {  // 1 mane, 2 saddle, 3 reins, 0 none
    if (horse_starts(n, "Horse_Link_Mane") && !strstr(n, "Grabbed") && strlen(n) < 32) return 1;
    if (horse_starts(n, "GameRomHorseSaddle_") && strlen(n) < 24) return 2;
    if (horse_starts(n, "GameRomHorseReins_") && strlen(n) < 24) return 3;
    return 0;
}
static int horse_want_any(const char *n) { return horse_body_name(n) || horse_acc_kind(n) > 0 ? 1 : -1; }
// Riding by the player's slot-0 AS: HorseWait, HorseRun, JumpHorseRide, CutHorseRide, RideonWaitHorse, DismountHorse...
static bool horse_riding_as(const char *as) {
    if (horse_starts(as, "Rideon")) return !strstr(as, "Zora");
    return strstr(as, "Horse") && strcmp(as, "HorseCall") && !horse_starts(as, "Face") && !horse_starts(as, "Voice");
}
static int horse_as_index(const char *n) {
    if (!n[0]) return 0;
    for (int i = 1; i < COOP_HORSE_AS_COUNT; i++)
        if (!strcmp(n, horse_as_names[i])) return i;
    return 0;
}
static int horse_coat_kind(const char *n) {
    for (int k = 0; k < COOP_HORSE_COAT_KINDS; k++)
        if (!strcmp(n, horse_coat_as[k])) return k;
    return -1;
}

// The AS frame of (slot, layer): the coat and socks are AS held at a frame
static void horse_set_frame(Cpu *c, uint64_t actor, int slot, int layer, float frame) {
    uint64_t as = in_window(actor) ? LD64(actor + ACTOR_AS) : 0;
    if (!in_window(as)) return;
    Cpu saved = *c;
    memset(&c->v[0], 0, 16);
    memcpy(&c->v[0], &frame, 4);
    c->x[0] = as, c->x[1] = (uint64_t)slot, c->x[2] = (uint64_t)layer, c->x[3] = LD64(G(A_AS_SET_FRAME_ARG)), c->x[4] = 0;
    guest_call(c, G(A_AS_SET_FRAME));
    *c = saved;
}
static void at_set_frame(Cpu *c, uint64_t actor, int slot, int layer, float frame) { horse_set_frame(c, actor, slot, layer, frame); }
// Coat / socks on a puppet part (0 body, 1 mane): plays the AS when it is not playing, then holds the frame.
static void horse_coat_apply(Cpu *c, uint64_t pup, int part, const CoopHorse *h, bool force) {
    int kind = h->socks >> 5;
    if (kind >= COOP_HORSE_COAT_KINDS) return;
    const char *want = part == 0 ? horse_coat_as[kind] : horse_mane_as[kind];
    uint64_t rec = as_layer_rec(pup, 0, 4);
    if (!rec) {  // (the slot has no such layer)
        static unsigned said;
        if (said++ < 4) LOG("[coop] horse puppet: %s has no AS layer (0, 4), coat not shown\n", horse_part_name[part]);
        return;
    }
    if (force || strcmp(as_layer_name(rec), want)) play_as(c, pup, want, 0, 4);
    horse_set_frame(c, pup, 0, 4, (float)(h->coat - 1));
    if (part == 0 && (h->socks & 31) && as_layer_rec(pup, 0, 5)) {
        if (force || strcmp(as_layer_name(as_layer_rec(pup, 0, 5)), "Foot_Visibility")) play_as(c, pup, "Foot_Visibility", 0, 5);
        horse_set_frame(c, pup, 0, 5, (float)((h->socks & 31) - 1));
    }
}

// ---- the sender
static struct {
    Held part[HORSE_PARTS];  // body, mane, saddle, reins
    uint64_t ridden_ns, scan_ns, own_scan_ns, find_ns;
    bool riding, owned;      // owned: it has a saddle / bridle (a registered horse: no time limit, sent before mounting)
    uint32_t loads, area;    // (a change: a load, another area: forget)
    uint8_t seq[COOP_HORSE_SLOTS], as[COOP_HORSE_SLOTS];
    char as_last[COOP_HORSE_SLOTS][48];
    uint64_t layer_inst[COOP_HORSE_SLOTS][HORSE_LAYERS], inst_last[COOP_HORSE_SLOTS];
    int8_t cur_layer[COOP_HORSE_SLOTS];
    CoopHorse sent;
} horse_tx;

// The walks' context (walk_actors passes none): the nearest body / accessories to `at`
static struct { float at[3]; bool body; Held got[HORSE_PARTS]; } horse_find;
static void horse_seen(uint64_t a, const char *name) {
    int k = horse_body_name(name) ? 0 : horse_acc_kind(name);
    if ((k == 0) != horse_find.body || (k == 0 && !horse_body_name(name))) return;
    float p[3], d = enemy_dist(a, horse_find.at, p);
    Held *h = &horse_find.got[k];
    if (d >= h->best) return;
    h->best = d, h->actor = a, h->unit = LD64(a + PROC_UNIT), h->id = LD32(a + PROC_ID);
    snprintf(h->name, sizeof h->name, "%s", name);
}
// Before any ride, the nearest saddled horse (a saddle or reins within HORSE_ACC_M: a registered horse) is sent too.
static struct { float at[3]; int nb, na; Held body[HORSE_OWN_MAX]; float acc[HORSE_OWN_MAX * 2][3]; } horse_own;
static void horse_own_seen(uint64_t a, const char *name) {
    float p[3], d = enemy_dist(a, horse_own.at, p);
    int k = horse_body_name(name) ? 0 : horse_acc_kind(name);
    if (k == 0) {
        if (!horse_body_name(name) || d >= HORSE_OWN_M || horse_own.nb >= HORSE_OWN_MAX) return;
        Held *h = &horse_own.body[horse_own.nb++];
        h->best = d, h->actor = a, h->unit = LD64(a + PROC_UNIT), h->id = LD32(a + PROC_ID);
        snprintf(h->name, sizeof h->name, "%s", name);
    } else if ((k == 2 || k == 3) && d < HORSE_OWN_M + HORSE_ACC_M && horse_own.na < HORSE_OWN_MAX * 2)
        memcpy(horse_own.acc[horse_own.na++], p, 12);
}
static bool horse_own_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_HORSEOWN");
    return on;
}
static bool horse_coat_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_HORSECOAT");
    return on;
}

static void horse_forget(void) {
    if (horse_tx.part[0].actor) LOG("[coop] horse: no longer sent (%s)\n", horse_tx.part[0].name);
    memset(horse_tx.part, 0, sizeof horse_tx.part);
    memset(horse_tx.as_last, 0, sizeof horse_tx.as_last);
    memset(horse_tx.as, 0, sizeof horse_tx.as);
    memset(horse_tx.layer_inst, 0, sizeof horse_tx.layer_inst);
    memset(horse_tx.inst_last, 0, sizeof horse_tx.inst_last);
    horse_tx.riding = horse_tx.owned = false;
}

// (every frame, after coop_net_set_local) sends the horse our Link rides, or none
static void horse_publish(Cpu *c, uint64_t pinfo, uint32_t area) {
    if (!horse_on()) return;
    uint64_t now = plat_now_ns(), pa = LD64(pinfo + PINFO_PLAYER);
    if (load_count != horse_tx.loads) horse_tx.loads = load_count, horse_forget();
    if (area != horse_tx.area) horse_tx.area = area, horse_forget();
    if (!in_window(pa) || load_on || !share_in_world()) {
        if (horse_tx.part[0].actor) horse_forget();
        coop_net_set_horse(NULL);
        return;
    }
    char as[64];
    enemy_as_name(c, pa, as, sizeof as);
    bool riding = horse_riding_as(as);
    float me[3];
    memcpy(me, (void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    if (horse_tx.part[0].actor && !held_alive(&horse_tx.part[0])) horse_forget();
    if (riding && now >= horse_tx.find_ns && !horse_tx.part[0].actor) {  // (find the horse being mounted / ridden)
        memset(&horse_find, 0, sizeof horse_find);
        memcpy(horse_find.at, me, 12);
        horse_find.body = true;
        horse_find.got[0].best = HORSE_FIND_M;
        walk_actors(c, pa, horse_want_any, horse_seen);
        if (horse_find.got[0].actor) {
            horse_tx.part[0] = horse_find.got[0];
            horse_tx.scan_ns = 0, horse_tx.ridden_ns = now;
            LOG("[coop] horse: %s (%.1f m away) ridden\n", horse_tx.part[0].name, horse_find.got[0].best);
        } else
            horse_tx.find_ns = now + 250000000ull;  // (nothing near: look again in a moment, not every frame)
    }
    if (!riding && !horse_tx.part[0].actor && horse_own_on() && now >= horse_tx.own_scan_ns) {  // (our saddled horse nearby)
        horse_tx.own_scan_ns = now + 1000000000ull;
        memset(&horse_own, 0, sizeof horse_own);
        memcpy(horse_own.at, me, 12);
        walk_actors(c, pa, horse_want_any, horse_own_seen);
        int best = -1;
        for (int i = 0; i < horse_own.nb; i++) {
            float bp[3], dummy = enemy_dist(horse_own.body[i].actor, me, bp);
            (void)dummy;
            bool saddled = false;
            for (int j = 0; j < horse_own.na && !saddled; j++) {
                float dx = horse_own.acc[j][0] - bp[0], dy = horse_own.acc[j][1] - bp[1], dz = horse_own.acc[j][2] - bp[2];
                saddled = dx * dx + dy * dy + dz * dz < HORSE_ACC_M * HORSE_ACC_M;
            }
            if (saddled && (best < 0 || horse_own.body[i].best < horse_own.body[best].best)) best = i;
        }
        if (best >= 0) {
            horse_tx.part[0] = horse_own.body[best];
            horse_tx.scan_ns = 0, horse_tx.ridden_ns = now, horse_tx.owned = true;
            LOG("[coop] horse: %s (%.1f m away, saddled) sent before mounting\n", horse_tx.part[0].name, horse_own.body[best].best);
        }
    }
    if (!horse_tx.part[0].actor) {
        coop_net_set_horse(NULL);
        return;
    }
    uint64_t body = horse_tx.part[0].actor;
    float hm[12];
    memcpy(hm, (void *)(uintptr_t)(body + ACTOR_MTX), sizeof hm);
    float dx = hm[3] - me[0], dy = hm[7] - me[1], dz = hm[11] - me[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
    if (riding && !horse_tx.riding && dist > HORSE_FIND_M + 2.0f) {  // (mounting another horse than the one sent)
        horse_forget();
        coop_net_set_horse(NULL);
        return;
    }
    if (riding) horse_tx.ridden_ns = now;
    else if ((!horse_tx.owned && now - horse_tx.ridden_ns > (uint64_t)(HORSE_KEEP_S * 1e9)) || dist > HORSE_KEEP_M) {
        horse_forget();
        coop_net_set_horse(NULL);
        return;
    }
    if (riding != horse_tx.riding) LOG("[coop] horse: %s %s (AS %s)\n", riding ? "riding" : "got off", horse_tx.part[0].name, as);
    horse_tx.riding = riding;
    if (now >= horse_tx.scan_ns) {  // (its accessories: every 0.5 s)
        horse_tx.scan_ns = now + 500000000ull;
        memset(&horse_find, 0, sizeof horse_find);
        horse_find.at[0] = hm[3], horse_find.at[1] = hm[7], horse_find.at[2] = hm[11];
        for (int k = 1; k < HORSE_PARTS; k++) horse_find.got[k].best = HORSE_ACC_M;
        walk_actors(c, pa, horse_want_any, horse_seen);
        for (int k = 1; k < HORSE_PARTS; k++) {
            if (horse_find.got[k].actor != horse_tx.part[k].actor || strcmp(horse_find.got[k].name, horse_tx.part[k].name))
                LOG("[coop] horse: %s %s (%.2f m from the horse)\n", horse_part_name[k],
                    horse_find.got[k].actor ? horse_find.got[k].name : "none", horse_find.got[k].actor ? horse_find.got[k].best : 0.0f);
            horse_tx.part[k] = horse_find.got[k];
        }
        if (horse_tx.part[2].actor || horse_tx.part[3].actor) horse_tx.owned = true;  // (saddled: kept while near)
    }
    CoopHorse h;
    memset(&h, 0, sizeof h);
    h.flags = COOP_HORSE_SHOWN;
    snprintf(h.body, sizeof h.body, "%s", horse_tx.part[0].name);
    if (horse_tx.part[1].actor && held_alive(&horse_tx.part[1])) snprintf(h.mane, sizeof h.mane, "%s", horse_tx.part[1].name);
    if (horse_tx.part[2].actor && held_alive(&horse_tx.part[2])) snprintf(h.saddle, sizeof h.saddle, "%s", horse_tx.part[2].name);
    if (horse_tx.part[3].actor && held_alive(&horse_tx.part[3])) snprintf(h.reins, sizeof h.reins, "%s", horse_tx.part[3].name);
    memcpy(h.mtx, hm, sizeof hm);
    float v[3];
    memcpy(v, (void *)(uintptr_t)(body + ACTOR_VEL), 12);
    for (int i = 0; i < 3; i++) h.vel[i] = isfinite(v[i]) && fabsf(v[i]) <= 20 ? v[i] : 0;
    // its AS (layer 0..2 of each slot: it cross-fades by playing the next AS on another layer, so the newest started
    // layer is sent) and restarts
    for (int s = 0; s < COOP_HORSE_SLOTS; s++) {
        int cl = horse_tx.cur_layer[s];
        for (int l = 0; l < HORSE_LAYERS; l++) {
            uint64_t r = as_layer_rec(body, s, l), li = r && as_layer_name(r)[0] ? LD64(r + 0x18) : 0;
            if (li && li != horse_tx.layer_inst[s][l]) cl = l;
            horse_tx.layer_inst[s][l] = li;
        }
        if (!horse_tx.layer_inst[s][cl])
            for (int l = 0; l < HORSE_LAYERS; l++)
                if (horse_tx.layer_inst[s][l]) { cl = l; break; }
        horse_tx.cur_layer[s] = (int8_t)cl;
        uint64_t rec = as_layer_rec(body, s, cl);
        const char *n = as_layer_name(rec);
        uint64_t inst = rec ? LD64(rec + 0x18) : 0;
        if (strncmp(n, horse_tx.as_last[s], sizeof horse_tx.as_last[s])) {
            snprintf(horse_tx.as_last[s], sizeof horse_tx.as_last[s], "%s", n);
            horse_tx.as[s] = (uint8_t)horse_as_index(n);
            if (n[0] && !horse_tx.as[s]) LOG("[coop] horse: slot %d plays %s, not in the AS table (not sent)\n", s, n);
        } else if (horse_tx.as[s] && inst && horse_tx.inst_last[s] && inst != horse_tx.inst_last[s])
            horse_tx.seq[s]++;
        horse_tx.inst_last[s] = inst;
        h.as[s] = horse_tx.as[s], h.seq[s] = horse_tx.seq[s];
    }
    // its coat: the coat frame +0xb78, the socks frame +0xb7c, and which colour AS plays at (0, 4)
    if (horse_coat_on()) {
        int32_t col = (int32_t)LD32(body + 0xb78), foot = (int32_t)LD32(body + 0xb7c);
        int kind = horse_coat_kind(as_layer_name(as_layer_rec(body, 0, 4)));
        if (kind >= 0 && col >= 0 && col < 255) {
            h.coat = (uint8_t)(col + 1);
            h.socks = (uint8_t)((foot >= 0 && foot < 31 ? foot + 1 : 0) | kind << 5);
        }
    }
    // its AS inputs: every registered float / int kind (the first COOP_HORSE_INPUTS), and the bools
    uint64_t hold = asin_holder(body);
    for (int k = 0; hold && k < 66 && h.n_in < COOP_HORSE_INPUTS; k++) {
        bool is_float = false, is_int = k == 42 || k == 43;
        for (int i = 0; i < COOP_ASIN_FLOATS; i++) is_float |= asin_float_kinds[i] == k;
        if (!is_float && !is_int) continue;
        uint64_t sl = asin_slot(hold, k);
        if (!sl) continue;
        uint32_t raw = LD32(sl);
        if (is_float) {
            float f;
            memcpy(&f, &raw, 4);
            if (!isfinite(f) || fabsf(f) > 100000) raw = 0;
        }
        h.in_kind[h.n_in] = (uint8_t)k, h.in_val[h.n_in] = raw, h.n_in++;
    }
    uint64_t sb = hold ? asin_slot(hold, 66) : 0, bv = sb ? LD64(sb) : 0;
    if (in_window(bv)) h.bools = LD64(bv);
    // the rider, relative to the saddle bone (else to the horse's matrix)
    if (riding) {
        float pm[12], ref[12], inv[12], rel[12];
        memcpy(pm, (void *)(uintptr_t)(pa + ACTOR_MTX), sizeof pm);
        bool saddle = bone_matrix(c, body, "Saddle_Root", ref);
        if (!saddle) memcpy(ref, hm, sizeof ref);
        if (mtx_inv(ref, inv)) {
            mtx_mul(inv, pm, rel);
            bool ok = true;
            for (int i = 0; i < 12 && ok; i++) ok = isfinite(rel[i]) && fabsf(rel[i]) <= ((i & 3) == 3 ? 10.0f : 1.5f);
            if (ok) {
                memcpy(h.rel, rel, sizeof rel);
                h.flags |= COOP_HORSE_RIDDEN | (saddle ? COOP_HORSE_REL_SADDLE : 0);
                if (horse_tx.part[3].actor && held_alive(&horse_tx.part[3])) {  // (which hands hold the reins)
                    uint8_t hb = LD8(horse_tx.part[3].actor + 0x868);
                    h.flags |= (hb & 1 ? COOP_HORSE_HAND_L : 0) | (hb & 2 ? COOP_HORSE_HAND_R : 0);
                }
            }
        }
    }
    if (!coop_horse_ok(&h)) {
        static unsigned said;
        if (said++ < 5) LOG("[coop] horse: state of %s failed the check, not sent\n", h.body);
        coop_net_set_horse(NULL);
        return;
    }
    if ((h.flags ^ horse_tx.sent.flags) & COOP_HORSE_RIDDEN)
        LOG("[coop] horse: sent %s %s, rider at %.2f %.2f %.2f from %s\n", h.body, h.flags & COOP_HORSE_RIDDEN ? "ridden" : "not ridden",
            h.rel[3], h.rel[7], h.rel[11], h.flags & COOP_HORSE_REL_SADDLE ? "Saddle_Root" : "the horse's root");
    if (h.coat != horse_tx.sent.coat || h.socks != horse_tx.sent.socks)
        LOG("[coop] horse: coat %d socks %d (%s) sent\n", h.coat - 1, (h.socks & 31) - 1, h.coat ? horse_coat_as[h.socks >> 5] : "unknown");
    if (horse_log() && memcmp(h.as, horse_tx.sent.as, sizeof h.as)) {
        char line[300] = "";
        for (int s = 0; s < COOP_HORSE_SLOTS; s++)
            if (h.as[s]) snprintf(line + strlen(line), sizeof line - strlen(line), " %d=%s", s, horse_as_names[h.as[s]]);
        LOG("[coop] horse sent AS:%s\n", line);
    }
    horse_tx.sent = h;
    coop_net_set_horse(&h);
}

// ---- the receiver: one set of puppets per figure (per other player)
static struct HorseRx {
    Pup p[HORSE_PARTS];
    uint8_t as[COOP_HORSE_SLOTS], seq[COOP_HORSE_SLOTS];
    bool ready[HORSE_PARTS];  // (playing the horse's AS: replay all when one becomes ready)
    float pos[3], rot[9], rel[12], mtx_prev[12], am_last[12];
    bool placed, rel_have, riding, have_prev, have_am_last, twin;
    uint64_t last_ns, twin_ns, retry_ns;
    uint8_t shown_coat, shown_socks;
    unsigned tick;
    uint32_t loads;
} horse_rx[FIGURES];

static char *horse_data;  // overlay table of the puppets built
static const char *horse_table[2048];
static int horse_count = -1;
// The puppet name for a sent actor name, "" when the overlay has none
static void horse_puppet(const char *real, char out[48]) {
    out[0] = 0;
    if (!real[0]) return;
    if (horse_count < 0) {
        horse_count = rt_coop_wanted() ? table_load(OVERLAY_DIR "/" HORSE_NAMES, &horse_data, horse_table, 2048) : 0;
        LOG("[coop] horse puppets in the overlay: %d%s\n", horse_count, horse_count ? "" : " (rebuild it: no " HORSE_NAMES ")");
    }
    char p[48];
    snprintf(p, sizeof p, HORSE_PREFIX "%.38s", real);
    if (in_table(horse_table, horse_count, p)) memcpy(out, p, sizeof p);
}

static void horse_write_inputs(uint64_t a, const CoopHorse *h) {
    uint64_t hold = asin_holder(a);
    if (!hold) return;
    for (int i = 0; i < h->n_in; i++) {
        uint64_t sl = asin_slot(hold, h->in_kind[i]);
        if (sl) ST32(sl, h->in_val[i]);
    }
    uint64_t sb = asin_slot(hold, 66), bv = sb ? LD64(sb) : 0;
    if (in_window(bv)) ST64(bv, h->bools);
    memcpy((void *)(uintptr_t)(a + ACTOR_VEL), h->vel, 12);
}

// Deletes the puppets of figure f (also the figure's removal: pups_drop calls this)
static void horse_drop(Cpu *c, int f, uint64_t pinfo) {
    struct HorseRx *r = &horse_rx[f];
    for (int k = 0; k < HORSE_PARTS; k++) {
        if (owned_alive(&r->p[k].o, pinfo)) {
            LOG("[coop] player %d: horse %s puppet %s deleted\n", fig[f].pid, horse_part_name[k], r->p[k].name);
            despawn_now(c, r->p[k].o.actor);
        }
    }
    uint32_t loads = r->loads;
    memset(r, 0, sizeof *r);
    r->loads = loads;
}

// Rotation smoothing: the 3x3 part blended toward the target, then made orthonormal again (columns = axes).
static void horse_orthonormal(float r[9]) {
    float x[3] = {r[0], r[3], r[6]}, y[3] = {r[1], r[4], r[7]}, z[3] = {r[2], r[5], r[8]};
    float n = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    if (!(n > 1e-4f)) return;
    for (int i = 0; i < 3; i++) z[i] /= n;
    float d = y[0] * z[0] + y[1] * z[1] + y[2] * z[2];
    for (int i = 0; i < 3; i++) y[i] -= d * z[i];
    n = sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
    if (!(n > 1e-4f)) return;
    for (int i = 0; i < 3; i++) y[i] /= n;
    x[0] = y[1] * z[2] - y[2] * z[1], x[1] = y[2] * z[0] - y[0] * z[2], x[2] = y[0] * z[1] - y[1] * z[0];
    for (int i = 0; i < 3; i++) r[i * 3] = x[i], r[i * 3 + 1] = y[i], r[i * 3 + 2] = z[i];
}

// The reins' grips follow the rider's hands: the HorseReins actor's bone links write the world matrix of Reins_5_L / _R
// to the rider's Weapon_L / Weapon_R every frame, through the model unit's bone setter (see the header). The puppet does
// the same with the figure's hands while the sent flags say that hand holds the reins; a grip no hand holds goes where the
// game puts it: on the horse's Spine_2 times a fixed offset.
static bool horse_bone_set(Cpu *c, uint64_t actor, const char *bone, const float m[12]) {
    if (!bone_mem) bone_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    uint64_t model = in_window(actor) ? LD64(actor + ACTOR_MODEL) : 0;
    if (!bone_mem || !in_window(model) || strlen(bone) >= 0x30) return false;
    for (int k = 0; k < 12; k++)
        if (!isfinite(m[k])) return false;
    memcpy((void *)(uintptr_t)(bone_mem + 0x40), bone, strlen(bone) + 1);
    ST64(bone_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(bone_mem + 8, bone_mem + 0x40);
    Cpu saved = *c;
    c->x[0] = model, c->x[1] = bone_mem;
    guest_call(c, G(A_BONE_INDEX));
    uint32_t idx = (uint32_t)c->x[0];
    *c = saved;
    if (idx >= 0xffff0000u || (idx & 0xffff) == 0xffff) return false;
    uint64_t units = LD64(model + 0x40), up = in_window(units) ? LD64(units + (uint64_t)(int16_t)(idx & 0xffff) * 8) : 0;
    uint64_t unit = in_window(up) ? LD64(up) : 0, vt = in_window(unit) ? LD64(unit) : 0, fn = in_window(vt) ? LD64(vt + 0x48) : 0;
    if (fn < G(0x7000000000ull) || fn >= G(0x7003000000ull)) return false;
    memcpy((void *)(uintptr_t)(bone_mem + 0x80), m, 48);
    float one[4] = {1, 1, 1, 0};
    memcpy((void *)(uintptr_t)(bone_mem + 0xc0), one, 16);
    c->x[0] = unit, c->x[1] = bone_mem + 0x80, c->x[2] = bone_mem + 0xc0, c->x[3] = (uint64_t)(int64_t)((int32_t)idx >> 16);
    guest_call(c, fn);
    *c = saved;
    return true;
}
static void horse_reins_hands(Cpu *c, int f, const CoopHorse *h, const float am_prev[12], const float am[12], bool have_am) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_REINS");
    struct HorseRx *r = &horse_rx[f];
    uint64_t body = r->ready[0] ? r->p[0].o.actor : 0, reins = r->ready[3] ? r->p[3].o.actor : 0;
    if (!on || !reins || !body) return;
    // The setter takes the bone's matrix relative to the reins skeleton's root bone Reins_Root, applied from the next
    // frame on. Reins_Root is read from its last pose and carried along with this frame's move of the puppets.
    float inv[12], delta[12], rinv[12], root[12], root_now[12], pinv[12], pdelta[12];
    if (!bone_matrix(c, reins, "Reins_Root", root)) return;
    const float *rm = (const float *)(uintptr_t)(reins + ACTOR_MTX);
    bool prev = r->have_prev && mtx_inv(r->mtx_prev, pinv);
    if (prev) {
        mtx_mul(rm, pinv, pdelta);
        mtx_mul(pdelta, root, root_now);
    } else memcpy(root_now, root, sizeof root);
    if (!mtx_inv(root_now, rinv)) return;
    // the figure's hand bones are from its last pose (at am_prev): carried along to where it was just put (am)
    bool av = have_am && mtx_inv(am_prev, inv);
    if (av) mtx_mul(am, inv, delta);
    static const float spine_off[2][12] = {{1, 0, 0, 0.44f, 0, 1, 0, 0.15f, 0, 0, 1, -0.25f},
                                           {1, 0, 0, 0.44f, 0, -1, 0, 0.15f, 0, 0, -1, 0.25f}};
    float spine[12], spine_now[12];
    bool sp = bone_matrix(c, body, "Spine_2", spine);
    if (sp) {
        if (prev) mtx_mul(pdelta, spine, spine_now);
        else memcpy(spine_now, spine, sizeof spine);
    }
    static const char *const hand[2] = {"Weapon_L", "Weapon_R"}, *const grip[2] = {"Reins_5_L", "Reins_5_R"};
    for (int s = 0; s < 2; s++) {
        float hb[12], w[12], lm[12];
        bool held = av && (h->flags & (s ? COOP_HORSE_HAND_R : COOP_HORSE_HAND_L)) && bone_matrix(c, fig[f].o.actor, hand[s], hb);
        if (held) mtx_mul(delta, hb, w);
        else if (sp) mtx_mul(spine_now, spine_off[s], w);
        else continue;
        mtx_mul(rinv, w, lm);
        horse_bone_set(c, reins, grip[s], lm);
    }
}

// The same horse standing in our world too (both saves have it there): no puppet on top
static struct { float at[3]; const char *name; bool found; int f; } horse_twin_q;
static int horse_want_body(const char *n) { return horse_body_name(n) ? 1 : -1; }
static void horse_twin_seen(uint64_t a, const char *name) {
    float p[3];
    if (horse_twin_q.found || strcmp(name, horse_twin_q.name) || enemy_dist(a, horse_twin_q.at, p) >= 1.5f) return;
    for (int f = 0; f < FIGURES; f++)
        for (int k = 0; k < HORSE_PARTS; k++)
            if (horse_rx[f].p[k].o.actor == a) return;  // (one of our own puppets)
    horse_twin_q.found = true;
}

// A puppet for `want` ("": none): true when it is up. At most one is made per frame (*made), and none during an event
// or a menu.
static bool horse_pup_need(Cpu *c, int f, uint64_t pinfo, Pup *p, const char *want, bool quiet, bool *made) {
    bool alive = owned_alive(&p->o, pinfo);
    if (alive && strcmp(p->name, want)) {
        if (quiet) return true;
        despawn_now(c, p->o.actor), alive = false;
    }
    if (!alive) {
        uint64_t retry = p->retry_frame;
        memset(p, 0, sizeof *p);
        p->retry_frame = retry;
        if (!want[0] || quiet || *made || net_frames < p->retry_frame) return false;
        owned_set(&p->o, spawn_now(c, want, fig[f].pos), pinfo);
        *made = true;
        p->retry_frame = net_frames + (p->o.actor ? 20 : 60);  // (no player makes ours create every frame)
        if (!p->o.actor) return false;
        memcpy(p->name, want, 48);
        LOG("[coop] player %d: horse puppet %s made\n", fig[f].pid, want);
    }
    return true;
}

// (receiver) figure f's player's horse: puppets, their AS, and the figure seated on it. Call after the figure's matrix is
// written (write_mtx in net_frame) and before armor_frame / gear_frame.
static void horse_frame(Cpu *c, int f, uint64_t pinfo) {
    if (!horse_on()) return;
    struct HorseRx *r = &horse_rx[f];
    if (load_count != r->loads) {  // (a save load: every actor is gone)
        memset(r, 0, sizeof *r);
        r->loads = load_count;
    }
    if (load_on || !share_in_world()) return;
    uint64_t now = plat_now_ns();
    bool quiet = share_paused() || framepace_in_event(), any = false;
    for (int k = 0; k < HORSE_PARTS; k++) any |= r->p[k].o.actor != 0;
    CoopHorse h;
    double age = 1e9;
    coop_net_view(fig[f].pid);
    bool got = coop_net_remote_horse(&h, &age);
    coop_net_view(-1);
    bool av = fig[f].avatar && fig[f].born && net_frames - fig[f].born >= 6 && owned_alive(&fig[f].o, pinfo);
    bool show = av && got && age < 1.0 && (h.flags & COOP_HORSE_SHOWN) && horse_body_name(h.body);
    if (show && !(h.flags & COOP_HORSE_RIDDEN)) {  // (hidden when the same horse stands in our world too)
        if (now >= r->twin_ns) {
            r->twin_ns = now + 1000000000ull;
            horse_twin_q.at[0] = h.mtx[3], horse_twin_q.at[1] = h.mtx[7], horse_twin_q.at[2] = h.mtx[11];
            horse_twin_q.name = h.body, horse_twin_q.found = false;
            uint64_t pa = LD64(pinfo + PINFO_PLAYER);
            if (in_window(pa)) walk_actors(c, pa, horse_want_body, horse_twin_seen);
            if (horse_twin_q.found != r->twin)
                LOG("[coop] player %d: horse %s %s\n", fig[f].pid, h.body, horse_twin_q.found ? "stands here in our world too: hidden" : "shown");
            r->twin = horse_twin_q.found;
        }
        if (r->twin) show = false;
    } else
        r->twin = false, r->twin_ns = 0;
    if (!show) {
        if (any && !quiet) horse_drop(c, f, pinfo);
        return;
    }
    char want[HORSE_PARTS][48];
    const char *real[HORSE_PARTS] = {h.body, h.mane, h.saddle, h.reins};
    for (int k = 0; k < HORSE_PARTS; k++) horse_puppet(real[k], want[k]);
    bool made = false, body_ok = horse_pup_need(c, f, pinfo, &r->p[0], want[0], quiet, &made);
    for (int k = 1; k < HORSE_PARTS; k++) horse_pup_need(c, f, pinfo, &r->p[k], body_ok ? want[k] : "", quiet, &made);
    if (!body_ok) return;
    // place: smoothed toward the sent matrix (packets come 20 times a second)
    double dt = r->last_ns && now > r->last_ns ? (now - r->last_ns) / 1e9 : 1 / 60.0;
    r->last_ns = now;
    float k = (float)(dt * 12 > 1 ? 1 : dt * 12), d2 = 0;
    float tp[3] = {h.mtx[3], h.mtx[7], h.mtx[11]}, tr[9] = {h.mtx[0], h.mtx[1], h.mtx[2], h.mtx[4], h.mtx[5], h.mtx[6],
                                                            h.mtx[8], h.mtx[9], h.mtx[10]};
    for (int i = 0; i < 3; i++) d2 += (tp[i] - r->pos[i]) * (tp[i] - r->pos[i]);
    if (!r->placed || d2 > 20 * 20) k = 1;  // (new, or far: jump there)
    for (int i = 0; i < 3; i++) r->pos[i] += (tp[i] - r->pos[i]) * k;
    for (int i = 0; i < 9; i++) r->rot[i] += (tr[i] - r->rot[i]) * k;
    horse_orthonormal(r->rot);
    r->placed = true;
    float m[12] = {r->rot[0], r->rot[1], r->rot[2], r->pos[0], r->rot[3], r->rot[4], r->rot[5], r->pos[1],
                   r->rot[6], r->rot[7], r->rot[8], r->pos[2]};
    uint64_t body = r->p[0].o.actor;
    memcpy(r->mtx_prev, (void *)(uintptr_t)(body + ACTOR_MTX), sizeof r->mtx_prev);
    r->have_prev = r->p[0].frames > 0;
    bool resync = false;
    uint64_t tg[HORSE_PARTS];
    for (int p = 0; p < HORSE_PARTS; p++) {
        tg[p] = 0;
        if (!owned_alive(&r->p[p].o, pinfo)) { r->ready[p] = false; continue; }
        memcpy((void *)(uintptr_t)(r->p[p].o.actor + ACTOR_MTX), m, sizeof m);
        memcpy((void *)(uintptr_t)(r->p[p].o.actor + ACTOR_MTX2), m, sizeof m);
        r->p[p].frames++;
        bool ready = r->p[p].frames >= 6;  // (its AS and model are ready by then)
        if (ready && !r->ready[p]) resync = true;
        r->ready[p] = ready;
        tg[p] = ready ? r->p[p].o.actor : 0;
    }
    // inputs, then the AS, all parts in the same frame
    for (int p = 0; p < HORSE_PARTS; p++)
        if (tg[p]) horse_write_inputs(tg[p], &h);
    for (int s = 0; s < COOP_HORSE_SLOTS; s++) {
        if (!resync && h.as[s] == r->as[s] && h.seq[s] == r->seq[s]) continue;
        for (int p = 0; p < HORSE_PARTS; p++) {
            if (!tg[p]) continue;
            if (h.as[s]) play_as(c, tg[p], horse_as_names[h.as[s]], s, 0);
            else if (r->as[s]) stop_as(c, tg[p], s, 0);
        }
        if (h.as[s] != r->as[s] && (horse_log() || s == 0))
            LOG("[coop] player %d: horse puppet slot %d %s\n", fig[f].pid, s, h.as[s] ? horse_as_names[h.as[s]] : "(stopped)");
        r->as[s] = h.as[s], r->seq[s] = h.seq[s];
    }
    // the accessories in step with the body (separate AS instances: same phase each frame)
    if (tg[0])
        for (int p = 1; p < HORSE_PARTS; p++) {
            if (!tg[p]) continue;
            for (int s = 0; s < COOP_HORSE_SLOTS; s++) {
                const char *nb = as_layer_name(as_layer_rec(tg[0], s, 0));
                if (nb[0] && !strcmp(nb, as_layer_name(as_layer_rec(tg[p], s, 0)))) as_sync_layer(c, tg[p], tg[0], s, s, 0, 0);
            }
        }
    // the coat: on a change or a newly ready part, else checked every 15 frames (held frame, AS still playing)
    if (h.coat && horse_coat_on() && (h.socks >> 5) < COOP_HORSE_COAT_KINDS) {
        bool chg = h.coat != r->shown_coat || h.socks != r->shown_socks;
        if (chg || resync || ++r->tick % 15 == 0)
            for (int p = 0; p < 2; p++)
                if (tg[p]) horse_coat_apply(c, tg[p], p, &h, chg || resync);
        if (chg && tg[0]) {
            LOG("[coop] player %d: horse puppet coat %d socks %d (%s)%s\n", fig[f].pid, h.coat - 1, (h.socks & 31) - 1,
                horse_coat_as[h.socks >> 5], tg[1] ? ", mane too" : "");
            r->shown_coat = h.coat, r->shown_socks = h.socks;
        }
    }
    // the rider: the figure on the puppet's saddle bone (bones are one frame old: carried along this frame's move)
    bool ride = (h.flags & COOP_HORSE_RIDDEN) && tg[0];
    if (ride != r->riding) LOG("[coop] player %d: figure %s the horse puppet\n", fig[f].pid, ride ? "seated on" : "no longer on");
    r->riding = ride;
    if (!ride) {
        r->rel_have = r->have_am_last = false;
        CoopHorse nh = h;  // (the grips on the horse: no hand holds them)
        nh.flags &= ~(COOP_HORSE_HAND_L | COOP_HORSE_HAND_R);
        float am[12];
        memcpy(am, (void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX), sizeof am);
        horse_reins_hands(c, f, &nh, am, am, false);
        return;
    }
    float ref[12];
    bool bone = (h.flags & COOP_HORSE_REL_SADDLE) && bone_matrix(c, body, "Saddle_Root", ref);
    if (bone && r->have_prev) {
        float inv[12], delta[12], moved[12];
        if (mtx_inv(r->mtx_prev, inv)) {
            mtx_mul(m, inv, delta);
            mtx_mul(delta, ref, moved);
            memcpy(ref, moved, sizeof ref);
        }
    }
    if (!bone) {
        if (h.flags & COOP_HORSE_REL_SADDLE) return;  // (the puppet's bones are not there yet: the plain placement stays)
        memcpy(ref, m, sizeof ref);
    }
    if (!r->rel_have) memcpy(r->rel, h.rel, sizeof r->rel), r->rel_have = true;
    for (int i = 0; i < 12; i++) r->rel[i] += (h.rel[i] - r->rel[i]) * k;
    float am[12];
    mtx_mul(ref, r->rel, am);
    for (int i = 0; i < 12; i++)
        if (!isfinite(am[i])) return;
    // where the figure was put last frame: its hand bones are from that pose
    float am_prev[12];
    bool have_am = r->have_am_last;
    memcpy(am_prev, r->am_last, sizeof am_prev);
    memcpy(r->am_last, am, sizeof am), r->have_am_last = true;
    memcpy((void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX), am, sizeof am);
    memcpy((void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX2), am, sizeof am);
    horse_reins_hands(c, f, &h, am_prev, am, have_am);
    fig[f].pos[0] = am[3], fig[f].pos[1] = am[7], fig[f].pos[2] = am[11];  // (the armor, gear and name tag follow)
    fig[f].yaw = atan2f(am[2], am[0]) * 57.29578f;
}

// (rt_coop_frame: no world: loading, or the title screen) host state only: the actors are gone
static void horse_not_in_world(void) {
    memset(&horse_tx, 0, sizeof horse_tx);
    memset(horse_rx, 0, sizeof horse_rx);
    if (coop_net_on()) coop_net_set_horse(NULL);
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void horse_reset(void) {
    memset(&horse_tx, 0, sizeof horse_tx);
    memset(horse_rx, 0, sizeof horse_rx);
    memset(&horse_find, 0, sizeof horse_find), memset(&horse_own, 0, sizeof horse_own);
}
