// Part of runtime/coop.c (included there, same translation unit; after coop_mounts.inc: it needs coop_arrows.inc's proj_*
// helpers and arrows[], coop_drops.inc's drops[], coop_avatar.inc's avx_*, coop_enemies.inc's enemies[], coop_switches.inc's
// cop_gate): friendly damage between the players, and the parts of the reference's pvp.inc that are not friendly fire.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/pvp.inc (player_hit_ex, pvp_melee, pvp_wind, pvp_areafx_ev, guard_fx, foe_melee_*),
// the sender halves of arrows.inc (arrow_hit_send) and drops.inc (drops_throw_hit) and their receivers (arrows_ev,
// drops_throw_ev). Not ported: the dev commands (`coop hit`, `pvptrace`, `hitwatch`, `push`, `guardfx`, `foeshot`), the wind's
// slide modes (SAVAGEWIND_COOP_WINDPUSH 1-3, WINDEXTRA: they moved Link by force; only the game's own DamageL reaction is
// used), the Dm_CoopBoom blast actor (not in this overlay), the elemental status of a friendly fire / ice / shock arrow
// (coop_elem.inc's celem_foe_hit is uncapped and could kill), everything the reference sends to the partner only (here every other player is a victim
// and an attacker), parry (the reference has no parry rule either: a guard toward the attacker blocks, nothing more).
//
// ---- 1. Friendly damage: SAVAGEWIND_COOP_PVP=1 turns it ON (off by default; the reference has it on). Off, none of it runs:
// each entry point returns after one cached bool. Players hurting players, never lethal (the hit stops one quarter heart
// short of 0, so a hurt friend lives), at most PVP_DMG_MAX (8 quarter hearts = 2 hearts) a hit, at most one hit per attacker
// every PVP_GAP_NS, no forced movement beyond the game's own hit reaction (DamageM / DamageL played by the game itself
// from the received-hit object). A shield held toward the attacker blocks (guard sparkles as in 3). Each victim decides in its
// OWN game from what its own game shows (the avatars are puppets of the other players), so up to 4 players work: every avatar
// is tested by every victim, and a hit that needs the attacker's game goes to that victim only (coop_net_send_event_to).
//   a. Melee (victim side, no packet): while another player's avatar plays a sword / spear / two-handed attack (the classified
//      animation, one hit per action instance `anim_seq`), the blade of its weapon puppet (the weapon bone's matrix times the
//      sent offset, as gear_frame places it, like coop_grass.inc) is swept from the last frame to this one and tested against
//      our Link's body (a capsule, PVP_BODY_R). Damage = the weapon's Attack Power from the overlay's coop_weapon_power.txt
//      (a class value without it: 5, spear 7, two-handed 10), spin / finish / landing / two-handed attacks knock down.
//   b. The Korok Leaf's wind (Weapon_Lsword_056, 150 ms after the swing starts): our Link inside the gust (8 m long, 2 m wide
//      at the Leaf and widening) is knocked down (the game's DamageL, 0 damage). SAVAGEWIND_COOP_PVP_WIND=0: off.
//   c. Remote bombs (also with friendly damage off: SAVAGEWIND_COOP_BLASTHIT=0 for not) (kind 2 of COOP_EV_AREAFX, sent by coop_runes.inc when a bomb of the sender's vanishes near us, relayed to
//      every player): inside the blast radius, up to 2 hearts by distance and a knock-down. The sender is checked to be near it.
//   d. Arrows (AREAFX kind 1): our own shot arrows (coop_arrows.inc's tracks, flying) are tested against every avatar; one
//      that passes through the body capsule or stops dead at it goes to that victim as an event with the bow's power from
//      coop_weapon_power.txt (5 without), the arrow's tracking is then ended (done: the other games' puppet arrow is stopped
//      by arrows_frame). Bomb arrows knock down (at least a heart). Needs SAVAGEWIND_COOP_ARROWFLY (on by default: that is
//      what makes arrows_frame track our arrows). SAVAGEWIND_COOP_ARROWS=0 turns it off too (that file's own switch).
//   e. Thrown weapons (AREAFX kind 3): a weapon of ours coop_drops.inc follows as thrown (d->ours, d->flying) is tested against
//      every avatar the same way (THROW_BODY_R: the blade reaches ahead of the grip), power from coop_weapon_power.txt.
// The victim side validates every event: the kind, the origin's id (< COOP_MAX_PLAYERS), the area and state of the origin
// (fresh, in our area), the impact within 3 m of our body (a blast: inside its radius, 0.5..8 m) and within a sane distance
// of where the origin is, our Link able to take a hit (alive, no event / cutscene / menu / load), damage capped.
//
// ---- 2. What is not friendly fire (their own switches; on by default like the reference):
//   - Enemy melee on us (SAVAGEWIND_COOP_FOE_MELEE=0: off): in the game that runs an enemy's AI the other player is a mere
//     avatar, so the copy of that enemy in OUR game (AI off, its animation copied) swings at our Link and, by the game's
//     rules, nothing happens: the copy's hits never reach the hearts. Here, while a following enemy copy within 8 m plays an
//     attack AS, the blade of the weapon it holds (the nearest Weapon_ actor to its hand bone) is swept like a player's, and
//     an unarmed enemy's hands (Weapon_R / Weapon_L bones) and body are swept; a fast-moving blade that touches our body is a
//     hit by the enemy's own Attack Power (coop_weapon_power.txt for its weapon, coop_enemy_power.txt for its own blows; 4
//     unknown). May take the last heart, as the game's would. One hit per swing; a hit the game itself gave us in the last
//     0.5 s counts as that swing's. SAVAGEWIND_COOP_FOE_MELEE_TRACE=1: the blade-body distance of every attack frame.
//   - Guard sparkles (SAVAGEWIND_COOP_GUARDFX=0: off): the game's "Hit_Guard" effect at our shield when our guard blocks a hit.
//     Used by 1 and by coop_arrows.inc / coop_shots.inc through pvp_guard_fx_req (the effect is made in the frame hook, after
//     the events: these files only ask, see the report).
// Already elsewhere (not repeated here): an enemy's arrow (AREAFX kind 4) and an enemy's shot (kind 5) hitting our avatar in the
// other game: coop_arrows.inc arrow_foe_hit_ev and coop_shots.inc shot_hit_ev (both partner-only, switches FOE_ARROWS and
// FOE_SHOTS); their elemental status: coop_elem.inc; the Leaf's gust on rafts: coop_gusts.inc; the other player's bombs shown
// and followed: coop_runes.inc. An explosion barrel set off by the world is no player's doing: not in the reference's pvp.inc
// and nothing here.
//
// Polling and guest calls only (no function wrap), the same in Native and Recompiled mode: the received-hit object of our
// player (*(player actor + 0x840): +0x40 reaction level, +0x44 damage, +0x48 power, +0x50, +0x54 kind, +0x5c source (7 with
// bit 6 of the u16 at +0x216: direction at +0xcc), +0x6c, +0x7c, +0x8c flags) is written by coop_arrows.inc's proj_hit_link
// (the game resets it next frame), the bone matrices come from bone_matrix, the guard effect from avx_event_h. Nothing is made
// or touched while a save loads, a menu is open, before the area has settled (cop_gate), nor after an area change (every
// track is dropped). 1.9.0 only (coop.c's code_matches); the guard sparkle's own function and strings are checked.

