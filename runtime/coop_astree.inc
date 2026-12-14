// Part of runtime/coop.c (included there right before figure_animate, same translation unit): how the figures play their
// player's AS trees, beyond the plain play by name. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT,
// Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/astree.inc (astree_settle, ASRESTART,
// astree_upper_weight, the carrying rule, astree_map, GUARDSYNC, PHASEGATE, CLIPMATCH, astree_horse_aim) and the Slate part of
// runtime/coop/avatar.inc. Per figure; no function hooks.
//
//  - Upper-body actions in layer 1.1 (whistle, bow aim, item throw, guard): on the player the weight of 1.0 (record +0x10) is 0
//    while 1.1 plays one; on a figure it stayed 1 and covered it. Written 0 here, back to 1 after. SAVAGEWIND_COOP_UPPER11=0: off.
//  - Carrying (a Grab* AS in 1.1: barrels, pots, pouch items): that layer does not show on a figure, so it plays in 1.0.
//    SAVAGEWIND_COOP_GRABMAIN=0: off.
//  - Guard / lock-on (*AttentionUpper): weights as above, the legs follow the guard while standing, raising the shield restarts
//    nothing else. SAVAGEWIND_COOP_GUARDSYNC=0: off. 1.1 takes 0.0's phase only when the game's own check allows: _PHASEGATE=0.
//  - The body layers of one AS start together (a sender's slot 1 often switches a frame after slot 0).
//  - SlippingDown (one stiff frame, the ragdoll's target pose) plays as SlippingDownLand. SAVAGEWIND_COOP_ASMAP=0: off.
//  - A puppet's layer whose clip differs from the figure's under the same AS (a selector that tests a bone the armor has not)
//    plays CoopWait for a frame and the AS again, once. SAVAGEWIND_COOP_CLIPMATCH=0: off.
//  - Horseback bow: the twist clip of 0.1 at the sender's frame. SAVAGEWIND_COOP_HORSEAIM=0: off.
//  - Sender: a pause menu sends the calm loop of the family (standing: the Slate held up, SAVAGEWIND_COOP_PAUSE_PAD=0: plain
//    Wait) instead of a frozen tree (SAVAGEWIND_COOP_PAUSE_IDLE=0: off); the same AS started again is seen by its time object
//    (its instance pointer stays the same: SAVAGEWIND_COOP_ASRESTART=0: off).
//  - No body AS at all (an event drives our Link with its own scene AS, which no table knows): the figure stands (Wait) instead
//    of showing the bind pose. SAVAGEWIND_COOP_EVENTWAIT=0: off.
#define AS_REC_WEIGHT 0x10
#define A_AS_RES_CTX 0x70014a4d3cull
#define A_AS_LAYER_SYNC_OK 0x70014bc108ull
#define ASRESTART_START_F 1.6f  // (frames: the new time object's frame at the first look after a restart)
#define AT_TARGETS (1 + COOP_ARMOR_SLOTS)
#define AT_UP (COOP_AS_LAYERS)       // layer 1.0
#define AT_UP1 (COOP_AS_LAYERS + 1)  // layer 1.1

static bool at_sw(const char *name, int *cache) {
    if (*cache < 0) {
        char env[64];
        snprintf(env, sizeof env, "SAVAGEWIND_COOP_%s", name);
        const char *e = getenv(env);
        *cache = !(e && !strcmp(e, "0"));
    }
    return *cache;
}
#define AT_ON(name) ({ static int at_c_ = -1; at_sw(name, &at_c_); })
static bool at_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static const char *at_name(uint16_t i) { return i && i < as_count ? as_names[i] : ""; }