#define PVP_DMG_MAX 8                 // one friendly hit takes at most 2 hearts
#define PVP_GAP_NS 700000000ull       // at most one friendly hit per attacker in this time
#define PVP_BODY_R 0.45f              // our Link's body capsule radius (+ the blade's thickness)
#define PVP_BODY_LO PROJ_BODY_LO      // capsule axis from feet + LO to feet + HI
#define PVP_BODY_HI PROJ_BODY_HI
#define PVP_NEAR_M 10.0f              // other avatars farther than this are not tested for melee / wind
#define PVP_SWING_MAX_NS 3000000000ull
#define PVP_LEAF "Weapon_Lsword_056"
#define PVP_WIND_LEN 8.0f
#define PVP_WIND_RADIUS 2.0f
#define PVP_WIND_DELAY_NS 150000000ull
#define PVP_THROW_BODY_R 1.2f         // a thrown weapon: the blade reaches ahead of the grip (the reference's 2026-11-12 test)
#define PVP_THROW_MAX 6
#define PVP_FOE_MAX 6
#define PVP_FOE_GAP_NS 600000000ull
#define PVP_FOE_SPEED 3.0f            // m/s: the tip moves at least this fast (a swing, not a weapon held still against us)
#define PVP_FOE_DMG 4                 // without a known power: one heart
#define PVP_FOE_BODY_R 0.6f           // our body + the club's thickness + a little for the copy lagging the real enemy
#define PVP_FOE_NEAR_M 8.0f
#define PVP_FOE_SCAN_NS 500000000ull  // weapon searches: at most one per this, over all enemies
#define PVP_A_REACTION_MGR 0x7001e3f2b0ull
#define PVP_S_HIT_GUARD 0x7001663758ull  // ("Hit_Guard" in the game's own strings: checked before use)
#define PVP_A_XLINK_EVENT 0x700159f00cull

static bool pvp_on(void) {  // (OFF unless SAVAGEWIND_COOP_PVP=1, read once)
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_PVP");
        on = e && !strcmp(e, "1");
    }
    return on;
}
// The other players' bombs hit us as our own do (the user's wish, 2026-12-01), friendly damage on or not
static bool pvp_blast_on(void) { static int c = -1; return cop_on("SAVAGEWIND_COOP_BLASTHIT", &c); }
static bool pvp_sw(const char *env, int *cache) { return cop_on(env, cache); }  // (on unless =0, read once)
static bool pvp_foe_on(void) { static int c = -1; return pvp_sw("SAVAGEWIND_COOP_FOE_MELEE", &c); }
static bool pvp_guardfx_on(void) { static int c = -1; return pvp_sw("SAVAGEWIND_COOP_GUARDFX", &c); }
static bool pvp_wind_on(void) { static int c = -1; return pvp_on() && pvp_sw("SAVAGEWIND_COOP_PVP_WIND", &c); }

// ---- state (dropped on an area change / a load: cop_g.gen; zeroed by pvp_not_in_world / pvp_reset)
static struct PvpFig {
    uint8_t seq_cur, seq_done, wseq_seen, wseq_done;
    bool seq_set, done_set, wseq_set, wdone_set, have_prev;
    float base_prev[3], tip_prev[3];
    uint64_t start_ns, wstart_ns;
} pvp_fig[FIGURES];
static struct PvpArrow { uint64_t actor; uint32_t id; bool done; float prev[3], fly_dir[3]; uint64_t ns; } pvp_arr[ARROW_MAX];
static struct PvpThrow { uint64_t actor; uint32_t id; bool done; float prev[3], fly_dir[3]; uint64_t ns; } pvp_thr[PVP_THROW_MAX];
static struct PvpFoe {
    uint64_t enemy, weapon, wunit;
    uint32_t wid;
    char wname[32], as[32];
    bool have_prev, have_pts, said_unarmed;
    float base_prev[3], tip_prev[3], pt_prev[3][3];
    uint64_t prev_ns, hit_ns, scan_ns;
    int8_t has_bone[2];  // -1 unknown, 0 no such bone, 1 yes
} pvp_fm[PVP_FOE_MAX];
static struct { int life; uint64_t game_hit_ns, own_hit_ns; unsigned hits; } pvp_fg;
static uint64_t pvp_hit_ns[COOP_MAX_PLAYERS];
static struct { int n; float from[2][3]; } pvp_gfx;
static uint64_t pvp_fx_mem, pvp_scan_ns;
static uint32_t pvp_gen;
static unsigned pvp_said, pvp_hits;
#define PVP_LOG(...) do { if (pvp_said < 400) pvp_said++, LOG(__VA_ARGS__); } while (0)

static void pvp_forget(void) {
    memset(pvp_fig, 0, sizeof pvp_fig), memset(pvp_arr, 0, sizeof pvp_arr), memset(pvp_thr, 0, sizeof pvp_thr);
    memset(pvp_fm, 0, sizeof pvp_fm), memset(&pvp_fg, 0, sizeof pvp_fg);
    pvp_gfx.n = 0;
}
// (rt_coop_frame: no world: loading, or the title screen)
static void pvp_not_in_world(void) { pvp_forget(), pvp_gen = 0; }
// (coop_reset: the game rebooted, its guest memory is gone)
static void pvp_reset(void) { pvp_forget(), pvp_gen = 0, pvp_fx_mem = 0, memset(pvp_hit_ns, 0, sizeof pvp_hit_ns); }

// ---- tables
// A weapon's Attack Power (quarter hearts): the overlay's file, else a class value
static int pvp_power(const char *name) {
    int p = proj_weapon_power(name);
    if (p >= 0) return p;
    if (!strncmp(name, "Weapon_Lsword_", 14)) return 10;
    if (!strncmp(name, "Weapon_Spear_", 13)) return 7;
    return 5;
}
static float pvp_reach(const char *name) {  // blade length (m from the grip) by weapon class
    if (!strcmp(name, PVP_LEAF)) return 1.3f;
    if (!strncmp(name, "Weapon_Lsword_", 14)) return 1.5f;
    if (!strncmp(name, "Weapon_Spear_", 13)) return 1.9f;
    return 1.05f;
}
// The attacks whose blade can hit: the sword combo / dash / spin and the jump / fall attacks
static bool pvp_attack_anim(int a) {
    return coop_anim_is_cut(a) || a == COOP_ANIM_CUT_JUMP_ST || a == COOP_ANIM_CUT_JUMP_LOOP || a == COOP_ANIM_CUT_JUMP_LAND ||
           a == COOP_ANIM_CUT_FALL || a == COOP_ANIM_CUT_FALL_LAND;
}
static bool pvp_weapon_bone(int b) { return b == COOP_BONE_WEAPON_R || b == COOP_BONE_ARM_R; }  // (HOLDARM: Lsword_* on the forearm)
static const char *pvp_anim_str(int a) {  // (for the logs: the COOP_ANIM_* number)
    static char s[16];
    snprintf(s, sizeof s, "anim %d", a);
    return s;
}
static bool pvp_finite3(const float *p) {
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]) && fabsf(p[0]) < 100000.0f && fabsf(p[1]) < 100000.0f &&
           fabsf(p[2]) < 100000.0f;
}

// ---- our Link: can he take a hit, does he guard, the hit itself
static bool pvp_victim_ok(uint64_t pa, char as[64]) {
    as[0] = 0;
    if (!in_window(pa) || !in_window(pa + 0x2500) || load_on || framepace_in_event() || story_event_ptr()) return false;
    snprintf(as, 64, "%.63s", as_layer_name(as_layer_rec(pa, 0, 0)));
    if (!as[0] || !strncmp(as, "Dead", 4) || !strncmp(as, "Die", 3) || !strncmp(as, "Demo", 4)) return false;
    return (int)LD32(pa + PROJ_LIFE) > 0;
}
// A friendly hit on our Link (game thread, in the frame hook or the event dispatch): never lethal, at most PVP_DMG_MAX, at
// most one per attacker every PVP_GAP_NS. Returns the damage taken, -1: no received-hit object, -2: too soon after the last.
static int pvp_hit(uint64_t pa, int pid, int dmg, int level, int kind, int flags, const float dir[3]) {
    uint64_t now = plat_now_ns();
    if (pid < 0 || pid >= COOP_MAX_PLAYERS) return -2;
    if (pvp_hit_ns[pid] && now - pvp_hit_ns[pid] < PVP_GAP_NS) return -2;
    if (dmg > PVP_DMG_MAX) dmg = PVP_DMG_MAX;
    int life = (int)LD32(pa + PROJ_LIFE);
    if (dmg > life - 1) dmg = life - 1;  // (a friend's hit stops one quarter heart short of 0)
    if (dmg < 0) dmg = 0;
    int got = proj_hit_link(pa, dmg, level, kind, flags, dir);
    if (got >= 0) pvp_hit_ns[pid] = now, pvp_hits++;
    return got;
}

// ---- guard sparkles. Ghidra (the reference's): the game's hit reactions are drawn by the ReactionMgr (*(0x7001e3f2b0)); its
// hit-effect part (*(mgr+0xa0)) holds the actor (+0x38) whose effect user the "Hit_Guard" key is fired on, through the game's
// own XLink event call with a handle; the handle is {effect, generation} and good while *(effect + 0x20) == the generation.
// The effect is then placed: +0xc0..+0xef a 3x4 matrix, +0xb4 / +0xb8 / +0xbc the scale, +0x180 |= 8 (use that matrix).
// Here at our shield (or 0.5 m in front of our chest, toward `from`). The clank is the shield's own: no sound here.
static void pvp_guard_fx(Cpu *c, uint64_t pa, const float from[3]) {
    static unsigned said;
    static int code_ok = -1;
    if (!pvp_guardfx_on() || !in_window(pa) || !in_window(pa + 0x2500)) return;
    if (code_ok < 0) {
        code_ok = LD32(G(PVP_A_XLINK_EVENT)) == 0xb4000060u && !memcmp((const void *)(uintptr_t)G(PVP_S_HIT_GUARD), "Hit_Guard", 10);
        if (!code_ok) LOG("[coop] guard fx: 1.9.0's code or strings differ: off\n");
    }
    if (!code_ok || !pvp_finite3(from)) return;
    uint64_t mgr = LD64(G(PVP_A_REACTION_MGR)), part = in_window(mgr) ? LD64(mgr + 0xa0) : 0;
    uint64_t act = in_window(part) ? LD64(part + 0x38) : 0;
    if (!in_window(act) || !in_window(LD64(act + 0x568)) || !avx_user(act, AVX_ELINK)) {
        if (said++ < 5) LOG("[coop] guard fx: no hit-effect emitter (mgr %llx)\n", (unsigned long long)mgr);
        return;
    }
    if (!pvp_fx_mem) pvp_fx_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!pvp_fx_mem) return;
    memset((void *)(uintptr_t)pvp_fx_mem, 0, 0x40);
    if (!avx_event_h(c, act, "Hit_Guard", 0, pvp_fx_mem)) return;
    uint64_t ev = LD64(pvp_fx_mem);
    uint32_t id = LD32(pvp_fx_mem + 8);
    if (!in_window(ev) || !in_window(ev + 0x188) || LD32(ev + 0x20) != id) {
        if (said++ < 5) LOG("[coop] guard fx: Hit_Guard was not emitted\n");
        return;
    }
    const float *pm = (const float *)(uintptr_t)(pa + ACTOR_MTX);
    float at[3] = {pm[3], pm[7] + 1.0f, pm[11]}, dx = from[0] - at[0], dz = from[2] - at[2];
    float d = sqrtf(dx * dx + dz * dz);
    if (d > 0.01f) at[0] += dx / d * 0.5f, at[2] += dz / d * 0.5f;
    const Held *sh = &held[COOP_GEAR_SHIELD];
    if (held_alive(sh) && in_window(sh->actor + ACTOR_MTX + 0x30)) {
        const float *sm = (const float *)(uintptr_t)(sh->actor + ACTOR_MTX);
        float sp[3] = {sm[3], sm[7], sm[11]};
        if (pvp_finite3(sp) && proj_dist3(sp, at) < 1.5f) memcpy(at, sp, 12);
    }
    float m[12], one = 1.0f;
    memcpy(m, pm, 48);
    m[3] = at[0], m[7] = at[1], m[11] = at[2];
    memcpy((void *)(uintptr_t)(ev + 0xc0), m, 48);
    memcpy((void *)(uintptr_t)(ev + 0xb4), &one, 4), memcpy((void *)(uintptr_t)(ev + 0xb8), &one, 4);
    memcpy((void *)(uintptr_t)(ev + 0xbc), &one, 4);
    ST32(ev + 0x180, LD32(ev + 0x180) | 8);
    if (said++ < 40) LOG("[coop] guard fx: sparkles at %.2f %.2f %.2f\n", at[0], at[1], at[2]);
}
// Ask for the sparkles (from an event handler or a hit rule: no Cpu there): made in pvp_frame, the same game frame.
static void pvp_guard_fx_req(const float from[3]) {
    if (!pvp_guardfx_on() || pvp_gfx.n >= 2 || !pvp_finite3(from)) return;
    memcpy(pvp_gfx.from[pvp_gfx.n++], from, 12);
}

// ---- the other players' avatars as targets (sender side of arrows and thrown weapons)
struct PvpTarget { int f, pid; float lo[3], hi[3], mid[3]; };
static int pvp_targets(uint64_t pinfo, struct PvpTarget *t) {
    int n = 0;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || fig[f].pid >= COOP_MAX_PLAYERS || !fig[f].avatar || !fig[f].born || net_frames - fig[f].born < 6 ||
            !owned_alive(&fig[f].o, pinfo))
            continue;
        const float *m = (const float *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX);
        float p[3] = {m[3], m[7], m[11]};
        if (!pvp_finite3(p)) continue;
        struct PvpTarget *g = &t[n++];
        g->f = f, g->pid = fig[f].pid;
        g->lo[0] = g->hi[0] = g->mid[0] = p[0], g->lo[2] = g->hi[2] = g->mid[2] = p[2];
        g->lo[1] = p[1] + PVP_BODY_LO, g->hi[1] = p[1] + PVP_BODY_HI, g->mid[1] = p[1] + 1.0f;
    }
    return n;
}
static bool pvp_state(int f, uint32_t here, CoopState *rs) {  // (figure f's player: fresh, in our area and world)
    double age = 99;
    coop_net_view(fig[f].pid);
    bool ok = coop_net_get_remote(rs, &age);
    coop_net_view(-1);
    return ok && age < 0.5 && rs->area == here && (rs->flags & COOP_FLAG_IN_WORLD);
}