static struct {
    uint64_t actor;          // whom the rest is about
    bool zeroed, aim_set;    // (UPPER11) 1.0's weight is ours; (HORSEAIM) 0.0 / 0.1's are
    float w01;
    struct { const char *seen, *back; uint8_t check, replayed; } clip[2][COOP_AS_LAYERS];
} at[FIGURES][AT_TARGETS];
static uint64_t at_target(int f, int k) {
    if (!k) return fig[f].o.actor;
    return fig[f].pup[k - 1].frames >= 6 ? fig[f].pup[k - 1].o.actor : 0;
}
static void at_targets(int f) {  // (a new avatar or puppet: nothing of ours to undo)
    for (int k = 0; k < AT_TARGETS; k++) {
        uint64_t a = at_target(f, k);
        if (a != at[f][k].actor) memset(&at[f][k], 0, sizeof at[f][k]), at[f][k].actor = a;
    }
}

// The time object of a layer's instance: +4 frame, +0xc rate, +0x14 the clip's last frame (0: none)
static uint64_t as_layer_time(Cpu *c, uint64_t rec) {
    uint64_t inst = rec ? LD64(rec + 0x18) : 0, res = rec ? LD64(rec) : 0;
    if (!in_window(inst) || !in_window(res) || !in_window(LD64(inst))) return 0;
    uint64_t fn = LD64(LD64(inst) + 200);
    if (fn < G(0x7000000000ull) || fn >= G(0x7003000000ull)) return 0;
    Cpu saved = *c;
    c->x[0] = res;
    guest_call(c, G(A_AS_RES_CTX));
    uint64_t ctx = c->x[0];
    *c = saved;
    c->x[0] = inst, c->x[1] = res, c->x[2] = ctx;
    guest_call(c, fn);
    uint64_t t = c->x[0];
    *c = saved;
    return in_window(t) ? t : 0;
}