// ---- melee (victim side): the avatar's blade against our body
// The blade's matrix: the weapon puppet's (the bone's matrix times the sent offset, carried along by gear_frame) when it is
// up, else the avatar's own bone times the sent offset
static bool pvp_blade(Cpu *c, int f, const CoopGear *g, uint64_t pinfo, float m[12]) {
    Pup *wp = &fig[f].gear[COOP_GEAR_WEAPON];
    if (owned_alive(&wp->o, pinfo) && wp->frames >= 2) {
        memcpy(m, (const void *)(uintptr_t)(wp->o.actor + ACTOR_MTX), 48);
    } else {
        float bm[12];
        if (g->bone >= COOP_BONE_COUNT || !bone_matrix(c, fig[f].o.actor, bone_names[g->bone], bm)) return false;
        mtx_mul(bm, g->rel, m);
    }
    for (int k = 0; k < 12; k++)
        if (!isfinite(m[k]) || fabsf(m[k]) > 100000.0f) return false;
    return true;
}
static void pvp_melee(Cpu *c, int f, const CoopState *rs, uint64_t pa, uint64_t pinfo, const float me[3], uint64_t now) {
    struct PvpFig *x = &pvp_fig[f];
    const CoopGear *g = &rs->gear[COOP_GEAR_WEAPON];
    char name[32];
    snprintf(name, sizeof name, "%.31s", g->name);
    // (the Korok Leaf blows wind instead: pvp_wind)
    if (!pvp_attack_anim(rs->anim) || strncmp(name, "Weapon_", 7) || !pvp_weapon_bone(g->bone) || !strcmp(name, PVP_LEAF)) {
        x->have_prev = false;
        return;
    }
    if (x->done_set && rs->anim_seq == x->seq_done) return;  // (this swing already hit us)
    if (!x->seq_set || rs->anim_seq != x->seq_cur) x->seq_cur = rs->anim_seq, x->seq_set = true, x->start_ns = now, x->have_prev = false;
    if (now - x->start_ns > PVP_SWING_MAX_NS) { x->have_prev = false; return; }
    const float *am = (const float *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX);
    float apos[3] = {am[3], am[7], am[11]};
    if (!pvp_finite3(apos) || proj_dist3(apos, me) > 5.0f) { x->have_prev = false; return; }
    float m[12];
    if (!pvp_blade(c, f, g, pinfo, m)) { x->have_prev = false; return; }
    float reach = pvp_reach(name);  // (the blade runs along the weapon's y axis)
    float base[3] = {m[3], m[7], m[11]}, tip[3] = {m[3] + m[1] * reach, m[7] + m[5] * reach, m[11] + m[9] * reach};
    float lo[3] = {me[0], me[1] + PVP_BODY_LO, me[2]}, hi[3] = {me[0], me[1] + PVP_BODY_HI, me[2]};
    float best = 1e9f;
    for (int i = 1; i <= 4; i++) {  // (swept from the last frame's blade: a swing moves the tip ~0.3 m a frame)
        float t = x->have_prev ? i / 4.0f : 1.0f, bb[3], tt[3];
        for (int k = 0; k < 3; k++) {
            bb[k] = x->have_prev ? x->base_prev[k] + (base[k] - x->base_prev[k]) * t : base[k];
            tt[k] = x->have_prev ? x->tip_prev[k] + (tip[k] - x->tip_prev[k]) * t : tip[k];
        }
        float d = proj_seg_seg(bb, tt, lo, hi);
        if (d < best) best = d;
    }
    memcpy(x->base_prev, base, 12), memcpy(x->tip_prev, tip, 12), x->have_prev = true;
    static int trace = -1;  // SAVAGEWIND_COOP_PVP_TRACE=1 (dev): blade vs body, every attack frame
    if (trace < 0) trace = getenv("SAVAGEWIND_COOP_PVP_TRACE") && *getenv("SAVAGEWIND_COOP_PVP_TRACE") == '1';
    if (trace)
        PVP_LOG("[coop] pvp trace: player %d %s seq %u %.0f ms grip %.2f %.2f %.2f tip %.2f %.2f %.2f us %.2f %.2f %.2f blade-body %.2f m\n",
                fig[f].pid, pvp_anim_str(rs->anim), (unsigned)rs->anim_seq, (now - x->start_ns) / 1e6, base[0], base[1], base[2],
                tip[0], tip[1], tip[2], me[0], me[1], me[2], best);
    if (best > PVP_BODY_R) return;
    char as[64];
    if (!pvp_victim_ok(pa, as)) {
        static unsigned said;
        if (said++ < 20) LOG("[coop] pvp: a blade touches us but we can't be hit now (AS %s)\n", as);
        return;
    }
    x->seq_done = rs->anim_seq, x->done_set = true;
    if (proj_guarded(pa, apos)) {
        PVP_LOG("[coop] pvp: blocked player %d's %s with the shield (%s)\n", fig[f].pid, pvp_anim_str(rs->anim), as);
        pvp_guard_fx_req(apos);
        return;
    }
    int power = pvp_power(name);
    bool big = rs->anim == COOP_ANIM_CUT_SPIN || rs->anim == COOP_ANIM_CUT_FINISH || rs->anim == COOP_ANIM_CUT_JUMP_LAND ||
               rs->anim == COOP_ANIM_CUT_FALL_LAND || !strncmp(name, "Weapon_Lsword_", 14);
    int life = (int)LD32(pa + PROJ_LIFE);
    float away[3] = {me[0] - apos[0], 0, me[2] - apos[2]};
    int got = pvp_hit(pa, fig[f].pid, power, big ? 2 : 1, big ? 0x15 : 0x11, big ? 0x10 : 0x14, away);
    PVP_LOG("[coop] pvp: hit by player %d's %s (%s, power %d): %s -%d life (%d -> %d), %s reaction\n", fig[f].pid,
            pvp_anim_str(rs->anim), name, power, got < 0 ? "not applied" : "", got < 0 ? 0 : got, life, got < 0 ? life : life - got,
            big ? "large" : "medium");
}

// ---- the Korok Leaf's wind (victim side): no actor, so the other game cannot recreate it; when the avatar swings the Leaf
// and our Link stands in the gust (a cone 8 m long, 2 m wide at the Leaf and widening), he is knocked down (DamageL, 0 damage,
// pushed along the gust by the game's own reaction). Once per swing, whether it reaches us or not.
static bool ccol_raft_shared(const float me[3], const float other[3]);  // (coop_collide.inc)
static void pvp_wind(int f, const CoopState *rs, uint64_t pa, const float me[3], uint64_t now) {
    struct PvpFig *x = &pvp_fig[f];
    if (!pvp_wind_on() || !pvp_attack_anim(rs->anim) || strncmp(rs->gear[COOP_GEAR_WEAPON].name, PVP_LEAF, 18)) return;
    if (x->wdone_set && rs->anim_seq == x->wseq_done) return;
    if (!x->wseq_set || rs->anim_seq != x->wseq_seen) { x->wseq_seen = rs->anim_seq, x->wseq_set = true, x->wstart_ns = now; return; }
    if (now - x->wstart_ns < PVP_WIND_DELAY_NS) return;
    x->wseq_done = rs->anim_seq, x->wdone_set = true;
    const float *ap = fig[f].pos;
    float a = fig[f].yaw * 3.14159265f / 180, fw[2] = {sinf(a), cosf(a)};  // (yaw 0 = +z, write_mtx)
    float dx = me[0] - ap[0], dz = me[2] - ap[2], dy = me[1] - ap[1];
    float along = dx * fw[0] + dz * fw[1], side = fabsf(-dx * fw[1] + dz * fw[0]);
    bool in = isfinite(along) && isfinite(side) && along > -0.3f && along < PVP_WIND_LEN &&
              side < PVP_WIND_RADIUS + along * 0.15f && fabsf(dy) < 3.0f;
    PVP_LOG("[coop] pvp: player %d swings the Korok Leaf; we are %.1f m in front, %.1f m to the side: %s\n", fig[f].pid, along, side,
            in ? "blown" : "not reached");
    char as[64];
    if (in && ccol_raft_shared(me, ap)) {  // (RAFTCALM, coop_collide.inc: both on one raft, the gust goes into the sail)
        PVP_LOG("[coop] pvp: we ride the same raft: the gust goes into the sail, not knocked down (RAFTCALM)\n");
        return;
    }
    if (!in || !pvp_victim_ok(pa, as)) return;
    float dir[3] = {fw[0], 0, fw[1]};
    int got = pvp_hit(pa, fig[f].pid, 0, 2, 0x15, 0x10, dir);
    PVP_LOG("[coop] pvp: thrown by the gust: knocked down (DamageL, 0 damage)%s\n", got < 0 ? " - not applied" : "");
}

// ---- our arrows and thrown weapons against the other avatars (sender side): AREAFX kinds 1 and 3 to that victim only
static bool pvp_send_hit(int pid, CoopAreaFx *e) {
    return coop_areafx_ok(e) && coop_net_send_event_to(pid, COOP_EV_AREAFX, e, sizeof *e);
}
static void pvp_horizontal(const float p[3], const float prev[3], float dir[3]) {
    dir[0] = p[0] - prev[0], dir[1] = 0, dir[2] = p[2] - prev[2];
    float l = sqrtf(dir[0] * dir[0] + dir[2] * dir[2]);
    if (l > 1e-4f) dir[0] /= l, dir[2] /= l;
    else dir[0] = 0, dir[2] = 1;
}
static void pvp_arrows(const struct PvpTarget *tg, int nt, uint64_t now) {
    for (int i = 0; i < ARROW_MAX; i++) {
        struct ArrowTrack *r = &arrows[i];
        struct PvpArrow *s = &pvp_arr[i];
        if (!nt || !r->actor || r->foe || !r->flew || !arrow_alive(r) || !in_window(r->actor + ACTOR_MTX + 0x30)) {
            memset(s, 0, sizeof *s);
            continue;
        }
        const float *m = (const float *)(uintptr_t)(r->actor + ACTOR_MTX);
        float p[3] = {m[3], m[7], m[11]};
        if (!pvp_finite3(p)) continue;
        if (s->actor != r->actor || s->id != r->id) {  // (first sight of this flight: the next frame has a path)
            memset(s, 0, sizeof *s);
            s->actor = r->actor, s->id = r->id, s->ns = now;
            memcpy(s->prev, p, 12);
            continue;
        }
        if (s->done || now <= s->ns) continue;
        double dt = (now - s->ns) / 1e9;
        float prev[3];
        memcpy(prev, s->prev, 12);
        memcpy(s->prev, p, 12), s->ns = now;
        if (dt < 0.001 || dt >= 0.25) continue;  // (the same game frame twice / a pause)
        float v = (float)(proj_dist3(p, prev) / dt);
        // The origin is ~1.2 m behind the tip: the path is tested up to where the tip was, the way it flew last
        float tip[3] = {p[0] + r->dir3[0] * ARROW_LEN, p[1] + r->dir3[1] * ARROW_LEN, p[2] + r->dir3[2] * ARROW_LEN};
        float dir[3];
        pvp_horizontal(p, prev, dir);
        for (int k = 0; k < nt; k++) {
            const struct PvpTarget *t = &tg[k];
            // (the way it flew AT the avatar: the frame of the hit may already be a bounce)
            float to[3] = {t->mid[0] - prev[0], 0, t->mid[2] - prev[2]}, tl = sqrtf(to[0] * to[0] + to[2] * to[2]);
            if (v > ARROW_FLY_MPS && tl > 1e-3f && (dir[0] * to[0] + dir[2] * to[2]) / tl > 0.3f) memcpy(s->fly_dir, dir, 12);
            float dist = proj_seg_seg(prev, tip, t->lo, t->hi);
            float hx = p[0] - t->mid[0], hz = p[2] - t->mid[2], axis = sqrtf(hx * hx + hz * hz), up = p[1] - (t->lo[1] - PVP_BODY_LO);
            const char *how = NULL;
            if (v > 1.0f && dist < ARROW_BODY_R) how = "through the body";
            else if (r->top_v > 2 * ARROW_FLY_MPS && v < 3.0f && axis < ARROW_STOP_R && up > 0.3f && up < 2.1f) how = "stopped at the body";
            if (!how) continue;
            float d3[3] = {dir[0], 0, dir[2]};
            if (s->fly_dir[0] || s->fly_dir[2]) d3[0] = s->fly_dir[0], d3[2] = s->fly_dir[2];
            int pw = proj_weapon_power(r->bow);
            if (pw < 0) pw = 5;
            if (pw > 400) pw = 400;
            CoopAreaFx e = {COOP_AREAFX_ARROW, r->type, (int16_t)pw, {p[0], p[1], p[2]}, {d3[0], 0, d3[2]}, 0};
            bool ok = r->type < COOP_ARROW_TYPES && pvp_send_hit(t->pid, &e);
            s->done = true;
            r->done = true;  // (arrows_frame ends its tracking and stops the other games' puppet arrow)
            PVP_LOG("[coop] pvp: our %s hit player %d (%s, %.2f m from the body axis, %.1f m/s, power %d): %s\n",
                    r->type < COOP_ARROW_TYPES ? arrow_names[r->type] : "arrow", t->pid, how, dist, v, pw, ok ? "told them" : "NOT sent");
            break;
        }
    }
}
static void pvp_throws(const struct PvpTarget *tg, int nt, uint64_t now) {
    bool live[PVP_THROW_MAX] = {0};
    for (int i = 0; i < DROP_MAX; i++) {
        struct Drop *d = &drops[i];
        if (!nt || !d->actor || !d->ours || !d->flying || strncmp(d->name, "Weapon_", 7) || !drop_alive(d) ||
            !in_window(d->actor + ACTOR_MTX + 0x30))
            continue;
        int si = -1, free_i = -1;
        for (int k = 0; k < PVP_THROW_MAX; k++) {
            if (pvp_thr[k].actor == d->actor && pvp_thr[k].id == d->pid) si = k;
            else if (free_i < 0 && !pvp_thr[k].actor) free_i = k;
        }
        float p[3];
        drop_read_pos(d->actor, p);
        if (!pvp_finite3(p)) continue;
        if (si < 0) {  // (first sight of this flight)
            if (free_i < 0) continue;
            struct PvpThrow *n = &pvp_thr[free_i];
            memset(n, 0, sizeof *n);
            n->actor = d->actor, n->id = d->pid, n->ns = now;
            memcpy(n->prev, p, 12);
            live[free_i] = true;
            continue;
        }
        struct PvpThrow *s = &pvp_thr[si];
        live[si] = true;
        if (s->done || now <= s->ns) continue;
        double dt = (now - s->ns) / 1e9;
        float prev[3];
        memcpy(prev, s->prev, 12);
        memcpy(s->prev, p, 12), s->ns = now;
        if (dt < 0.001 || dt >= 0.25) continue;
        float v = (float)(proj_dist3(p, prev) / dt);
        if (v < 1.5f) continue;
        float dir[3];
        pvp_horizontal(p, prev, dir);
        for (int k = 0; k < nt; k++) {
            const struct PvpTarget *t = &tg[k];
            float to[3] = {t->mid[0] - prev[0], 0, t->mid[2] - prev[2]}, tl = sqrtf(to[0] * to[0] + to[2] * to[2]);
            if (tl > 1e-3f && (dir[0] * to[0] + dir[2] * to[2]) / tl > 0.3f) memcpy(s->fly_dir, dir, 12);
            float dist = proj_seg_seg(prev, p, t->lo, t->hi);
            if (dist > PVP_THROW_BODY_R) continue;
            float d3[3] = {dir[0], 0, dir[2]};
            if (s->fly_dir[0] || s->fly_dir[2]) d3[0] = s->fly_dir[0], d3[2] = s->fly_dir[2];
            int pw = pvp_power(d->name);
            if (pw > 400) pw = 400;
            CoopAreaFx e = {COOP_AREAFX_THROW, 0, (int16_t)pw, {p[0], p[1], p[2]}, {d3[0], 0, d3[2]}, 0};
            bool ok = pvp_send_hit(t->pid, &e);
            s->done = true;
            PVP_LOG("[coop] pvp: our thrown %s hit player %d (%.2f m from the body axis, %.1f m/s, power %d): %s\n", d->name, t->pid,
                    dist, v, pw, ok ? "told them" : "NOT sent");
            break;
        }
    }
    for (int k = 0; k < PVP_THROW_MAX; k++)
        if (!live[k] && pvp_thr[k].actor) memset(&pvp_thr[k], 0, sizeof pvp_thr[k]);  // (landed, picked up or gone)
}