// ---- sender
static uint64_t at_pad_until_ns;  // the Slate pose of a pause menu is being sent
static bool share_paused(void);
static bool at_pausing(void) { return AT_ON("PAUSE_IDLE") && share_paused(); }
static bool at_restarted(Cpu *c, int i, uint64_t rec, uint64_t inst, bool same) {  // the same AS started again (i: slot / layer)
    static uint64_t time_last[AS_N];
    static float frame_last[AS_N];
    static int on = -1;
    if (on < 0) on = at_sw("ASRESTART", &on) && LD32(G(A_AS_RES_CTX)) != 0;
    uint64_t tm = on && inst ? as_layer_time(c, rec) : 0;
    float fr = -1;
    if (tm) memcpy(&fr, (void *)(uintptr_t)(tm + 4), 4);
    if (!isfinite(fr)) fr = -1;
    bool again = same && tm && time_last[i] && tm != time_last[i] && fr >= 0 && fr <= ASRESTART_START_F && frame_last[i] > fr + 0.5f;
    time_last[i] = tm, frame_last[i] = fr;
    return again;
}
static void at_settle(CoopAsTree *t) {
    const char *n0 = at_name(t->as[0]), *idle = "Wait";
    if (!n0[0] || at_starts(n0, "Wait") || at_starts(n0, "Dead") || at_starts(n0, "Die") || at_starts(n0, "Horse") ||
        at_starts(n0, "Parashawl") || !strcmp(n0, "Fall") || !strcmp(n0, "SwimWait") || !strcmp(n0, "ClimbWait"))
        idle = n0;  // (calm already, or a state the figure shows on its own)
    else if (at_starts(n0, "Swim") || at_starts(n0, "WaterDive")) idle = "SwimWait";
    else if (at_starts(n0, "Climb") || at_starts(n0, "WallOff")) idle = "ClimbWait";
    else if (at_starts(n0, "Ladder")) idle = "LadderWait";
    else if (at_starts(n0, "Squat")) idle = "SquatWait";
    else if (at_starts(n0, "Jump") || strstr(n0, "Fall") || at_starts(n0, "SkyDive")) idle = "Fall";
    bool pad = AT_ON("PAUSE_PAD") && as_index("ItemScopeReady") && (!strcmp(idle, "Wait") || (idle == n0 && at_starts(n0, "Wait")));
    if (pad) idle = "ItemScopeReady", at_pad_until_ns = plat_now_ns() + 300000000ull;
    uint16_t body = idle == n0 ? t->as[0] : (uint16_t)as_index(idle);
    if (!body) return;
    uint16_t face = (uint16_t)as_index("FaceDefault"), skin = t->as[4 * COOP_AS_LAYERS];
    memset(t->as, 0, sizeof t->as);
    t->as[0] = t->as[AT_UP] = body, t->as[3 * COOP_AS_LAYERS] = face, t->as[4 * COOP_AS_LAYERS] = skin;
    for (int i = 0; i < 5; i++) t->f[i] = 0;  // (kinds 0..4: the sticks)
    memset(t->vel, 0, sizeof t->vel);
}
static void at_horse_aim_read(Cpu *c, uint64_t pa, CoopAsTree *t) {
    uint64_t rec = as_layer_rec(pa, 0, 1), tm = 0;
    float fr = -1;
    if (rec && at_starts(as_layer_name(rec), "AimHorseLower") && (tm = as_layer_time(c, rec)) != 0) memcpy(&fr, (void *)(uintptr_t)(tm + 4), 4);
    unsigned v = isfinite(fr) && fr >= 0 && fr < 1000 ? 1 + (unsigned)(fr * 64 + 0.5f) : 0;
    t->horse_aim[0] = (uint8_t)v, t->horse_aim[1] = (uint8_t)(v >> 8);
}
// The Slate in the hand while the menu's pose is sent (it stays on the hip there): where it was last held, else on Weapon_L
// (HOLDWIDE, Savage Wind Co-op 0.6.4: the partner's hands missed the Korok Leaf's stalk) The Korok Leaf sits ~90 deg off our
// Weapon_R in the hand: its own model offset, not a turned wrist (the two-handers measure ~50). gear_read sends every held
// Weapon_Lsword_* on Arm_2_R (HOLDARM) and HOLDWRIST then turned the avatar's wrist 90 deg, so the hand no longer closed on the
// stalk. One more than 70 deg off Weapon_R is sent on Weapon_R as it is. Decided once per item while it is in the hand (no
// flipping between the two bones during a swing). Here, after gear_read, as gear_read is not touched.
// SAVAGEWIND_COOP_HOLDWIDE=0: off.
static void at_holdwide(CoopState *s) {
    CoopGear *g = &s->gear[COOP_GEAR_WEAPON];
    if (!AT_ON("HOLDWIDE") || !g->name[0] || g->bone != COOP_BONE_ARM_R || strncmp(g->name, "Weapon_Lsword_", 14)) return;
    uint64_t actor = held[COOP_GEAR_WEAPON].actor;
    static char wide_name[32];
    static bool wide;
    float m[12], wi[12], gw[12];
    if (!in_window(actor) || !bone_have[COOP_BONE_WEAPON_R] || !mtx_inv(bone_now[COOP_BONE_WEAPON_R], wi)) return;
    memcpy(m, (void *)(uintptr_t)(actor + ACTOR_MTX), sizeof m);
    mtx_mul(wi, m, gw);
    if (strcmp(wide_name, g->name)) {
        float cosang = (gw[0] + gw[5] + gw[10] - 1) * 0.5f;
        wide = cosang < 0.342f;  // (cos 70 deg)
        snprintf(wide_name, sizeof wide_name, "%s", g->name);
        LOG("[coop] look: %s held %.0f deg off Weapon_R: sent on %s (HOLDWIDE)\n", g->name,
            acosf(fmaxf(-1.0f, fminf(1.0f, cosang))) * 57.2958f, wide ? "Weapon_R" : "Arm_2_R");
    }
    if (wide) g->bone = COOP_BONE_WEAPON_R, memcpy(g->rel, gw, sizeof g->rel);
}
// (PADSTOW, Savage Wind Co-op 0.6.4: with a sword and shield drawn, opening the weapon wheel showed the partner holding the
// Slate up with the shield still on that arm) While the menu pose is sent, a weapon / shield / bow held in a hand is sent at
// the place it last had on the back (the same item), or not at all when it was never seen there: the Slate pose has empty
// hands. SAVAGEWIND_COOP_PADSTOW=0: off.
static void at_padstow(CoopState *s, bool pad) {
    static CoopGear stowed[COOP_GEAR_BOW + 1];
    if (!AT_ON("PADSTOW")) return;
    for (int k = COOP_GEAR_WEAPON; k <= COOP_GEAR_BOW; k++) {
        CoopGear *w = &s->gear[k];
        if (!w->name[0]) continue;
        bool in_hand = w->bone == COOP_BONE_WEAPON_R || w->bone == COOP_BONE_WEAPON_L || w->bone == COOP_BONE_ARM_R;
        if (!pad) {
            if (!in_hand && w->bone != COOP_BONE_NONE) stowed[k] = *w;
            continue;
        }
        if (!in_hand) continue;
        if (!strcmp(stowed[k].name, w->name)) *w = stowed[k];
        else w->bone = COOP_BONE_NONE;
    }
}
static void at_slate_gear(CoopState *s) {
    static CoopGear hand;
    CoopGear *g = &s->gear[COOP_GEAR_SLATE];
    at_holdwide(s);
    bool pad = plat_now_ns() < at_pad_until_ns;
    at_padstow(s, pad);
    if (!pad) {
        if (g->name[0] && (g->bone == COOP_BONE_WEAPON_L || g->bone == COOP_BONE_WEAPON_R)) hand = *g;
        return;
    }
    static const float rel[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (hand.name[0]) *g = hand;
    else if (g->name[0]) g->bone = COOP_BONE_WEAPON_L, memcpy(g->rel, rel, sizeof rel);
}

// ---- receiver
static bool at_upper_loop(const char *n) {  // a loop of 1.1 that runs alongside the walk / idle of 0.0
    size_t k = strlen(n);
    return k > 5 && !strcmp(n + k - 5, "Upper") && (at_starts(n, "Move") || at_starts(n, "Wait") || at_starts(n, "Squat"));
}
static bool at_attn_upper(const char *n) {
    size_t k = strlen(n);
    return k > 14 && !strcmp(n + k - 14, "AttentionUpper");
}
// What the figure plays instead of some of the player's AS (f's records hold the mapped ones)
static Cpu *avx_cpu;  // (coop_avatar.inc: the Cpu net_frame gave this frame; as_layer_time needs one)
static void at_map(int f, CoopAsTree *t) {
    const int arm = 2 * COOP_AS_LAYERS;
    const uint16_t arm_raw = t->as[arm];  // (as sent)
    if (!t->as[0] && AT_ON("EVENTWAIT")) {  // (an event's own scene AS: stopping every body layer shows the bind pose)
        uint16_t w = (uint16_t)as_index("Wait");
        memset(t->as, 0, sizeof(uint16_t) * 3 * COOP_AS_LAYERS);
        t->as[0] = t->as[AT_UP] = w;
    }
    if (at_starts(at_name(t->as[AT_UP1]), "Grab") && AT_ON("GRABMAIN"))
        t->as[AT_UP] = t->as[AT_UP1], t->seq[AT_UP] = t->seq[AT_UP1], t->as[AT_UP1] = 0;
    if (AT_ON("ASMAP"))
        for (int i = 0; i <= AT_UP; i += AT_UP)
            if (!strcmp(at_name(t->as[i]), "SlippingDown") && as_index("SlippingDownLand")) t->as[i] = (uint16_t)as_index("SlippingDownLand");
    // (OFFHOLD, Savage Wind Co-op 0.6.4: the sheathe from the fighting stance looked off) WaitAttention picks its clip by the
    // Weapon input (kind 44) and re-judges every frame: a sword gives the battle clip, none the plain one. Mid-sheathe
    // (WeaponEquipOff in 2.0) the sender's Weapon becomes "": the player's own body keeps the battle clip until the sheathe
    // ends, the avatar switched at once. While WeaponEquipOff plays over WaitAttention the avatar keeps the last weapon.
    // SAVAGEWIND_COOP_OFFHOLD=0: off.
    {
        static uint8_t held_w[FIGURES];
        int off_as = as_index("WeaponEquipOff"), wa_as = as_index("WaitAttention");
        bool off = AT_ON("OFFHOLD") && off_as && wa_as && arm_raw == off_as && t->as[0] == wa_as;
        if (!off) held_w[f] = 0;
        else if (t->str[0]) held_w[f] = t->str[0];
        else if (held_w[f]) {
            static unsigned said;
            if (said++ < 3) LOG("[coop] tree: sheathe from the stance: weapon input kept until it ends (OFFHOLD)\n");
            t->str[0] = held_w[f];
        }
    }
    // (STANCEOFF, Savage Wind Co-op 0.6.4: the sheathe from the fighting stance "looks way off") Whenever the player draws /
    // sheathes in 2.0 alone (from the stance over WaitAttention, walking over Move, a quick draw right after a sheathe; 1.1
    // holds an idle upper loop for a few frames or nothing), the avatar's 2.0 copy drew another arm path: hand 30-80 cm off for
    // the whole clip (cause not found). Played in 1.1 (the upper body; at_upper_weight zeroes 1.0 under it) it matches within
    // a few cm. Only until the clip has played once: 2.0 keeps the name after a draw ends, and 1.1 would then hold the upper
    // body still. SAVAGEWIND_COOP_STANCEOFF=0: off.
    {
        const int up = AT_UP1;
        static uint16_t done_as[FIGURES];
        static uint8_t done_seq[FIGURES];
        int on_idx = as_index("WeaponEquipOn"), off_idx = as_index("WeaponEquipOff");
        const char *upn = at_name(t->as[up]);
        bool up_free = !upn[0] || at_upper_loop(upn) || at_starts(upn, "WaitAttention") || at_starts(upn, "MoveAttention");
        Cpu *c = avx_cpu;
        if (AT_ON("STANCEOFF") && c && on_idx && off_idx && t->as[arm] && (t->as[arm] == on_idx || t->as[arm] == off_idx) &&
            t->as[0] != t->as[arm] && up_free && !(done_as[f] == t->as[arm] && done_seq[f] == t->seq[arm])) {
            uint64_t av = fig[f].o.actor, r11 = av ? as_layer_rec(av, 1, 1) : 0, tm = 0;
            bool ended = false;
            if (r11 && !strcmp(as_layer_name(r11), at_name(t->as[arm])) && fig[f].as[up] == t->as[arm] &&
                fig[f].seq[up] == t->seq[arm] && (tm = as_layer_time(c, r11))) {
                float fr, end;
                memcpy(&fr, (void *)(uintptr_t)(tm + 4), 4), memcpy(&end, (void *)(uintptr_t)(tm + 20), 4);
                ended = end > 1 && fr >= end - 0.6f;
            }
            if (ended) {
                done_as[f] = t->as[arm], done_seq[f] = t->seq[arm];
                t->as[arm] = 0, t->seq[arm] = 0;  // (played: not again on the arm either)
            } else {
                t->as[up] = t->as[arm], t->seq[up] = t->seq[arm], t->as[arm] = 0, t->seq[arm] = 0;
                static unsigned said;
                if (said++ < 3) LOG("[coop] tree: draw / sheathe over another body AS played on the upper body (STANCEOFF)\n");
            }
        } else if (AT_ON("STANCEOFF") && t->as[arm] && done_as[f] == t->as[arm] && done_seq[f] == t->seq[arm]) {
            t->as[arm] = 0, t->seq[arm] = 0;
        } else if (!t->as[arm] || t->as[arm] != done_as[f]) {
            done_as[f] = 0;
        }
    }
}
// (DRAWSNAP, Savage Wind Co-op 0.6.4: the player's own draw / sheathe snaps the arm to the grab pose at once; the figure blended
// into it over the AS-to-AS frames, so the hand travelled to the weapon) a draw / sheathe starts with no blend, as the game's
// own cancelled draw does (the last argument of the game's play, 0 = cut to the new AS). figure_animate (coop.c, not touched)
// plays with the blend, so the layers that started this frame are played again here with the cut, in the same frame, from
// at_horse_aim: they are at their first frame either way. SAVAGEWIND_COOP_DRAWSNAP=0: blended, as before.
static bool at_snap[FIGURES][AS_N];
static void at_play_cut(Cpu *c, uint64_t actor, const char *name, int slot, int layer) {
    uint64_t as = LD64(actor + ACTOR_AS);
    size_t n = strlen(name);
    if (!in_window(as) || n >= 0xc0 || !anim_mem) return;
    memcpy((void *)(uintptr_t)(anim_mem + 0x40), name, n + 1);
    ST64(anim_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(anim_mem + 8, anim_mem + 0x40);
    Cpu saved = *c;
    float m1 = -1.0f;
    memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
    memcpy(&c->v[0], &m1, 4), memcpy(&c->v[1], &m1, 4);
    c->x[0] = as, c->x[1] = anim_mem, c->x[2] = (uint64_t)slot, c->x[3] = (uint64_t)layer, c->x[4] = 0;
    guest_call(c, G(A_PLAY_AS));
    *c = saved;
}
static void at_drawsnap(Cpu *c, int f) {
    for (int i = 0; i < AS_N; i++) {
        if (!at_snap[f][i]) continue;
        at_snap[f][i] = false;
        if (!AT_ON("DRAWSNAP") || !fig[f].as[i] || fig[f].as[i] >= as_count) continue;
        const char *nm = as_names[fig[f].as[i]];
        for (int k = 0; k < AT_TARGETS; k++) {
            uint64_t a = at[f][k].actor;
            if (a) at_play_cut(c, a, nm, i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
        }
    }
}
// Which layers start now: the body layers of one AS together
static void at_starts_together(int f, const CoopAsTree *t, bool start[AS_N]) {
    for (int i = 0; i < AS_N; i++) start[i] = t->as[i] < as_count && (t->as[i] != fig[f].as[i] || t->seq[i] != fig[f].seq[i]);
    const char *n1 = at_name(t->as[AT_UP1]);
    bool loop1 = n1[0] && at_upper_loop(n1), attn1 = loop1 && AT_ON("GUARDSYNC") && at_attn_upper(n1);
    if (t->as[0] && t->as[0] == t->as[AT_UP] && (start[0] || start[AT_UP] || (start[AT_UP1] && loop1 && !attn1))) {
        start[0] = start[AT_UP] = true;
        if (loop1 && !attn1) start[AT_UP1] = true;
    }
    for (int i = 0; i < AS_N; i++) {  // (DRAWSNAP: a draw / sheathe starting now is replayed without the blend)
        const char *n = start[i] ? at_name(t->as[i]) : "";
        at_snap[f][i] = at_starts(n, "WeaponEquip") || at_starts(n, "CoopEquip") || at_starts(n, "ItemEquipLeft") || at_starts(n, "GuardEquip");
    }
}
static void at_upper_weight(int f) {
    if (!AT_ON("UPPER11")) return;
    static unsigned said;
    for (int k = 0; k < AT_TARGETS; k++) {
        uint64_t a = at[f][k].actor, r0 = a ? as_layer_rec(a, 1, 0) : 0, r1 = a ? as_layer_rec(a, 1, 1) : 0;
        if (!r0 || !r1) continue;
        const char *n1 = as_layer_name(r1);
        bool action = n1[0] && (!at_upper_loop(n1) || (AT_ON("GUARDSYNC") && at_attn_upper(n1))) && as_layer_name(r0)[0];
        float w, zero = 0, one = 1;
        memcpy(&w, (void *)(uintptr_t)(r0 + AS_REC_WEIGHT), 4);
        if (action && w != 0) {
            memcpy((void *)(uintptr_t)(r0 + AS_REC_WEIGHT), &zero, 4);
            if (!at[f][k].zeroed && said++ < 40) LOG("[coop] player %d: 1.1 %s shown (1.0's weight %.2f -> 0)\n", fig[f].pid, n1, w);
        }
        if (action) {
            at[f][k].zeroed = true;
        } else if (at[f][k].zeroed) {
            if (w == 0) memcpy((void *)(uintptr_t)(r0 + AS_REC_WEIGHT), &one, 4);
            at[f][k].zeroed = false;
        }
    }
}
static void at_set_frame(Cpu *c, uint64_t actor, int slot, int layer, float frame);  // (coop_horse.inc horse_set_frame)
static void at_horse_aim(Cpu *c, int f, const CoopAsTree *t) {
    at_drawsnap(c, f);  // (figure_animate's hook after its play loop: see DRAWSNAP above)
    unsigned v = t->horse_aim[0] | (unsigned)t->horse_aim[1] << 8;
    for (int k = 0; k < AT_TARGETS; k++) {
        uint64_t a = at[f][k].actor, r0 = a ? as_layer_rec(a, 0, 0) : 0, r1 = a ? as_layer_rec(a, 0, 1) : 0;
        if (!r0 || !r1) continue;
        bool aim = v && AT_ON("HORSEAIM") && at_starts(as_layer_name(r1), "AimHorseLower");
        float zero = 0, one = 1;
        if (aim) {
            if (!at[f][k].aim_set) memcpy(&at[f][k].w01, (void *)(uintptr_t)(r1 + AS_REC_WEIGHT), 4), at[f][k].aim_set = true;
            memcpy((void *)(uintptr_t)(r0 + AS_REC_WEIGHT), &zero, 4);
            memcpy((void *)(uintptr_t)(r1 + AS_REC_WEIGHT), &one, 4);
            at_set_frame(c, a, 0, 1, (v - 1) / 64.0f);
        } else if (at[f][k].aim_set) {
            memcpy((void *)(uintptr_t)(r0 + AS_REC_WEIGHT), &one, 4);
            memcpy((void *)(uintptr_t)(r1 + AS_REC_WEIGHT), &at[f][k].w01, 4);
            at[f][k].aim_set = false;
        }
    }
}
// The game's check before 1.1 takes 0.0's phase: the playing instance's own test
static bool at_layer_sync_ok(Cpu *c, uint64_t rec) {
    static int on = -1;
    if (on < 0) on = at_sw("PHASEGATE", &on) && LD32(G(A_AS_LAYER_SYNC_OK)) == 0xa9be7bfdu;
    if (!on) return true;
    uint64_t inst = rec ? LD64(rec + 0x18) : 0, res = rec ? LD64(rec) : 0;
    if (!in_window(inst) || !in_window(res) || !in_window(LD64(inst))) return false;
    uint64_t fn = LD64(LD64(inst) + 0xd8);
    if (fn < G(0x7000000000ull) || fn >= G(0x7003000000ull)) return false;
    Cpu saved = *c;
    c->x[0] = rec;
    guest_call(c, G(A_AS_LAYER_SYNC_OK));
    bool ok = (c->x[0] & 0xff) != 0;
    *c = saved;
    return ok;
}
// phase_lock's upper-body half, on the avatar itself
static void at_phase_upper(Cpu *c, uint64_t a) {
    const char *n00 = as_layer_name(as_layer_rec(a, 0, 0)), *n10 = as_layer_name(as_layer_rec(a, 1, 0));
    uint64_t r11 = as_layer_rec(a, 1, 1);
    const char *n11 = as_layer_name(r11);
    if (AT_ON("GUARDSYNC") && !strcmp(n00, "WaitAttention") && !strcmp(n11, "WaitAttentionUpper")) {
        if (n10[0]) as_sync_layer(c, a, a, 1, 1, 0, 1);  // (standing on guard: 1.0 and 0.0 follow 1.1)
        as_sync_layer(c, a, a, 0, 1, 0, 1);
    } else if (n00[0] && !strcmp(n00, n10)) {
        as_sync_layer(c, a, a, 1, 0, 0, 0);
    }
    if (n00[0] && n11[0] && at_upper_loop(n11) && at_layer_sync_ok(c, r11)) as_sync_layer(c, a, a, 1, 0, 1, 0);
}
// A puppet's layer under the figure's AS: true when its phase is not to be set this frame
static bool at_clip_match(Cpu *c, int f, int k, uint64_t a, uint64_t p, int s, int l, const char *na) {
    if (s > 1 || !AT_ON("CLIPMATCH")) return false;
    typeof(at[f][k].clip[s][l]) *m = &at[f][k].clip[s][l];
    if (m->back) {  // (the frame after CoopWait: the AS again, if the figure still plays it)
        const char *b = m->back;
        m->back = NULL;
        if (b == na && strcmp(as_layer_name(as_layer_rec(p, s, l)), na)) {
            play_as(c, p, na, s, l);
            m->check = 3;
            return true;
        }
    }
    if (!na[0] || strcmp(as_layer_name(as_layer_rec(p, s, l)), na)) return true;
    if (m->seen != na) m->seen = na, m->check = 4, m->replayed = 0;
    if (!m->check) return false;
    m->check--;
    uint64_t ta = as_layer_time(c, as_layer_rec(a, s, l)), tp = as_layer_time(c, as_layer_rec(p, s, l));
    if (!ta || !tp || m->replayed) return false;
    float fa[6], fp[6];
    memcpy(fa, (void *)(uintptr_t)ta, sizeof fa), memcpy(fp, (void *)(uintptr_t)tp, sizeof fp);
    if (!(fabsf(fa[5] - fp[5]) > 0.5f || fabsf(fa[3] - fp[3]) > 0.01f)) return false;
    static unsigned said;
    if (said++ < 40)
        LOG("[coop] player %d: puppet %s %d.%d %s plays a %.0f-frame clip, the figure %.0f: played again\n", fig[f].pid,
            fig[f].pup[k - 1].name, s, l, na, fp[5], fa[5]);
    m->replayed = 1, m->check = 0;
    play_as(c, p, "CoopWait", s, l);
    m->back = na;
    return true;
}
static void at_reset(void) { memset(at, 0, sizeof at); }
// (no world for a moment: the figures may live on) what we wrote into a still live actor's layers is put back
static void at_not_in_world(void) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    float one = 1;
    for (int f = 0; f < FIGURES; f++)
        for (int k = 0; k < AT_TARGETS && in_window(pinfo); k++) {
            uint64_t a = at[f][k].actor;
            Owned *o = k ? &fig[f].pup[k - 1].o : &fig[f].o;
            if (!a || o->actor != a || !owned_alive(o, pinfo)) continue;
            uint64_t r10 = as_layer_rec(a, 1, 0), r00 = as_layer_rec(a, 0, 0), r01 = as_layer_rec(a, 0, 1);
            if (at[f][k].zeroed && r10) memcpy((void *)(uintptr_t)(r10 + AS_REC_WEIGHT), &one, 4);
            if (at[f][k].aim_set && r00) memcpy((void *)(uintptr_t)(r00 + AS_REC_WEIGHT), &one, 4);
            if (at[f][k].aim_set && r01) memcpy((void *)(uintptr_t)(r01 + AS_REC_WEIGHT), &at[f][k].w01, 4);
        }
    at_reset();
}