// (coop_arrows.inc) another player's bomb arrow blew up at pos in our game: our Link inside the radius is knocked down
static void pvp_blast_near(int origin, const float pos[3], float radius, int damage) {
    uint32_t here;
    uint64_t now = plat_now_ns();
    if (!pvp_blast_on() || !cop_gate(now, &here) || load_on || origin < 0 || origin >= COOP_MAX_PLAYERS || !pvp_finite3(pos)) return;
    uint64_t pinfo = proj_pinfo(), pa = pinfo ? LD64(pinfo + PINFO_PLAYER) : 0;
    if (!in_window(pa)) return;
    float me[3], body[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    body[0] = me[0], body[1] = me[1] + 0.9f, body[2] = me[2];
    float d = proj_dist3(body, pos);
    char as[64];
    if (d >= radius || !pvp_victim_ok(pa, as)) return;
    float dir[3] = {me[0] - pos[0], 0, me[2] - pos[2]};
    if (dir[0] * dir[0] + dir[2] * dir[2] < 0.01f) dir[0] = 0, dir[2] = 1;
    int got = pvp_hit(pa, origin, (int)(damage * (1.0f - 0.5f * d / radius) + 0.5f), 2, 0x15, 0x10, dir);
    PVP_LOG("[coop] pvp: player %d's bomb arrow blew up %.1f m from us: -%d life\n", origin, d, got < 0 ? 0 : got);
}

// ---- what another game's player did to us (the receiver; game thread, from share_frame's event loop). AREAFX kinds 1 (arrow),
// 2 (a bomb's blast) and 3 (a thrown weapon); kinds 4 and 5 (an enemy's arrow / shot) are coop_arrows.inc's / coop_shots.inc's.
static void pvp_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type != COOP_EV_AREAFX || len != (int)sizeof(CoopAreaFx)) return;
    CoopAreaFx e;
    memcpy(&e, data, sizeof e);
    if (!coop_areafx_ok(&e)) return;
    if (!pvp_on() && !(e.kind == COOP_AREAFX_BOMB && pvp_blast_on())) return;  // (friendly damage off: only a bomb's blast)
    if (e.kind != COOP_AREAFX_ARROW && e.kind != COOP_AREAFX_BOMB && e.kind != COOP_AREAFX_THROW) return;
    if (origin < 0 || origin >= COOP_MAX_PLAYERS) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here) || load_on) return;
    uint64_t pinfo = proj_pinfo(), pa = pinfo ? LD64(pinfo + PINFO_PLAYER) : 0;
    if (!in_window(pa)) return;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    if (!pvp_finite3(me)) return;
    // the origin must be a player in our area whose state is fresh, and the impact somewhere it could have reached
    CoopState rs;
    double age = 99;
    coop_net_view(origin);
    bool have = coop_net_get_remote(&rs, &age);
    coop_net_view(-1);
    if (!have || age > 2.0 || rs.area != here || !(rs.flags & COOP_FLAG_IN_WORLD) || !pvp_finite3(rs.pos)) return;
    bool arrow = e.kind == COOP_AREAFX_ARROW, blast = e.kind == COOP_AREAFX_BOMB;
    float reach = arrow ? 400.0f : blast ? 80.0f : 60.0f, body[3] = {me[0], me[1] + 0.9f, me[2]}, d = proj_dist3(body, e.pos);
    const char *what = arrow ? (e.flags < COOP_ARROW_TYPES ? arrow_names[e.flags] : "arrow") : blast ? "bomb" : "thrown weapon";
    if (proj_dist3(rs.pos, e.pos) > reach || (blast && (e.radius < 0.5f || e.radius > 8.0f))) return;
    // (where it met the avatar there vs. where we are here: a few tenths of a second of lag apart)
    bool near = blast ? d < e.radius : d < 3.0f;
    char as[64];
    bool ok = near && pvp_victim_ok(pa, as);
    PVP_LOG("[coop] pvp: player %d's %s %s %.1f m from us: %s\n", origin, what, blast ? "blew up" : "hit us there", d,
            ok ? "caught" : !near ? "out of reach" : "can't be hit now");
    if (!ok) return;
    float dir[3] = {e.dir[0], 0, e.dir[2]};
    if (blast) {
        dir[0] = me[0] - e.pos[0], dir[2] = me[2] - e.pos[2];
        if (dir[0] * dir[0] + dir[2] * dir[2] < 0.01f) dir[0] = 0, dir[2] = 1;
    } else {
        float from[3] = {e.pos[0] - e.dir[0] * 2, e.pos[1], e.pos[2] - e.dir[2] * 2};
        if (proj_guarded(pa, from)) {
            PVP_LOG("[coop] pvp: blocked player %d's %s with the shield (%s)\n", origin, what, as);
            pvp_guard_fx_req(from);
            return;
        }
    }
    int life = (int)LD32(pa + PROJ_LIFE), dmg = e.damage, level = 1;
    if (blast) {
        dmg = (int)(e.damage * (1.0f - 0.5f * d / e.radius) + 0.5f);  // (up to 2 hearts by distance)
        level = 2;
    } else if (arrow && e.flags == COOP_ARROW_BOMB) {
        if (dmg < 4) dmg = 4;  // (the blast: at least a heart)
        level = 2;
    }
    int got = pvp_hit(pa, origin, dmg, level, level == 2 ? 0x15 : 0x11, level == 2 ? 0x10 : 0x14, dir);
    PVP_LOG("[coop] pvp: %s: %s -%d life (%d -> %d), %s\n", what, got < 0 ? "not applied" : "", got < 0 ? 0 : got, life,
            got < 0 ? life : life - got, level == 2 ? "knocked down" : "medium reaction");
}

// ---- enemy melee on us (not friendly fire: SAVAGEWIND_COOP_FOE_MELEE). See the header. Victim side, no packet.
static bool pvp_foe_weapon_name(const char *n) {
    return !strncmp(n, "Weapon_", 7) && strncmp(n, "Weapon_Bow_", 11) && strncmp(n, "Weapon_Shield_", 14) && strnlen(n, 32) < 32;
}
struct PvpWSearch { const float *hand; float best; uint64_t a; char name[32]; };
static void pvp_foe_weapon_seen(uint64_t a, uint64_t u, const char *nm, void *vc) {
    (void)u;
    struct PvpWSearch *s = vc;
    if (!pvp_foe_weapon_name(nm) || a == held[COOP_GEAR_WEAPON].actor) return;  // (our own sword is not theirs)
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    float p[3] = {m[3], m[7], m[11]};
    if (!pvp_finite3(p)) return;
    float d = proj_dist3(p, s->hand);
    if (d < s->best) s->best = d, s->a = a, snprintf(s->name, sizeof s->name, "%s", nm);
}
static float pvp_foe_body_r(const char *n) {
    if (strstr(n, "Chuchu")) return strstr(n, "Senior") ? 1.1f : strstr(n, "Middle") ? 0.7f : 0.35f;
    if (strstr(n, "Keese")) return 0.3f;
    if (strstr(n, "Moblin") || strstr(n, "Lynel") || strstr(n, "Giant") || strstr(n, "Golem")) return 0.9f;
    return 0.45f;
}
// One enemy copy's hit landed on our body: blocked, skipped or taken (an enemy's hit may take the last heart)
static void pvp_foe_apply(uint64_t pa, const struct Enemy *e, struct PvpFoe *f, const char *as, const float ep[3], const float me[3],
                          int life, uint64_t now, int power, const char *what, float speed) {
    f->hit_ns = now;
    if (now - pvp_fg.game_hit_ns < 500000000ull) {
        PVP_LOG("[coop] foe melee: %s %s touched us, but the game already hurt us (no second hit)\n", e->name, as);
        return;
    }
    if (proj_guarded(pa, ep)) {
        PVP_LOG("[coop] foe melee: blocked %s's %s with the shield\n", e->name, as);
        pvp_guard_fx_req(ep);
        return;
    }
    bool big = strstr(as, "Jump") || strstr(as, "Charge") || strstr(as, "Strong") || strstr(as, "Spin");
    float away[3] = {me[0] - ep[0], 0, me[2] - ep[2]};
    int got = proj_hit_link(pa, power, big ? 2 : 1, big ? 0x15 : 0x11, big ? 0x10 : 0x14, away);
    pvp_fg.own_hit_ns = now, pvp_fg.hits++;
    PVP_LOG("[coop] foe melee: hit by %s %u's %s (%s, power %d, %.2f m/s): -%d life (%d -> %d)\n", e->name, e->hash, as, what, power,
            speed, got < 0 ? 0 : got, life, got < 0 ? life : life - got);
}
// Unarmed: its hands (Weapon_R / Weapon_L bones: punches, slaps) and its body (lunges, Chuchu jumps, Keese dives) are what
// hits, each swept from the last frame to this one at PVP_FOE_SPEED or more during an attack AS
static void pvp_foe_unarmed(Cpu *c, uint64_t pa, const struct Enemy *e, struct PvpFoe *f, const char *as, const float ep[3],
                            const float me[3], int life, uint64_t now) {
    static const char *const bone[2] = {"Weapon_R", "Weapon_L"};
    float pt[3][3], r[3] = {0.55f, 0.55f, pvp_foe_body_r(e->name) + 0.45f};
    bool ok[3] = {false, false, true};
    for (int b = 0; b < 2; b++) {
        if (!f->has_bone[b]) continue;
        float m[12];
        ok[b] = bone_matrix(c, e->actor, bone[b], m);
        if (f->has_bone[b] < 0) f->has_bone[b] = ok[b] ? 1 : 0;
        if (ok[b]) pt[b][0] = m[3], pt[b][1] = m[7], pt[b][2] = m[11];
    }
    float lift = pvp_foe_body_r(e->name);  // (the body's centre: its size above its feet)
    pt[2][0] = ep[0], pt[2][1] = ep[1] + lift, pt[2][2] = ep[2];
    if (!f->said_unarmed) {
        f->said_unarmed = true;
        PVP_LOG("[coop] foe melee: %s %u has no weapon: its hands (%s%s) and body hit (power %d)\n", e->name, e->hash,
                f->has_bone[0] ? "R" : "-", f->has_bone[1] ? "L" : "-", proj_enemy_power(e->name));
    }
    bool prev = f->have_pts;
    float dt = prev && now > f->prev_ns ? (float)((now - f->prev_ns) / 1e9) : 0;
    float lo[3] = {me[0], me[1] + PVP_BODY_LO, me[2]}, hi[3] = {me[0], me[1] + PVP_BODY_HI, me[2]};
    int hit = -1;
    float hit_speed = 0;
    for (int i = 0; i < 3 && prev; i++) {
        if (!ok[i] || !pvp_finite3(pt[i])) continue;
        float speed = dt > 0 ? proj_dist3(pt[i], f->pt_prev[i]) / dt : 0;
        if (speed < PVP_FOE_SPEED || speed > 60.0f) continue;  // (> 60 m/s: a jump of the copy, not a blow)
        if (proj_seg_seg(f->pt_prev[i], pt[i], lo, hi) <= r[i]) { hit = i, hit_speed = speed; break; }
    }
    memcpy(f->pt_prev, pt, sizeof pt), f->have_pts = true, f->prev_ns = now;
    if (hit < 0 || (f->hit_ns && now - f->hit_ns < PVP_FOE_GAP_NS)) return;
    int power = proj_enemy_power(e->name);
    if (power == 0) return;  // (listed with no attack power, e.g. Octoroks: only their rocks hurt)
    pvp_foe_apply(pa, e, f, as, ep, me, life, now, power > 0 ? power : PVP_FOE_DMG,
                  hit == 2 ? "its body" : hit == 0 ? "its right hand" : "its left hand", hit_speed);
}
static void pvp_foe_frame(Cpu *c, uint64_t pa, const float me[3], uint64_t now) {
    char as0[64];
    if (!pvp_victim_ok(pa, as0)) {
        for (int i = 0; i < PVP_FOE_MAX; i++) pvp_fm[i].have_prev = pvp_fm[i].have_pts = false;
        pvp_fg.life = in_window(pa) ? (int)LD32(pa + PROJ_LIFE) : 0;
        return;
    }
    int life = (int)LD32(pa + PROJ_LIFE);
    if (pvp_fg.life && life < pvp_fg.life && now - pvp_fg.own_hit_ns > 300000000ull)
        pvp_fg.game_hit_ns = now;  // (the game hurt us itself: e.g. the copy's own weapon did land)
    pvp_fg.life = life;
    static int trace = -1;  // SAVAGEWIND_COOP_FOE_MELEE_TRACE=1 (dev): blade vs body, every attack frame
    if (trace < 0) trace = getenv("SAVAGEWIND_COOP_FOE_MELEE_TRACE") && *getenv("SAVAGEWIND_COOP_FOE_MELEE_TRACE") == '1';
    bool used[PVP_FOE_MAX] = {0};
    for (int k = 0; k < enemy_count; k++) {
        struct Enemy *e = &enemies[k];
        if (!e->following || !e->actor || !enemy_alive(e) || e->last <= 0 || !in_window(e->actor + ACTOR_MTX + 0x30) ||
            !in_window(e->actor + ACTOR_AS + 8))
            continue;
        const float *em = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
        float ep[3] = {em[3], em[7], em[11]};
        if (!pvp_finite3(ep) || proj_dist3(ep, me) > PVP_FOE_NEAR_M) continue;
        char as[32];
        snprintf(as, sizeof as, "%.31s", as_layer_name(as_layer_rec(e->actor, 0, 0)));
        int s = -1, free_s = -1;
        for (int i = 0; i < PVP_FOE_MAX; i++) {
            if (pvp_fm[i].enemy == e->actor) s = i;
            else if (free_s < 0 && !used[i] && (!pvp_fm[i].enemy || now - pvp_fm[i].prev_ns > 2000000000ull)) free_s = i;
        }
        if (s < 0) {
            if (free_s < 0) continue;
            s = free_s;
            memset(&pvp_fm[s], 0, sizeof pvp_fm[s]);
            pvp_fm[s].enemy = e->actor;
            pvp_fm[s].has_bone[0] = pvp_fm[s].has_bone[1] = -1;
        }
        struct PvpFoe *f = &pvp_fm[s];
        used[s] = true;
        if (strcmp(as, f->as)) snprintf(f->as, sizeof f->as, "%s", as), f->hit_ns = 0, f->have_prev = false, f->have_pts = false;
        if (!strstr(as, "Attack")) { f->have_prev = false, f->have_pts = false, f->prev_ns = now; continue; }
        // its weapon: kept while it lives, looked for again (one search every PVP_FOE_SCAN_NS over all enemies) when lost
        bool walive = f->weapon && cop_alive(f->weapon, f->wunit, f->wid) && in_window(f->weapon + ACTOR_MTX + 0x30);
        if (!walive && now - f->scan_ns > PVP_FOE_SCAN_NS && now - pvp_scan_ns > PVP_FOE_SCAN_NS) {
            f->scan_ns = pvp_scan_ns = now, f->weapon = 0;
            float hb[12], hand[3] = {ep[0], ep[1] + 1.0f, ep[2]};
            if (bone_matrix(c, e->actor, "Weapon_R", hb)) hand[0] = hb[3], hand[1] = hb[7], hand[2] = hb[11];
            struct PvpWSearch ws = {.hand = hand, .best = 0.4f};  // (held: 0.00 m from the bone; one lying near: not its)
            proj_ring(pa, pvp_foe_weapon_seen, &ws);
            if (ws.a) {
                f->weapon = ws.a, f->wunit = LD64(f->weapon + PROC_UNIT), f->wid = LD32(f->weapon + PROC_ID);
                snprintf(f->wname, sizeof f->wname, "%s", ws.name);
                PVP_LOG("[coop] foe melee: %s %u holds %s (%.2f m from its hand)\n", e->name, e->hash, f->wname, ws.best);
            }
            walive = f->weapon != 0;
        }
        if (!walive) {  // (none found: unarmed, or it was knocked out of its hand)
            f->have_prev = false;
            if (f->weapon == 0 && f->scan_ns) pvp_foe_unarmed(c, pa, e, f, as, ep, me, life, now);
            continue;
        }
        f->have_pts = false;
        const float *m = (const float *)(uintptr_t)(f->weapon + ACTOR_MTX);
        float reach = pvp_reach(f->wname);
        float base[3] = {m[3], m[7], m[11]}, tip[3] = {m[3] + m[1] * reach, m[7] + m[5] * reach, m[11] + m[9] * reach};
        if (!pvp_finite3(base) || !pvp_finite3(tip)) { f->have_prev = false; continue; }
        float speed = 0;
        if (f->have_prev && now > f->prev_ns) speed = proj_dist3(tip, f->tip_prev) / (float)((now - f->prev_ns) / 1e9);
        float lo[3] = {me[0], me[1] + PVP_BODY_LO, me[2]}, hi[3] = {me[0], me[1] + PVP_BODY_HI, me[2]};
        // (the reference traced two games on one PC at ~12-20 fps: the blade turns up to ~180 degrees between frames, and a
        // straight line between the old and the new tip cut the arc short and missed. So the blade's direction is turned from
        // the old one to the new one around the moving grip (normalized blend), 8 steps.)
        float best = 1e9f, dn[3] = {m[1], m[5], m[9]}, dp[3] = {0, 0, 0};
        if (f->have_prev)
            for (int q = 0; q < 3; q++) dp[q] = (f->tip_prev[q] - f->base_prev[q]) / reach;
        for (int i = 1; i <= 8; i++) {
            float t = f->have_prev ? i / 8.0f : 1.0f, bb[3], dd[3], tt[3];
            for (int q = 0; q < 3; q++) {
                bb[q] = f->have_prev ? f->base_prev[q] + (base[q] - f->base_prev[q]) * t : base[q];
                dd[q] = f->have_prev ? dp[q] + (dn[q] - dp[q]) * t : dn[q];
            }
            float len = sqrtf(dd[0] * dd[0] + dd[1] * dd[1] + dd[2] * dd[2]);
            if (len < 0.2f) len = 0.2f;  // (a blade turned right round: the blend passes near the grip)
            for (int q = 0; q < 3; q++) tt[q] = bb[q] + dd[q] / len * reach;
            float d = proj_seg_seg(bb, tt, lo, hi);
            if (d < best) best = d;
        }
        bool prev = f->have_prev;
        if (trace)
            PVP_LOG("[coop] foe melee trace: %s enemy %.2f m from us, grip %.2f m, swept blade-body %.2f m, tip %.1f m/s\n", as,
                    proj_dist3(ep, me), proj_dist3(base, me), best, speed);
        memcpy(f->base_prev, base, 12), memcpy(f->tip_prev, tip, 12), f->have_prev = true, f->prev_ns = now;
        if (!prev || best > PVP_FOE_BODY_R || speed < PVP_FOE_SPEED) continue;
        if (f->hit_ns && now - f->hit_ns < PVP_FOE_GAP_NS) continue;  // (this swing already hit us)
        int power = pvp_power(f->wname);
        pvp_foe_apply(pa, e, f, as, ep, me, life, now, power > 0 ? power : PVP_FOE_DMG, f->wname, speed);
    }
}

// ---- every frame (net_frame, after the figures, drops_frame and arrows_frame / shots_frame): `me` is our position
static void pvp_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    bool pvp = pvp_on(), foe = pvp_foe_on();
    if (!pvp && !foe && !pvp_gfx.n) return;  // (off: one cached bool each)
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != pvp_gen) pvp_gen = cop_g.gen, pvp_forget();  // (a load / an area change: every track is stale)
    if (!ok || load_on || framepace_in_menu()) { pvp_gfx.n = 0; return; }
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa)) { pvp_gfx.n = 0; return; }
    for (int i = 0; i < pvp_gfx.n; i++) pvp_guard_fx(c, pa, pvp_gfx.from[i]);  // (asked for by the hit rules / events this frame)
    pvp_gfx.n = 0;
    if (foe) pvp_foe_frame(c, pa, me, now);
    if (!pvp) return;
    struct PvpTarget tg[FIGURES];
    int nt = pvp_targets(pinfo, tg);
    pvp_arrows(tg, nt, now);
    pvp_throws(tg, nt, now);
    for (int f = 0; f < FIGURES; f++) {
        bool near = false;
        for (int k = 0; k < nt; k++) near |= tg[k].f == f;
        if (!near || proj_dist3(fig[f].pos, me) > PVP_NEAR_M) {
            pvp_fig[f].have_prev = false;
            continue;
        }
        CoopState rs;
        if (!pvp_state(f, here, &rs)) { pvp_fig[f].have_prev = false; continue; }
        pvp_melee(c, f, &rs, pa, pinfo, me, now);
        pvp_wind(f, &rs, pa, me, now);
    }
}
