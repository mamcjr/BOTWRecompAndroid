// Part of runtime/coop.c (included there, same translation unit): arrows seen flying, and enemy arrows hurting the other
// player's Link. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and
// the Savage Wind Recomp contributors): runtime/coop/arrows.inc (arrows_scan, arrows_frame, arrow_fly_*, arrow_hit_send,
// arrows_ev). Elsewhere: the friendly-fire half (our arrow hurting another player: coop_pvp.inc, AREAFX kind 1, which tracks
// our arrows with this file's arrows[]), the guard sparkles (coop_pvp.inc: pvp_guard_fx_req), the elemental status of an enemy's
// fire / ice / shock arrow (coop_elem.inc: celem_foe_hit; a friendly one has none), the arrow on the string shown as a carried prop
// (arrows_publish / arrow_string_frame here, SAVAGEWIND_COOP_ARROWSHOW=0 off). Not ported: `coop arrowtrace` (a dev probe).
//
// Order of the include: before coop_shots.inc, which uses the proj_* helpers defined here (shared by both files).
//
// 1. Arrows in flight (COOP_EV_ARROW_FLY). Our shot arrow is an actor named after its type (NormalArrow, BombArrow_A,
//    AncientArrow, FireArrow, IceArrow, ElectricArrow), created in Link's hand when the bow is drawn (the reference's
//    2026-11-12 probe: ~0.3-1 m from Link), still there while he aims, then flying ~2.6 m a frame. When it leaves the bow
//    (a new arrow near our Link that moves faster than ARROW_FLY_MPS and is away from him) the shot goes out as a reliable
//    event: start, velocity, gravity (by bow), arrow type; when it stops, hits or vanishes, a STOP. Every other player
//    shows it: a physics-free puppet (Dm_CoopW_*Arrow, coop_overlay.c) flown along the ballistic arc. The puppet has no
//    physics body and no attack sensor: it never hurts anything, and the damage of a real arrow is decided in the game
//    that shot it, so nothing is doubled. Any player's arrows are shown (the slot is keyed by sender and arrow id).
//    (protocol 102, the user's wish; not in the reference) The STOP says how it ended: stuck (the puppet stays there ARROW_STUCK_NS,
//    or until the real one goes), hit and gone, or just gone. A SHOT of the same id again corrects the flight (slow motion in the
//    air). The puppet fires its arrow's own effect keys: ArrowTail, ArrowHead (elemental tip), Spark (bomb), Shot, ArrowHit /
//    Chemical_Explosion with its sound (SAVAGEWIND_COOP_ARROWFX=0: off; inert without effect sets in the overlay).
// 2. Enemy arrows (COOP_AREAFX_FOE_ARROW). In the game that runs an enemy's AI (coop_enemies.inc: e->mine, not
//    following) the other player is only a copy of the enemy's victim: its arrows would fly at the avatar and hurt nobody.
//    An arrow that appears within ARROW_FOE_M of such an enemy (and not on our own bow) is followed every frame; when it
//    passes through an avatar's body capsule (the nearest one to the arrow: every other player whose world is shared, see
//    proj_targets), or stops dead at it, a reliable AREAFX kind 4 tells that player's game (the partner's as a plain event, any
//    other player's with coop_net_send_event_to), whose Link takes the hit: a shield held toward it blocks it, damage = the enemy bow's power (the nearest
//    Weapon_Bow_* actor to the arrow when found; ARROW_FOE_DMG without), it can take the last heart. The following copy
//    of the enemy in the other game shoots nothing (its AI is off). The receiver takes the event from any player whose world
//    is shared with ours (proj_origin_here: the sender's own view, in our area). SAVAGEWIND_COOP_MULTIHITS=0: the partner only.
//
// Rule: polling only (the process ring walked natively, names only, no game calls, no function wraps), the same in
// Recompiled and Native mode. The puppets are made with spawn_now and moved by writing their matrices. Nothing is
// created while an event or a menu runs, or in the first 3 s of a world (PROJ_SETTLE_NS); a save load (load_count /
// load_on) or an area change drops every actor pointer (the puppets are not deleted then: the game unloaded them).
// Switches: SAVAGEWIND_COOP_ARROWS=0 turns the whole file off, SAVAGEWIND_COOP_ARROWFLY=0 only the arrows in flight,
// SAVAGEWIND_COOP_FOE_ARROWS=0 only the enemy arrows hurting the partner.
// Needs in the overlay (coop_overlay.c; without them the arrows are not shown, once logged): puppets Dm_CoopW_NormalArrow
// (model Weapon_Arrow_001), _BombArrow_A (002), _ElectricArrow (004), _FireArrow (005), _IceArrow (006), _AncientArrow
// (007), listed in coop_gear.txt.
//
// Game side (1.9.0, the reference's RE): a process (actor) at +0x1c its name, +0x60 id, +0x68 its unit, +100 state
// (3 = dying); a unit at +0x40 id, +0x48 its actor; the matrix at ACTOR_MTX. The player: +0x840 the received-hit object
// (+0x40 reaction level 1 / 2, +0x44 damage in quarter hearts, +0x48 power, +0x54 kind, +0x5c source 2 / 7, +0x8c flags;
// the game resets them the next frame; source 7 with bit 6 of the u16 at +0x216 takes its direction from +0xcc), +0x848 life.

static void pvp_blast_near(int origin, const float pos[3], float radius, int damage);  // (coop_pvp.inc)
#define PROJ_RECEIVER 0x840
#define PROJ_LIFE 0x848
#define PROJ_BODY_LO 0.25f   // the avatar's capsule axis: feet + LO .. feet + HI
#define PROJ_BODY_HI 1.50f
#define PROJ_SETTLE_NS 3000000000ull  // the world must have been up this long before anything is created
#define PROJ_GAP_NS 150000000ull      // at most one creation per this (a few puppets together once got a null heap block)

// ---- shared helpers (arrows and shots)
static bool proj_sw(const char *name, int *cache) {  // (on unless =0, read once)
    if (*cache < 0) {
        const char *e = getenv(name);
        *cache = !(e && !strcmp(e, "0"));
    }
    return *cache;
}
static float proj_dist3(const float a[3], const float b[3]) {
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
// Closest distance between segments p0-p1 and q0-q1
static float proj_seg_seg(const float p0[3], const float p1[3], const float q0[3], const float q1[3]) {
    float d1[3], d2[3], r[3];
    for (int k = 0; k < 3; k++) d1[k] = p1[k] - p0[k], d2[k] = q1[k] - q0[k], r[k] = p0[k] - q0[k];
    float a = d1[0] * d1[0] + d1[1] * d1[1] + d1[2] * d1[2], e = d2[0] * d2[0] + d2[1] * d2[1] + d2[2] * d2[2];
    float f = d2[0] * r[0] + d2[1] * r[1] + d2[2] * r[2], s = 0, t = 0;
    if (a < 1e-8f && e < 1e-8f) s = t = 0;
    else if (a < 1e-8f) s = 0, t = f / e;
    else {
        float c = d1[0] * r[0] + d1[1] * r[1] + d1[2] * r[2];
        if (e < 1e-8f) t = 0, s = -c / a;
        else {
            float b = d1[0] * d2[0] + d1[1] * d2[1] + d1[2] * d2[2], den = a * e - b * b;
            s = den > 1e-8f ? (b * f - c * e) / den : 0;
            if (s < 0) s = 0;
            if (s > 1) s = 1;
            t = (b * s + f) / e;
            if (t < 0) t = 0, s = -c / a;
            else if (t > 1) t = 1, s = (b - c) / a;
        }
    }
    if (s < 0) s = 0;
    if (s > 1) s = 1;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float d = 0;
    for (int k = 0; k < 3; k++) {
        float x = p0[k] + d1[k] * s - (q0[k] + d2[k] * t);
        d += x * x;
    }
    return sqrtf(d);
}
static uint64_t proj_pinfo(void) {
    uint64_t p = LD64(G(A_PLAYER_INFO));
    return in_window(p) ? p : 0;
}

// Once per game frame (the first of arrows_frame / shots_frame to run): a save load or an area change bumps the epoch
// (each file then drops its actor pointers) and restarts the settle time; proj_ready: the world has been up PROJ_SETTLE_NS
// and no load is going on.
static uint32_t proj_epoch;
static bool proj_ready;
static uint64_t proj_since_ns, proj_done_frame, proj_gap_ns;
static bool proj_tick(void) {
    static uint32_t loads_seen, area_was;
    if (proj_done_frame == net_frames) return proj_ready;
    proj_done_frame = net_frames;
    uint64_t now = plat_now_ns();
    uint32_t here = local_area();
    if (load_count != loads_seen) loads_seen = load_count, proj_epoch++, proj_since_ns = 0;
    if (here != area_was) area_was = here, proj_epoch++, proj_since_ns = 0;
    if (load_on) return proj_since_ns = 0, proj_ready = false;
    if (!proj_since_ns) proj_since_ns = now;
    return proj_ready = now - proj_since_ns >= PROJ_SETTLE_NS;
}
static void proj_not_in_world(void) { proj_epoch++, proj_since_ns = 0, proj_ready = false; }  // (the player is gone: loading, title)
// No creation (or deletion) now: an event / cutscene, a menu, a load, or the world is not settled
static bool proj_hold(void) { return !proj_ready || framepace_in_event() || framepace_in_menu(); }

// The process ring walked natively (names only): fn(actor, unit, name, ctx) for each live actor
typedef void (*ProjRingFn)(uint64_t a, uint64_t u, const char *nm, void *ctx);
static void proj_ring(uint64_t pa, ProjRingFn fn, void *ctx) {
    uint64_t start = in_window(pa) ? LD64(pa + PROC_UNIT) : 0;
    if (!in_window(start)) return;
    uint64_t u = start, unit_vt = LD64(start);
    for (unsigned step = 0; step < 16384; step++) {
        uint64_t next = LD64(u + UNIT_NODE + 8);
        uint64_t a = LD64(u) == unit_vt ? LD64(u + UNIT_ACTOR) : 0;
        if (in_window(a) && in_window(a + ACTOR_MTX + 0x30) && LD32(u + UNIT_ID) == LD32(a + PROC_ID) &&
            LD8(a + PROC_STATE) != 3) {
            const char *nm = (const char *)(uintptr_t)(a + 0x1c);
            if (strnlen(nm, 48) < 48) fn(a, u, nm, ctx);
        }
        if (!in_window(next)) break;
        u = next - UNIT_NODE;
        if (u == start) break;
    }
}

// The avatars the enemy projectiles can hit: the partner's, and (MULTIHITS) every other player whose world is shared with
// ours (MULTIWORLD: every guest's), whose figure is alive here and up for a few frames. A hit on the partner goes out as
// a plain event (the net layer keeps it between the two), a hit on any other player goes to that player alone.
// SAVAGEWIND_COOP_MULTIHITS=0 (and, for shots, MULTISHOTS=0): the partner's avatar only.
typedef struct { int pid; float lo[3], hi[3], mid[3]; } ProjTarget;
static int multihits_c = -1, multishots_c = -1;
static bool multihits_on(void) { return proj_sw("SAVAGEWIND_COOP_MULTIHITS", &multihits_c); }
static bool multishots_on(void) { return proj_sw("SAVAGEWIND_COOP_MULTISHOTS", &multishots_c); }
static uint32_t proj_players(bool multi) {  // (bit per player id: the partner, and with multi every world player)
    int partner = coop_net_partner_id();
    uint32_t m = partner >= 0 && partner < COOP_MAX_PLAYERS ? 1u << partner : 0;
    return multi ? m | coop_net_world_players(3.0) : m;
}
static int proj_targets(uint64_t pinfo, ProjTarget *t, int max, bool multi) {
    uint32_t who = proj_players(multi);
    int n = 0;
    for (int i = 0; i < FIGURES && n < max; i++) {
        int pid = fig[i].pid;
        if (pid < 0 || pid >= COOP_MAX_PLAYERS || !(who >> pid & 1)) continue;
        if (!fig[i].avatar || !fig[i].born || net_frames - fig[i].born < 6 || !owned_alive(&fig[i].o, pinfo)) continue;
        const float *m = (const float *)(uintptr_t)(fig[i].o.actor + ACTOR_MTX);
        if (!isfinite(m[3]) || !isfinite(m[7]) || !isfinite(m[11])) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= t[k].pid == pid;
        if (dup) continue;
        ProjTarget *g = &t[n++];
        g->pid = pid;
        g->lo[0] = g->hi[0] = g->mid[0] = m[3], g->lo[2] = g->hi[2] = g->mid[2] = m[11];
        g->lo[1] = m[7] + PROJ_BODY_LO, g->hi[1] = m[7] + PROJ_BODY_HI, g->mid[1] = m[7] + 1.0f;
    }
    return n;
}
// The target nearest to p (its body's middle), or NULL
static const ProjTarget *proj_nearest(const ProjTarget *t, int n, const float p[3]) {
    const ProjTarget *best = NULL;
    float bd = 1e30f;
    for (int k = 0; k < n; k++) {
        float d = proj_dist3(p, t[k].mid);
        if (d < bd) bd = d, best = &t[k];
    }
    return best;
}
// Tells player pid's game (the partner's: the plain event, which stays between the two; any other: for that player only)
static bool proj_hit_tell(int pid, const CoopAreaFx *e) {
    if (pid == coop_net_partner_id()) return coop_net_send_event(COOP_EV_AREAFX, e, sizeof *e);
    return coop_net_send_event_to(pid, COOP_EV_AREAFX, e, sizeof *e);
}
// A hit event came from player `origin`: is that a player whose avatar we hurt too (so its enemies are ours), and is it in
// our area now? (its view is read, not the partner's)
static bool proj_origin_here(int origin, bool multi_on) {
    if (origin < 0 || origin >= COOP_MAX_PLAYERS) return false;
    if (origin != coop_net_partner_id() && !(multi_on && (coop_net_world_players(5.0) >> origin & 1))) return false;
    CoopState rs;
    double age = 99;
    coop_net_view(origin);
    bool ok = coop_net_get_remote(&rs, &age) && rs.area == local_area();
    coop_net_view(-1);
    return ok;
}
// The enemy we run (e->mine, loaded, not following) nearest to p within r of its body (feet + 1 m), or NULL
static struct Enemy *proj_foe(const float p[3], float r) {
    struct Enemy *best = NULL;
    for (int i = 0; i < enemy_count; i++) {
        struct Enemy *e = &enemies[i];
        if (!e->actor || e->animal || !e->mine || e->following || e->last <= 0 || !in_window(e->actor + ACTOR_MTX + 0x30)) continue;
        const float *m = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
        float q[3] = {m[3], m[7] + 1.0f, m[11]}, d = proj_dist3(p, q);
        if (d < r) r = d, best = e;
    }
    return best;
}
static bool proj_foes_here(void) {
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].actor && !enemies[i].animal && enemies[i].mine && !enemies[i].following && enemies[i].last > 0) return true;
    return false;
}

// ---- attack powers (quarter hearts) from the player's own files if the overlay has them (coop_weapon_power.txt,
// coop_enemy_power.txt: "Weapon_Bow_001 5" per line); else -1 and the caller's class value
struct ProjPow { char name[56]; int power; };
static struct ProjPow proj_wpow[400], proj_epow[700];
static int proj_wpow_n = -1, proj_epow_n = -1;
static int proj_pow_load(const char *file, struct ProjPow *t, int cap) {
    int n = 0;
    FILE *f = fopen(file, "r");
    char line[160];
    while (f && n < cap && fgets(line, sizeof line, f)) {
        char nm[80];
        int p;
        if (sscanf(line, "%79s %d", nm, &p) == 2 && strlen(nm) < 56 && p >= 0 && p < 10000)
            snprintf(t[n].name, sizeof t[n].name, "%s", nm), t[n++].power = p;
    }
    if (f) fclose(f);
    return n;
}
static int proj_pow_find(const struct ProjPow *t, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (!strcmp(t[i].name, name)) return t[i].power;
    return -1;
}
static int proj_weapon_power(const char *name) {
    if (proj_wpow_n < 0) proj_wpow_n = proj_pow_load(OVERLAY_DIR "/coop_weapon_power.txt", proj_wpow, 400);
    return proj_pow_find(proj_wpow, proj_wpow_n, name);
}
static int proj_enemy_power(const char *name) {
    if (proj_epow_n < 0) proj_epow_n = proj_pow_load(OVERLAY_DIR "/coop_enemy_power.txt", proj_epow, 700);
    return proj_pow_find(proj_epow, proj_epow_n, name);
}

// ---- hurting our Link (the receiver's side)
// Can our Link take a hit now: no event, alive, not dead / in a demo
static bool proj_victim_ok(uint64_t pa) {
    if (!in_window(pa) || framepace_in_event()) return false;
    const char *as = as_layer_name(as_layer_rec(pa, 0, 0));
    if (!as[0] || !strncmp(as, "Dead", 4) || !strncmp(as, "Die", 3) || !strncmp(as, "Demo", 4)) return false;
    return (int)LD32(pa + PROJ_LIFE) > 0;
}
// Our Link guards toward the shot (a Guard / AttentionUpper layer, facing within ~75 degrees of it): blocked
static bool proj_guarded(uint64_t pa, const float from[3]) {
    bool guard = false, brk = false;
    for (int s = 0; s < COOP_AS_SLOTS; s++)
        for (int l = 0; l < COOP_AS_LAYERS; l++) {
            const char *n = as_layer_name(as_layer_rec(pa, s, l));
            if (strstr(n, "GuardBreak")) brk = true;
            if (strstr(n, "Guard") || strstr(n, "AttentionUpper")) guard = true;
        }
    if (!guard || brk) return false;
    const float *m = (const float *)(uintptr_t)(pa + ACTOR_MTX);
    float dx = from[0] - m[3], dz = from[2] - m[11], d = sqrtf(dx * dx + dz * dz);
    if (d < 0.01f) return true;
    return (m[2] * dx + m[10] * dz) / d > 0.26f;  // (facing = the matrix's z column)
}
// A hit written the way a real one leaves the receiver for one frame (reference player_hit_ex, lethal: an enemy's hit):
// the game takes the hearts and plays the reaction itself. level 1 = medium (~1.5 m push), 2 = large (knocked down).
// dir = the way the hit travels: the game turns Link by it and pushes along it (source 7, direction at +0xcc, bit 6 of
// the u16 at +0x216, cleared again 30 frames later by proj_hit_restore).
static struct { uint64_t r; int frames; } proj_restore;
static int proj_hit_link(uint64_t pa, int dmg, int level, int kind, int flags, const float dir[3]) {
    uint64_t r = in_window(pa) ? LD64(pa + PROJ_RECEIVER) : 0;
    if (!in_window(r)) return -1;
    int life = (int)LD32(pa + PROJ_LIFE);
    if (dmg > life) dmg = life;
    if (dmg < 0) dmg = 0;
    bool aimed = dir && isfinite(dir[0]) && isfinite(dir[1]) && isfinite(dir[2]) &&
                 dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] > 1e-4f;
    ST32(r + 0x40, (uint32_t)level);
    ST32(r + 0x44, (uint32_t)dmg);
    ST32(r + 0x48, (uint32_t)(dmg > 0 ? dmg : 1));
    ST32(r + 0x50, 0);
    ST32(r + 0x54, (uint32_t)kind);
    ST32(r + 0x5c, aimed ? 7 : 2);
    ST32(r + 0x6c, 0);
    ST32(r + 0x7c, 2);
    ST32(r + 0x8c, (uint32_t)flags);
    if (aimed) {
        memcpy((void *)(uintptr_t)(r + 0xcc), dir, 12);
        ST16(r + 0x216, (uint16_t)(LD16(r + 0x216) | 0x40));
        proj_restore.r = r, proj_restore.frames = 30;
    }
    return dmg;
}
static void proj_hit_restore(void) {
    if (proj_restore.frames <= 0 || --proj_restore.frames > 0) return;
    if (in_window(proj_restore.r)) ST16(proj_restore.r + 0x216, (uint16_t)(LD16(proj_restore.r + 0x216) & ~0x40));
}

// ---- puppets (a flying arrow / rock shown here): spawn_now + the matrices written; parked far under our Link when not needed
typedef struct { uint64_t actor, unit, retry_ns, made; uint32_t id; bool said; char name[48]; } ProjPup;  // (made: net_frames)
static bool proj_pup_alive(const ProjPup *p) {
    if (!in_window(p->actor) || !in_window(p->unit)) return false;
    return LD32(p->unit + UNIT_ID) == p->id && LD64(p->unit + UNIT_ACTOR) == p->actor && LD8(p->actor + PROC_STATE) != 3;
}
static void proj_pup_forget(ProjPup *p) { p->actor = p->unit = 0, p->id = 0, p->name[0] = 0; }
// (deleted only while the world is settled: after a load / area change its pointer is just forgotten)
static void proj_pup_drop(Cpu *c, ProjPup *p) {
    if (p->actor && proj_pup_alive(p) && !proj_hold()) despawn_now(c, p->actor);
    proj_pup_forget(p);
}
// An overlay puppet by name (coop_gear.txt lists them): checked once per name by the caller
static bool proj_pup_exists(const char *name) { return astree_names_load() && in_table(gear_names, gear_count, name); }
// Makes `p` (name `name`) at m's position if it is not there; true while it exists. False: held, or the game refused.
static bool proj_pup_make(Cpu *c, ProjPup *p, const char *name, const float at[3], const char *what) {
    uint64_t now = plat_now_ns();
    if (p->actor && !proj_pup_alive(p)) proj_pup_forget(p);
    if (p->actor && strcmp(p->name, name)) {
        if (proj_hold()) return false;
        proj_pup_drop(c, p);
    }
    if (p->actor) return true;
    if (now < p->retry_ns || now - proj_gap_ns < PROJ_GAP_NS || proj_hold() || !spawn_turn()) return false;
    p->retry_ns = now + 2000000000ull;
    proj_gap_ns = now;
    p->actor = spawn_now(c, name, at);
    if (!p->actor) {
        if (!p->said) p->said = true, LOG("[coop] %s: could not create %s\n", what, name);
        return false;
    }
    p->unit = LD64(p->actor + PROC_UNIT), p->id = LD32(p->actor + PROC_ID), p->made = net_frames, p->retry_ns = now + 500000000ull;
    snprintf(p->name, sizeof p->name, "%s", name);
    return true;
}
static void proj_put(uint64_t actor, const float m[12]) {
    memcpy((void *)(uintptr_t)(actor + ACTOR_MTX), m, 48);
    memcpy((void *)(uintptr_t)(actor + ACTOR_MTX2), m, 48);
}
// Parked PROJ_PARK_DROP m under `me`, out of sight
#define PROJ_PARK_DROP 40.0f
static void proj_park(const ProjPup *p, const float me[3]) {
    float m[12] = {1, 0, 0, me[0], 0, 1, 0, me[1] - PROJ_PARK_DROP, 0, 0, 1, me[2]};
    proj_put(p->actor, m);
}

// ---- arrows
#define ARROW_MAX 32
#define ARROW_STOP_R 1.0f     // an arrow that stopped dead this close to the avatar's axis (stuck in / off its body) = a hit
#define ARROW_BODY_R 0.6f     // the arrow's path this close to the avatar's body axis = a hit
#define ARROW_OURS_M 2.5f     // a new arrow this close to our Link (on the bow string) is ours
#define ARROW_FLY_MPS 15.0f   // faster than this (and away from Link): flying
#define ARROW_LEN 1.2f        // the tip this far ahead of the arrow's origin
#define ARROW_FORGET_NS 3000000000ull
#define ARROW_FOE_M 3.0f      // a new arrow this close to an enemy we run is its
#define ARROW_FOE_DMG 4       // an enemy bow's power when no bow was found near its arrow: a heart
#define ARROW_NEW_M 25.0f     // an arrow new since the last scan and already flying: looked at this far from our Link
#define ARROW_HIT_NS 3000000000ull  // an arrow of ours that vanishes this soon after its shot hit something
#define ARROW_FOE_IDLE_NS 6000000000ull  // an enemy's arrow that has not flown after this long is let go
static const char *const arrow_names[COOP_ARROW_TYPES] = {"NormalArrow", "BombArrow_A", "AncientArrow",
                                                          "FireArrow",   "IceArrow",    "ElectricArrow"};
static const char *const arrow_pup_names[COOP_ARROW_TYPES] = {
    "Dm_CoopW_NormalArrow", "Dm_CoopW_BombArrow_A", "Dm_CoopW_AncientArrow",
    "Dm_CoopW_FireArrow",   "Dm_CoopW_IceArrow",    "Dm_CoopW_ElectricArrow",
};
static int arrows_c = -1, arrow_fly_c = -1, arrow_foe_c = -1;
static bool arrows_on(void) { return proj_sw("SAVAGEWIND_COOP_ARROWS", &arrows_c); }
static bool arrow_fly_on(void) { return arrows_on() && proj_sw("SAVAGEWIND_COOP_ARROWFLY", &arrow_fly_c); }
static bool arrow_foe_on(void) { return arrows_on() && proj_sw("SAVAGEWIND_COOP_FOE_ARROWS", &arrow_foe_c); }
static int arrow_foe_hits;  // (hits told the other game since start; for the log)

static struct ArrowTrack {
    uint64_t actor, unit, foe;  // foe: the enemy (that we run) that shot it; 0: ours
    uint32_t id;
    uint8_t type;
    bool flew, done, fly_sent, fly_stopped;
    bool cand;        // ours?: found already flying (its first path tells), no arrow of ours yet
    bool stuck_sent;  // the STOP said it is stuck: its vanishing is told too
    uint8_t away, shots;
    uint32_t fly_area;
    int power;
    float prev[3], top_v, fly_dir[3], dir3[3], src[3];  // (src: where its enemy shooter was last seen, +1 m)
    float from_was, sent_pos[3], sent_vel[3], sent_g;   // (the flight the others reckon: from sent_ns on)
    uint64_t last_ns, still_since_ns, sent0_ns, sent_ns, told_ns;
    char bow[32], foe_name[48];
} arrows[ARROW_MAX];

static float arrow_bow_gravity(const char *bow) {
    if (!strcmp(bow, "Weapon_Bow_014")) return -7.0f;  // Phrenic Bow
    if (!strcmp(bow, "Weapon_Bow_023")) return -2.8f;  // Ancient Bow
    if (!strcmp(bow, "Weapon_Bow_071") || !strcmp(bow, "Weapon_Bow_072")) return -5.0f;  // Bow of Light / Twilight Bow
    return -9.8f;
}
static int arrow_type(const char *name) {
    for (int t = 0; t < COOP_ARROW_TYPES; t++)
        if (!strcmp(name, arrow_names[t])) return t;
    return -1;
}
static bool arrow_alive(const struct ArrowTrack *a) {
    return in_window(a->actor) && in_window(a->unit) && LD32(a->unit + UNIT_ID) == a->id &&
           LD64(a->unit + UNIT_ACTOR) == a->actor && LD8(a->actor + PROC_STATE) != 3;
}
// Arrows finished with (hit told, or lying still): their slot is freed and their process id remembered, so a stuck arrow
// next to us is not taken up again as a new one.
#define ARROW_DONE_IDS 64
static uint32_t arrow_done_ids[ARROW_DONE_IDS];
static unsigned arrow_done_n;
static bool arrow_was_done(uint32_t id) {
    for (int i = 0; i < ARROW_DONE_IDS; i++)
        if (arrow_done_ids[i] == id) return true;
    return false;
}
static void arrow_retire(struct ArrowTrack *r) {
    arrow_done_ids[arrow_done_n++ % ARROW_DONE_IDS] = r->id;
    memset(r, 0, sizeof *r);
}

// (at_ns: when it was at pos)
static void arrow_fly_send_shot(struct ArrowTrack *r, const float pos[3], const float vel_in[3], uint64_t at_ns, uint64_t now) {
    if (!arrow_fly_on() || r->foe || r->fly_stopped || !r->id) return;
    uint32_t area = local_area();
    float vel[3] = {vel_in[0], vel_in[1], vel_in[2]};
    float spd = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    if (!isfinite(spd) || spd <= 1.05f) return;
    if (spd > 250.0f) {
        float sc = 250.0f / spd;
        vel[0] *= sc, vel[1] *= sc, vel[2] *= sc, spd = 250.0f;
    }
    CoopArrowFly e = {.id = r->id, .area = area, .kind = r->type, .flags = COOP_ARROW_FLY_SHOT,
                      .pos = {pos[0], pos[1], pos[2]}, .vel = {vel[0], vel[1], vel[2]}, .gravity = arrow_bow_gravity(r->bow)};
    bool ok = coop_arrow_fly_ok(&e) && coop_net_send_event(COOP_EV_ARROW_FLY, &e, sizeof e), again = r->fly_sent;
    memcpy(r->sent_pos, pos, 12), memcpy(r->sent_vel, vel, 12);
    r->sent_g = e.gravity, r->sent_ns = at_ns, r->told_ns = now, r->shots++;
    if (!again) r->sent0_ns = now;
    r->fly_sent = true, r->fly_area = area;
    static unsigned said;
    if (said++ < 100)
        LOG("[coop] arrows: fly %s %s (%x) at %.1f %.1f %.1f, %.0f m/s (g %.1f): %s\n", again ? "correction" : "shot",
            arrow_names[r->type], r->id, pos[0], pos[1], pos[2], spd, e.gravity, ok ? "sent" : "NOT sent");
}
static void arrow_fly_send_stop(struct ArrowTrack *r, const float pos[3], int how) {
    if (!r->fly_sent || !r->id || !r->fly_area) return;
    if (r->fly_stopped && !(r->stuck_sent && how != COOP_ARROW_STOP_STUCK)) return;  // (a stuck one that goes away is told too)
    bool again = r->fly_stopped;
    r->fly_stopped = true, r->stuck_sent = how == COOP_ARROW_STOP_STUCK;
    if (again) how = COOP_ARROW_STOP_GONE;
    CoopArrowFly e = {.id = r->id, .area = r->fly_area, .kind = r->type, .flags = COOP_ARROW_FLY_STOP, .stop = (uint8_t)how,
                      .pos = {pos[0], pos[1], pos[2]}};
    bool ok = coop_arrow_fly_ok(&e) && coop_net_send_event(COOP_EV_ARROW_FLY, &e, sizeof e);
    static unsigned said;
    if (said++ < 100)
        LOG("[coop] arrows: fly stop %s (%x): %s%s: %s\n", arrow_names[r->type], r->id,
            how == COOP_ARROW_STOP_STUCK ? "stuck" : how == COOP_ARROW_STOP_HIT ? "hit and gone" : "gone",
            again ? " (was stuck)" : "", ok ? "sent" : "NOT sent");
}

// New arrows (the process ring): ours near our Link (on the string), an enemy's near an enemy we run, or one made since the
// last scan and already away (the 2nd..5th arrow of a multishot bow are made at the release; a shot between two scans): that
// one is ours if its first path leads back to our Link. The enemy bows seen on the way give a new enemy arrow its power.
static uint32_t arrow_seen_id;   // the newest process id at the last scan
static uint64_t arrow_scan_ns;   // when that was
struct ArrowScan {
    const float *me;
    uint64_t now;
    bool ours_ok, foes_ok, late_ok;
    uint32_t id_max;
    struct { float p[3]; char name[32]; } bows[16];
    int nbows, nnew, new_foe[ARROW_MAX];
};
static void arrow_scan_cb(uint64_t a, uint64_t u, const char *nm, void *vc) {
    struct ArrowScan *sc = vc;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    uint32_t id = LD32(a + PROC_ID);
    if (id > sc->id_max) sc->id_max = id;
    if (sc->foes_ok && sc->nbows < 16 && !strncmp(nm, "Weapon_Bow_", 11) && strnlen(nm, 32) < 32) {
        sc->bows[sc->nbows].p[0] = m[3], sc->bows[sc->nbows].p[1] = m[7], sc->bows[sc->nbows].p[2] = m[11];
        snprintf(sc->bows[sc->nbows++].name, 32, "%s", nm);
    }
    if (!strstr(nm, "Arrow") || strnlen(nm, 32) >= 32) return;  // (cheap pre-filter: every arrow type has "Arrow" at 4..8)
    int t = arrow_type(nm), free_i = -1;
    if (t < 0) return;
    bool known = false;
    for (int i = 0; i < ARROW_MAX; i++) {
        if (arrows[i].actor == a && arrows[i].id == id) known = true;
        // (one that just went away still has its STOP to send)
        if (free_i < 0 && (!arrows[i].actor || (!arrow_alive(&arrows[i]) && !arrows[i].fly_sent))) free_i = i;
    }
    float p[3] = {m[3], m[7], m[11]}, away = proj_dist3(p, sc->me);
    bool fresh = !known && free_i >= 0 && !arrow_was_done(id);
    bool ours = fresh && sc->ours_ok && away < ARROW_OURS_M;
    struct Enemy *foe = fresh && !ours && sc->foes_ok ? proj_foe(p, ARROW_FOE_M) : NULL;
    bool cand = fresh && !ours && !foe && sc->ours_ok && sc->late_ok && id > arrow_seen_id && away < ARROW_NEW_M;
    if (!foe && !ours && !cand) return;
    struct ArrowTrack *r = &arrows[free_i];
    memset(r, 0, sizeof *r);
    r->actor = a, r->unit = u, r->id = id, r->type = (uint8_t)t, r->cand = cand;
    memcpy(r->prev, p, 12);
    r->from_was = away;
    r->last_ns = r->still_since_ns = sc->now;  // (still_since: when it was found, for ARROW_FOE_IDLE_NS)
    if (foe) {
        r->foe = foe->actor;
        snprintf(r->foe_name, sizeof r->foe_name, "%s", foe->name);
        const float *fm = (const float *)(uintptr_t)(foe->actor + ACTOR_MTX);
        r->src[0] = fm[3], r->src[1] = fm[7] + 1.0f, r->src[2] = fm[11];
        if (sc->nnew < ARROW_MAX) sc->new_foe[sc->nnew++] = free_i;
    } else {
        const Held *b = &held[COOP_GEAR_BOW];
        snprintf(r->bow, sizeof r->bow, "%s", !strncmp(b->name, "Weapon_Bow_", 11) ? b->name : "");
        static unsigned said;
        if (said++ < 100)
            LOG("[coop] arrows: %s %s %s (%llx, bow %s, %.1f m from us)\n", cand ? "a new" : "our", nm, cand ? "in flight" : "on the string",
                (unsigned long long)a, r->bow[0] ? r->bow : "?", away);
    }
}
static void arrows_scan(uint64_t pa, const float me[3], uint64_t now, bool ours_ok, bool foes_ok) {
    struct ArrowScan sc = {.me = me, .now = now, .ours_ok = ours_ok, .foes_ok = foes_ok};
    sc.late_ok = arrow_seen_id && now - arrow_scan_ns < 250000000ull;
    proj_ring(pa, arrow_scan_cb, &sc);
    if (sc.id_max) arrow_seen_id = sc.id_max, arrow_scan_ns = now;
    for (int k = 0; k < sc.nnew; k++) {  // (enemy arrows found now: the power of the bow nearest to them)
        struct ArrowTrack *r = &arrows[sc.new_foe[k]];
        int bi = -1;
        float bd = 2.5f;
        for (int b = 0; b < sc.nbows; b++)
            if (proj_dist3(sc.bows[b].p, r->prev) < bd) bd = proj_dist3(sc.bows[b].p, r->prev), bi = b;
        if (bi >= 0) snprintf(r->bow, sizeof r->bow, "%s", sc.bows[bi].name);
        int pw = bi >= 0 ? proj_weapon_power(r->bow) : -1;
        r->power = pw >= 0 ? pw : ARROW_FOE_DMG;
        static unsigned said;
        if (said++ < 60)
            LOG("[coop] arrows: %s's %s on the string (%llx, bow %s, power %d)\n", r->foe_name, arrow_names[r->type],
                (unsigned long long)r->actor, r->bow[0] ? r->bow : "?", r->power);
    }
}

// The arrow on our string, sent as the carried gear on the hand nearest to it (the receiver: arrow_string_frame).
// SAVAGEWIND_COOP_ARROWSHOW=0: off.
static int arrow_show_c = -1;
static void arrows_publish(CoopState *s) {
    if (!arrow_fly_on() || !proj_sw("SAVAGEWIND_COOP_ARROWSHOW", &arrow_show_c) || !proj_ready || s->gear[COOP_GEAR_CARRIED].name[0]) return;
    const struct ArrowTrack *best = NULL;
    float bd = 0.9f;
    int bone = COOP_BONE_NONE;
    for (int i = 0; i < ARROW_MAX; i++) {
        const struct ArrowTrack *r = &arrows[i];
        if (!r->actor || r->foe || r->cand || r->flew || !arrow_alive(r)) continue;
        const float *m = (const float *)(uintptr_t)(r->actor + ACTOR_MTX);
        for (int b = COOP_BONE_WEAPON_R; b <= COOP_BONE_WEAPON_L; b++) {
            if (!bone_have[b]) continue;
            float p[3] = {m[3], m[7], m[11]}, q[3] = {bone_now[b][3], bone_now[b][7], bone_now[b][11]}, d = proj_dist3(p, q);
            if (d < bd) bd = d, best = r, bone = b;
        }
    }
    float inv[12];
    if (!best || !mtx_inv(bone_now[bone], inv)) return;
    CoopGear *g = &s->gear[COOP_GEAR_CARRIED];
    mtx_mul(inv, (const float *)(uintptr_t)(best->actor + ACTOR_MTX), g->rel);
    for (int k = 0; k < 12; k++)
        if (!isfinite(g->rel[k]) || fabsf(g->rel[k]) > 10.0f) { memset(g, 0, sizeof *g); return; }
    snprintf(g->name, sizeof g->name, "%s", arrow_names[best->type]);
    g->bone = (uint8_t)bone;
}

// An enemy's arrow hit a player's avatar here: told to that player's game (which hurts its Link by its own rules)
static void arrow_hit_send(struct ArrowTrack *r, const ProjTarget *t, const float p[3], const float dir_in[3], float dist,
                           float v, const char *how) {
    r->done = true;
    arrow_fly_send_stop(r, p, COOP_ARROW_STOP_HIT);
    float dir[3] = {dir_in[0], 0, dir_in[2]};
    if (r->fly_dir[0] || r->fly_dir[2]) dir[0] = r->fly_dir[0], dir[2] = r->fly_dir[2];
    int power = r->power > 400 ? 400 : r->power < 0 ? 0 : r->power;
    CoopAreaFx e = {COOP_AREAFX_FOE_ARROW, r->type, (int16_t)power, {p[0], p[1], p[2]}, {dir[0], 0, dir[2]}, 0};
    bool ok = coop_areafx_ok(&e) && proj_hit_tell(t->pid, &e);
    if (ok) arrow_foe_hits++;
    LOG("[coop] arrows: %s's %s hit player %d (%s, %.2f m from the body axis, %.1f m/s, power %d): %s\n", r->foe_name,
        arrow_names[r->type], t->pid, how, dist, v, power, ok ? "told them" : "NOT sent");
}

// ---- the arrows of other players, shown here (receiver)
#define ARROW_FLY_MAX 16
#define ARROW_FLY_MAX_NS 4000000000ull
#define ARROW_FLY_STOP_CAP_NS 500000000ull
#define ARROW_FLY_KEEP_NS 20000000000ull
#define ARROW_FLY_RANGE_M 250.0f
#define ARROW_STUCK_NS 10000000000ull
#define ARROW_BURST_NS 1200000000ull  // (an arrow that hit and is gone: its puppet, too small to see, stays this long for the effect)
#define ARROW_WARM_FRAMES 4           // (a new puppet's effect user is up by then)
#define ARROW_FX_N 4                  // effect handles per slot: tail, head, fuse, one-shots
#define ARROW_FX_ONE 3
enum { AF_IDLE, AF_FLY, AF_STUCK, AF_BURST };
static struct ArrowFlySlot {
    ProjPup p;
    uint8_t st;  // AF_*
    bool has_stop, shown, tail_on, shot_due, hit_due, tiny;
    int origin;
    uint32_t id, area;
    uint8_t kind, how;
    float pos[3], vel[3], gravity, stop_pos[3], start[12];
    uint64_t born_ns, last_ns, stop_ns, used_ns, end_ns;
} arrow_fly[ARROW_FLY_MAX];
static struct ArrowStr { ProjPup p; bool shown, head; uint64_t used_ns; } arrow_str[FIGURES];  // (the arrow on each figure's string)

// ---- effects on our puppets (the overlay gives the arrow puppets their arrow's effect / sound sets; inert without them)
static bool avx_event_h(Cpu *c, uint64_t actor, const char *key, int mode, uint64_t handle);  // (coop_avatar.inc)
static bool avx_event(Cpu *c, uint64_t actor, const char *key, int mode);
static uint64_t avx_live(uint64_t h);
static void avx_kill(Cpu *c, uint64_t h);
static int arrow_fx_c = -1;
static bool arrow_fx_on(void) { return proj_sw("SAVAGEWIND_COOP_ARROWFX", &arrow_fx_c); }
static uint64_t arrow_fx_mem;  // guest memory: the handles, 0x20 bytes each
static uint64_t arrow_fx_handle(int slot, int k) {  // (slot ARROW_FLY_MAX + f: figure f's string arrow)
    if (!arrow_fx_mem) arrow_fx_mem = (uint64_t)(uintptr_t)hle_alloc(0x20 * ARROW_FX_N * (ARROW_FLY_MAX + FIGURES));
    return arrow_fx_mem ? arrow_fx_mem + (uint64_t)(slot * ARROW_FX_N + k) * 0x20 : 0;
}
// Fires an effect key with a handle (zeroed first); at: its own place instead of the actor's (NULL: the actor's)
static bool proj_fx(Cpu *c, uint64_t actor, const char *key, uint64_t h, const float at[12]) {
    if (!h) return false;
    memset((void *)(uintptr_t)h, 0, 0x20);
    if (!avx_event_h(c, actor, key, 0, h)) return false;
    uint64_t ev = at ? avx_live(h) : 0;
    if (ev && in_window(ev + 0x188)) {
        float one = 1.0f;
        memcpy((void *)(uintptr_t)(ev + 0xc0), at, 48);
        for (int k = 0; k < 3; k++) memcpy((void *)(uintptr_t)(ev + 0xb4 + (uint64_t)k * 4), &one, 4);
        ST32(ev + 0x180, LD32(ev + 0x180) | 8);
    }
    return true;
}
static void proj_scale(uint64_t actor, float sc) {
    float v[3] = {sc, sc, sc};
    memcpy((void *)(uintptr_t)(actor + ACTOR_SCALE), v, sizeof v);
}
static bool arrow_elemental(int kind) { return kind == COOP_ARROW_FIRE || kind == COOP_ARROW_ICE || kind == COOP_ARROW_SHOCK; }

// A 3x4 world matrix with local +Z (arrow shaft -> tip) along vel
static void arrow_fly_mtx(float m[12], const float pos[3], const float vel[3]) {
    float vl = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    float f[3] = {0, 0, 1};
    if (vl > 1e-4f) f[0] = vel[0] / vl, f[1] = vel[1] / vl, f[2] = vel[2] / vl;
    float u[3] = {0, 1, 0};
    if (fabsf(f[1]) > 0.98f) u[0] = 1, u[1] = 0, u[2] = 0;
    float r[3] = {u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]};
    float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (rl > 1e-5f) r[0] /= rl, r[1] /= rl, r[2] /= rl;
    float up[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
    m[0] = r[0];  m[1] = up[0];  m[2]  = f[0];  m[3]  = pos[0];
    m[4] = r[1];  m[5] = up[1];  m[6]  = f[1];  m[7]  = pos[1];
    m[8] = r[2];  m[9] = up[2];  m[10] = f[2];  m[11] = pos[2];
}

// It is where it stops: what is seen of it from now on
static void arrow_fly_land(struct ArrowFlySlot *s, uint64_t now) {
    memcpy(s->pos, s->stop_pos, 12);
    s->has_stop = false;
    if (s->how == COOP_ARROW_STOP_STUCK) s->st = AF_STUCK, s->end_ns = now + ARROW_STUCK_NS, s->hit_due = true;
    else if (s->how == COOP_ARROW_STOP_HIT) s->st = AF_BURST, s->end_ns = now + ARROW_BURST_NS, s->hit_due = true;
    else s->st = AF_IDLE;
}

// COOP_EV_ARROW_FLY from another player (game thread, from the event dispatch; origin: the sender's player id)
static void arrow_fly_ev(const uint8_t *data, int len, int origin) {
    if (!arrow_fly_on() || len != (int)sizeof(CoopArrowFly) || !proj_ready) return;
    CoopArrowFly e;
    memcpy(&e, data, sizeof e);
    if (!coop_arrow_fly_ok(&e) || e.area != local_area()) return;
    uint64_t now = plat_now_ns();
    struct ArrowFlySlot *have = NULL;
    for (int i = 0; i < ARROW_FLY_MAX && !have; i++)
        if (arrow_fly[i].st != AF_IDLE && arrow_fly[i].origin == origin && arrow_fly[i].id == e.id) have = &arrow_fly[i];
    if (e.flags == COOP_ARROW_FLY_STOP) {
        struct ArrowFlySlot *s = have;
        if (!s) return;
        if (s->st != AF_FLY) {  // (a stuck one went away there)
            if (e.stop != COOP_ARROW_STOP_STUCK && s->st == AF_STUCK) s->st = AF_IDLE;
            return;
        }
        float vl = sqrtf(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1] + s->vel[2] * s->vel[2]);
        float dx = e.pos[0] - s->pos[0], dy = e.pos[1] - s->pos[1], dz = e.pos[2] - s->pos[2];
        float along = vl > 1e-3f ? (dx * s->vel[0] + dy * s->vel[1] + dz * s->vel[2]) / vl : 0.0f;
        memcpy(s->stop_pos, e.pos, 12);
        s->how = e.stop, s->has_stop = true, s->stop_ns = now;
        // (a short shot where SHOT and STOP arrived together / early: the visual reaches stop_pos first)
        if (along <= 0.5f) arrow_fly_land(s, now);
        return;
    }
    uint64_t pinfo = proj_pinfo();
    if (!pinfo || e.kind >= COOP_ARROW_TYPES || proj_dist3(e.pos, (const float *)(uintptr_t)(pinfo + PINFO_POS)) > ARROW_FLY_RANGE_M)
        return;
    if (have && have->st == AF_FLY && have->kind == e.kind) {  // (a correction: slow motion, a bounce...)
        memcpy(have->pos, e.pos, 12), memcpy(have->vel, e.vel, 12);
        have->gravity = e.gravity, have->last_ns = now;
        return;
    }
    const char *want = arrow_pup_names[e.kind];
    int pick = have ? (int)(have - arrow_fly) : -1;
    // (prefer a free slot that already owns a parked puppet of that kind: no creation then)
    for (int i = 0; i < ARROW_FLY_MAX && pick < 0; i++)
        if (arrow_fly[i].st == AF_IDLE && arrow_fly[i].p.actor && !strcmp(arrow_fly[i].p.name, want)) pick = i;
    for (int i = 0; i < ARROW_FLY_MAX && pick < 0; i++)
        if (arrow_fly[i].st == AF_IDLE && !arrow_fly[i].p.actor) pick = i;
    for (int i = 0; i < ARROW_FLY_MAX && pick < 0; i++)
        if (arrow_fly[i].st == AF_IDLE) pick = i;
    for (int pass = 0; pass < 2 && pick < 0; pass++)  // (the oldest one that does not fly any more, then the oldest one)
        for (int i = 0; i < ARROW_FLY_MAX; i++)
            if ((pass || arrow_fly[i].st != AF_FLY) && (pick < 0 || arrow_fly[i].born_ns < arrow_fly[pick].born_ns)) pick = i;
    struct ArrowFlySlot *s = &arrow_fly[pick];
    s->st = AF_FLY, s->has_stop = s->shown = s->hit_due = false, s->shot_due = true;
    s->origin = origin, s->id = e.id, s->area = e.area, s->kind = e.kind, s->how = COOP_ARROW_STOP_GONE;
    memcpy(s->pos, e.pos, 12);
    memcpy(s->vel, e.vel, 12);
    s->gravity = e.gravity;
    arrow_fly_mtx(s->start, e.pos, e.vel);
    s->born_ns = s->last_ns = s->used_ns = now;
    s->stop_ns = 0;
}

static bool arrow_pup_have(int kind) {
    static int have[COOP_ARROW_TYPES];  // 0 unknown, 1 in the overlay, -1 not
    if (!have[kind]) {
        have[kind] = proj_pup_exists(arrow_pup_names[kind]) ? 1 : -1;
        if (have[kind] < 0) LOG("[coop] arrows: no %s in the overlay: not shown\n", arrow_pup_names[kind]);
    }
    return have[kind] > 0;
}
static void arrow_tail_end(Cpu *c, struct ArrowFlySlot *s, int i) {
    if (!s->tail_on) return;
    s->tail_on = false;
    for (int k = 0; k < ARROW_FX_ONE; k++) avx_kill(c, arrow_fx_handle(i, k));  // (checks the generation itself)
}
// The effects of a shown arrow (its puppet stands at m)
static void arrow_fly_fx(Cpu *c, struct ArrowFlySlot *s, int i, const float m[12], uint64_t now) {
    if (!arrow_fx_on() || net_frames - s->p.made < ARROW_WARM_FRAMES) return;
    static unsigned said;
    if (s->st == AF_FLY) {
        if (s->shot_due) {
            s->shot_due = false;
            if (arrow_elemental(s->kind) && now - s->born_ns < 400000000ull)
                proj_fx(c, s->p.actor, "Shot", arrow_fx_handle(i, ARROW_FX_ONE), s->start);
        }
        if (!s->tail_on) {
            s->tail_on = true;
            bool ok = proj_fx(c, s->p.actor, "ArrowTail", arrow_fx_handle(i, 0), NULL);
            if (arrow_elemental(s->kind)) proj_fx(c, s->p.actor, "ArrowHead", arrow_fx_handle(i, 1), NULL);
            if (s->kind == COOP_ARROW_BOMB) proj_fx(c, s->p.actor, "Spark", arrow_fx_handle(i, 2), NULL);
            if (said++ < 60) LOG("[coop] arrows: %s (%x) trail: %s\n", s->p.name, s->id, ok ? "on" : "no effect set");
        }
        return;
    }
    arrow_tail_end(c, s, i);
    if (!s->hit_due) return;
    s->hit_due = false;
    const char *key = s->kind == COOP_ARROW_BOMB && s->st == AF_BURST ? "Chemical_Explosion" : "ArrowHit";
    float at[12];  // (at the tip)
    memcpy(at, m, sizeof at);
    if (s->kind == COOP_ARROW_BOMB && s->st == AF_BURST) {  // (another player's bomb arrow: its blast hits us as ours does)
        float bp[3] = {m[3], m[7], m[11]};
        pvp_blast_near(s->origin, bp, 3.0f, 6);
    }
    if (s->st == AF_STUCK)
        for (int r = 0; r < 3; r++) at[r * 4 + 3] += m[r * 4 + 2] * ARROW_LEN;
    bool ok = proj_fx(c, s->p.actor, key, arrow_fx_handle(i, ARROW_FX_ONE), at), snd = avx_event(c, s->p.actor, key, 1);
    if (said++ < 60)
        LOG("[coop] arrows: %s (%x) %s: %s%s%s\n", s->p.name, s->id, s->st == AF_STUCK ? "stuck" : "hit", key, ok ? "" : " (no effect set)",
            snd ? "" : " (no sound set)");
}
static void arrow_fly_frame(Cpu *c, const float me[3], uint64_t now) {
    uint32_t here = local_area();
    bool on = arrow_fly_on();
    for (int i = 0; i < ARROW_FLY_MAX; i++) {
        struct ArrowFlySlot *s = &arrow_fly[i];
        if (s->p.actor && !proj_pup_alive(&s->p)) proj_pup_forget(&s->p), s->shown = s->tail_on = s->tiny = false;
        if (!on || s->area != here || (s->st != AF_IDLE && proj_dist3(s->pos, me) > ARROW_FLY_RANGE_M)) s->st = AF_IDLE;
        if (s->st == AF_FLY) {
            float dt = now > s->last_ns ? (float)((now - s->last_ns) / 1e9) : 0.0f;
            if (dt > 0.1f) dt = 0.1f;
            s->last_ns = now;
            s->pos[0] += s->vel[0] * dt;
            s->pos[1] += s->vel[1] * dt + 0.5f * s->gravity * dt * dt;
            s->pos[2] += s->vel[2] * dt;
            s->vel[1] += s->gravity * dt;
            if (s->has_stop) {
                float dx = s->stop_pos[0] - s->pos[0], dy = s->stop_pos[1] - s->pos[1], dz = s->stop_pos[2] - s->pos[2];
                if (dx * s->vel[0] + dy * s->vel[1] + dz * s->vel[2] <= 0.0f || now - s->stop_ns > ARROW_FLY_STOP_CAP_NS)
                    arrow_fly_land(s, now);
            } else if (now - s->born_ns > ARROW_FLY_MAX_NS) s->st = AF_IDLE;
        } else if (s->st != AF_IDLE && now > s->end_ns) s->st = AF_IDLE;
        if (s->st != AF_IDLE && !arrow_pup_have(s->kind)) s->st = AF_IDLE;
        if (s->st == AF_BURST && (!s->p.actor || strcmp(s->p.name, arrow_pup_names[s->kind]))) s->st = AF_IDLE;  // (nothing shown yet)
        if (s->st == AF_IDLE) {  // (park it, or let it go after a while)
            arrow_tail_end(c, s, i);
            if (!s->p.actor) continue;
            if (now - s->used_ns > ARROW_FLY_KEEP_NS && !proj_hold()) {
                proj_pup_drop(c, &s->p);
                s->shown = s->tiny = false;
                continue;
            }
            if (s->shown) {
                static unsigned park_said;
                if (park_said++ < 60) LOG("[coop] arrows: flying %s (%x) done (parked)\n", s->p.name, s->id);
                s->shown = false;
            }
            if (s->tiny) proj_scale(s->p.actor, 1.0f), s->tiny = false;
            proj_park(&s->p, me);
            continue;
        }
        if (s->p.actor && strcmp(s->p.name, arrow_pup_names[s->kind])) {  // (another kind: its effects end with it)
            arrow_tail_end(c, s, i);
            if (proj_hold()) { proj_park(&s->p, me); continue; }
            proj_pup_drop(c, &s->p);
            s->shown = s->tiny = false;
        }
        float m[12];
        arrow_fly_mtx(m, s->pos, s->vel);
        if (!proj_pup_make(c, &s->p, arrow_pup_names[s->kind], s->pos, "arrows")) continue;
        if (s->st == AF_BURST)  // (at the tip)
            for (int r = 0; r < 3; r++) m[r * 4 + 3] += m[r * 4 + 2] * ARROW_LEN;
        if (s->tiny != (s->st == AF_BURST)) s->tiny = !s->tiny, proj_scale(s->p.actor, s->tiny ? 0.01f : 1.0f);
        proj_put(s->p.actor, m);
        s->used_ns = now;
        if (!s->shown) {
            s->shown = true;
            static unsigned show_said;
            if (show_said++ < 60) {
                float spd = sqrtf(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1] + s->vel[2] * s->vel[2]);
                LOG("[coop] arrows: showing %s (%x, %llx) at %.1f %.1f %.1f, %.0f m/s (player %d)\n", s->p.name, s->id,
                    (unsigned long long)s->p.actor, s->pos[0], s->pos[1], s->pos[2], spd, s->origin);
            }
        }
        arrow_fly_fx(c, s, i, m, now);
    }
}

// (receiver) the arrow on each figure's string: the carried gear when it is an arrow (arrows_publish), a puppet on the sent
// bone; the elemental glow of its tip while it is there
static void arrow_string_frame(Cpu *c, uint64_t pinfo, const float me[3], uint64_t now) {
    for (int f = 0; f < FIGURES; f++) {
        struct ArrowStr *s = &arrow_str[f];
        uint64_t h = arrow_fx_handle(ARROW_FLY_MAX + f, 0);
        if (s->p.actor && !proj_pup_alive(&s->p)) proj_pup_forget(&s->p), s->shown = s->head = false;
        int kind = -1;
        float bm[12], w[12];
        CoopState r;
        double age = 99;
        if (arrow_fly_on() && fig[f].pid >= 0 && fig[f].avatar && owned_alive(&fig[f].o, pinfo)) {
            coop_net_view(fig[f].pid);
            bool ok = coop_net_get_remote(&r, &age) && age < 1.0;
            coop_net_view(-1);
            const CoopGear *g = &r.gear[COOP_GEAR_CARRIED];
            if (ok && g->bone > COOP_BONE_NONE && g->bone < COOP_BONE_COUNT && memchr(g->name, 0, sizeof g->name)) kind = arrow_type(g->name);
            if (kind >= 0 && (!arrow_pup_have(kind) || !bone_matrix(c, fig[f].o.actor, bone_names[g->bone], bm))) kind = -1;
            if (kind >= 0) mtx_mul(bm, g->rel, w);
        }
        if (s->head && (kind < 0 || strcmp(s->p.name, arrow_pup_names[kind]))) s->head = false, avx_kill(c, h);
        if (kind < 0) {
            s->shown = false;
            if (!s->p.actor) continue;
            if (now - s->used_ns > ARROW_FLY_KEEP_NS && !proj_hold()) proj_pup_drop(c, &s->p);
            else proj_park(&s->p, me);
            continue;
        }
        if (!proj_pup_make(c, &s->p, arrow_pup_names[kind], fig[f].pos, "arrows")) continue;
        proj_put(s->p.actor, w);
        s->used_ns = now;
        if (!s->shown) {
            s->shown = true;
            static unsigned said;
            if (said++ < 40) LOG("[coop] arrows: player %d has %s on the string\n", fig[f].pid, s->p.name);
        }
        if (!s->head && arrow_elemental(kind) && arrow_fx_on() && net_frames - s->p.made >= ARROW_WARM_FRAMES)
            s->head = true, proj_fx(c, s->p.actor, "ArrowHead", h, NULL);
    }
}

// ---- an enemy's arrow hit our Link in the other game (game thread, from the event dispatch)
static void arrow_foe_hit_ev(const CoopAreaFx *e, int origin) {
    if (!arrow_foe_on() || !proj_ready) return;
    uint64_t pinfo = proj_pinfo(), pa = pinfo ? LD64(pinfo + PINFO_PLAYER) : 0;
    if (!pa) return;
    float *me = (float *)(uintptr_t)(pinfo + PINFO_POS);
    float body[3] = {me[0], me[1] + 0.9f, me[2]}, dist = proj_dist3(body, e->pos);
    bool same_area = proj_origin_here(origin, multihits_on());
    const char *what = e->flags < COOP_ARROW_TYPES ? arrow_names[e->flags] : "arrow";
    // (where the arrow met the avatar there vs. where we are here: a few tenths of a second of lag apart)
    bool ok = same_area && dist < 3.0f && proj_victim_ok(pa);
    LOG("[coop] arrows: an enemy's %s hit us there (%.1f m from us here): %s\n", what, dist,
        ok ? "hit" : "out of reach / can't be hit now");
    if (!ok) return;
    float from[3] = {e->pos[0] - e->dir[0] * 2, e->pos[1], e->pos[2] - e->dir[2] * 2};
    if (proj_guarded(pa, from)) {
        LOG("[coop] arrows: blocked the %s with the shield\n", what);
        pvp_guard_fx_req(from);
        return;
    }
    int life = (int)LD32(pa + PROJ_LIFE), level = e->flags == COOP_ARROW_BOMB ? 2 : 1;
    int dmg = e->damage;
    if (e->flags == COOP_ARROW_BOMB && dmg < 4) dmg = 4;  // (the blast: at least a heart)
    float dir[3] = {e->dir[0], 0, e->dir[2]};
    int got = proj_hit_link(pa, dmg, level, level == 2 ? 0x15 : 0x11, level == 2 ? 0x10 : 0x14, dir);
    LOG("[coop] arrows: %s: -%d life (%d -> %d), %s\n", what, got, life, life - got,
        level == 2 ? "knocked down" : "medium reaction");
    if (got >= 0 && got < life && e->flags >= COOP_ARROW_FIRE && e->flags <= COOP_ARROW_SHOCK) celem_foe_hit(e->flags);
}

// Every reliable event the main dispatch takes (share_frame's loop): ours are COOP_EV_ARROW_FLY and AREAFX kind 4
static void arrows_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type == COOP_EV_ARROW_FLY) {
        arrow_fly_ev(data, len, origin);
    } else if (type == COOP_EV_AREAFX && len == (int)sizeof(CoopAreaFx)) {
        CoopAreaFx e;
        memcpy(&e, data, sizeof e);
        if (coop_areafx_ok(&e) && e.kind == COOP_AREAFX_FOE_ARROW) arrow_foe_hit_ev(&e, origin);
    }
}

// ---- our arrows and the enemies' (sender), the puppets of the others' (receiver): every frame, with a world up
static void arrows_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    uint64_t now = plat_now_ns();
    static uint32_t epoch_seen;
    bool ready = proj_tick();
    if (epoch_seen != proj_epoch) {  // (a load / an area change: its actors are gone, nothing is deleted)
        epoch_seen = proj_epoch;
        proj_restore.frames = 0;
        memset(arrows, 0, sizeof arrows);
        for (int i = 0; i < ARROW_FLY_MAX; i++)
            arrow_fly[i].st = AF_IDLE, arrow_fly[i].shown = arrow_fly[i].tail_on = arrow_fly[i].tiny = false, proj_pup_forget(&arrow_fly[i].p);
        for (int f = 0; f < FIGURES; f++) arrow_str[f].shown = arrow_str[f].head = false, proj_pup_forget(&arrow_str[f].p);
        arrow_seen_id = 0;
    }
    proj_hit_restore();
    if (!ready) return;
    arrow_fly_frame(c, me, now);
    arrow_string_frame(c, pinfo, me, now);
    bool ours_fly = arrow_fly_on();
    ProjTarget tgs[COOP_MAX_PLAYERS];
    int ntg = arrow_foe_on() ? proj_targets(pinfo, tgs, COOP_MAX_PLAYERS, multihits_on()) : 0;
    bool foes_ok = ntg > 0;
    if (!ours_fly && !foes_ok) {
        memset(arrows, 0, sizeof arrows);
        return;
    }
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    float eye[3] = {me[0], me[1] + 1.0f, me[2]};
    // New arrows: while our bow is out (and a little after), every 3rd frame, every frame while an arrow is on the string or
    // was shot a moment ago (the other arrows of a multishot bow); enemy arrows every 10th frame while an enemy we run is about
    static unsigned frame;
    static uint64_t bow_ns;
    frame++;
    if (ours_fly && held_alive(&held[COOP_GEAR_BOW])) bow_ns = now;
    bool ours_ok = ours_fly && bow_ns && now - bow_ns < 4000000000ull;
    foes_ok = foes_ok && proj_foes_here();
    static uint64_t drawn_ns, eye_ns;
    static float eye_was[3];
    bool paused = framepace_in_menu();  // (the game's clock stands: an arrow in flight hangs in the air)
    for (int i = 0; i < ARROW_MAX; i++)
        if (arrows[i].actor && !arrows[i].foe && !arrows[i].cand && !arrows[i].flew) drawn_ns = now;
    bool drawn = drawn_ns && now - drawn_ns < 700000000ull;
    float lmove[3] = {0, 0, 0};  // (how our Link moved since the last frame)
    uint64_t lmove_ns = eye_ns;
    for (int k = 0; k < 3; k++) lmove[k] = eye[k] - eye_was[k];
    if (!eye_ns || proj_dist3(eye, eye_was) > 20.0f) memset(lmove, 0, sizeof lmove);
    if (now - eye_ns >= 1000000ull) eye_ns = now, memcpy(eye_was, eye, 12);
    if ((ours_ok && (drawn || frame % 3 == 0)) || (foes_ok && frame % 10 == 0)) arrows_scan(pa, eye, now, ours_ok, foes_ok);
    for (int i = 0; i < ARROW_MAX; i++) {
        struct ArrowTrack *r = &arrows[i];
        if (!r->actor) continue;
        if (!arrow_alive(r)) {
            arrow_fly_send_stop(r, r->prev, now - r->sent0_ns < ARROW_HIT_NS ? COOP_ARROW_STOP_HIT : COOP_ARROW_STOP_GONE);
            memset(r, 0, sizeof *r);
            continue;
        }
        if (paused && !r->foe) { r->last_ns = now; continue; }
        const float *m = (const float *)(uintptr_t)(r->actor + ACTOR_MTX);
        float p[3] = {m[3], m[7], m[11]};
        double dt = now > r->last_ns ? (now - r->last_ns) / 1e9 : 0;
        if (dt < 0.001) continue;  // (the same game frame twice)
        float v = dt < 0.25 ? (float)(proj_dist3(p, r->prev) / dt) : 0;
        float prev[3];
        uint64_t prev_ns = r->last_ns;
        memcpy(prev, r->prev, 12);
        memcpy(r->prev, p, 12);
        r->last_ns = now;
        // (an arrow on the string jumps ~1 m in one frame when it is put on: 37-50 m/s seen; and the arrow put on after
        // a shot can stay on the string, not moving, for as long as the bow stays out: only a fast arrow away from Link
        // has been shot, and only a shot arrow is let go when it lies still)
        if (r->foe && !r->flew) {  // (where its shooter is: the arrow is on its string until it flies)
            for (int k = 0; k < enemy_count; k++)
                if (enemies[k].actor == r->foe && in_window(r->foe + ACTOR_MTX + 0x30)) {
                    const float *fm = (const float *)(uintptr_t)(r->foe + ACTOR_MTX);
                    r->src[0] = fm[3], r->src[1] = fm[7] + 1.0f, r->src[2] = fm[11];
                }
        }
        float from_me = proj_dist3(p, r->foe ? r->src : eye);
        if (r->foe) {
            if (v > ARROW_FLY_MPS && from_me > 1.5f) r->flew = true, r->still_since_ns = 0;
        } else {
            float rel[3] = {p[0] - prev[0], p[1] - prev[1], p[2] - prev[2]};
            if (r->cand) {  // (found in flight: ours if its path comes from our Link)
                float l = proj_dist3(p, prev), back = 0, off2 = 0;
                for (int k = 0; k < 3; k++) back += l > 1e-3f ? (p[k] - eye[k]) * rel[k] / l : 0;
                for (int k = 0; k < 3; k++) {
                    float o = l > 1e-3f ? p[k] - eye[k] - rel[k] / l * back : 99;
                    off2 += o * o;
                }
                bool is_ours = v > ARROW_FLY_MPS && back > 0.5f && off2 < 1.5f * 1.5f;
                static unsigned said;
                if (said++ < 60)
                    LOG("[coop] arrows: the %s found in flight (%x) is %s (%.0f m/s, %.1f m away, its path %.1f m beside us)\n",
                        arrow_names[r->type], r->id, is_ours ? "ours" : "not ours", v, back, sqrtf(off2));
                if (!is_ours) { arrow_retire(r); continue; }
                r->cand = false, r->flew = true, r->still_since_ns = 0;
            }
            // (relative to our Link: on a horse the arrow on the string moves with him)
            if (lmove_ns == prev_ns)
                for (int k = 0; k < 3; k++) rel[k] -= lmove[k];
            float vr = dt < 0.25 ? (float)(sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]) / dt) : 0;
            // (in the air Link aims in slow motion and the arrow leaves slowly: away from him two frames in a row is enough)
            r->away = from_me > 2.0f && v > 1.5f && from_me > r->from_was + 0.02f && vr > 1.5f ? r->away + 1 : 0;
            r->from_was = from_me;
            if (!r->flew && ((vr > ARROW_FLY_MPS && from_me > 1.5f) || r->away >= 2)) r->flew = true, r->still_since_ns = 0;
        }
        if (r->flew && !r->foe && ours_fly && !r->fly_stopped && dt >= 0.004 && dt < 0.25) {
            float vel[3] = {(float)((p[0] - prev[0]) / dt), (float)((p[1] - prev[1]) / dt), (float)((p[2] - prev[2]) / dt)};
            bool near = proj_dist3(p, prev) < 10.0f;
            if (!r->fly_sent) arrow_fly_send_shot(r, near ? prev : p, vel, near ? prev_ns : now, now);
            else if (r->shots < 10 && now - r->told_ns > 100000000ull) {  // (elsewhere than the others reckon: slow motion...)
                float t = (float)((now - r->sent_ns) / 1e9), q[3];
                for (int k = 0; k < 3; k++) q[k] = r->sent_pos[k] + r->sent_vel[k] * t + (k == 1 ? 0.5f * r->sent_g * t * t : 0);
                if (proj_dist3(p, q) > 3.0f) arrow_fly_send_shot(r, p, vel, now, now);
            }
        }
        if (r->flew && v > r->top_v) r->top_v = v;
        if (r->flew && v > 2 * ARROW_FLY_MPS && proj_dist3(p, prev) > 1e-3f) {
            float d = proj_dist3(p, prev);
            for (int k = 0; k < 3; k++) r->dir3[k] = (p[k] - prev[k]) / d;
        }
        if (r->flew && v < 1.0f && !r->still_since_ns) {
            r->still_since_ns = now;
        }
        // (a bomb arrow that blows up stands still for a frame or two first: told a moment later, as stuck only if it is still there)
        if (r->flew && r->still_since_ns && now - r->still_since_ns >= (r->type == COOP_ARROW_BOMB ? 150000000ull : 0))
            arrow_fly_send_stop(r, p, COOP_ARROW_STOP_STUCK);
        if (r->done || (r->flew && r->still_since_ns && now - r->still_since_ns > ARROW_FORGET_NS) ||
            (!r->flew && from_me > 4.0f) || (r->foe && !r->flew && now - r->still_since_ns > ARROW_FOE_IDLE_NS) ||
            (r->foe ? !foes_ok : !ours_fly)) {
            arrow_fly_send_stop(r, p, r->done ? COOP_ARROW_STOP_HIT : COOP_ARROW_STOP_STUCK);
            arrow_retire(r);
            continue;
        }
        if (!r->flew || !r->foe) continue;  // (ours only fly here: our arrows hurting a player are coop_pvp.inc's)
        const ProjTarget *tg = proj_nearest(tgs, ntg, p);  // (the avatar nearest to the arrow is the one tested)
        if (!tg) continue;
        // The origin is ~1.2 m behind the tip: the path is tested up to where the tip was, the way it flew last (the
        // reference's 2026-11-12 test: an arrow at the avatar stopped / bounced back with its origin 1.5 m from the axis).
        float tip[3] = {p[0] + r->dir3[0] * ARROW_LEN, p[1] + r->dir3[1] * ARROW_LEN, p[2] + r->dir3[2] * ARROW_LEN};
        float dist = proj_seg_seg(prev, tip, tg->lo, tg->hi);
        float dir[3] = {p[0] - prev[0], 0, p[2] - prev[2]}, l = sqrtf(dir[0] * dir[0] + dir[2] * dir[2]);
        if (l > 1e-4f) dir[0] /= l, dir[2] /= l;
        else dir[0] = 0, dir[2] = 1;
        // (the way it flew AT the avatar: the frame of the hit may already be a bounce)
        float to[3] = {tg->mid[0] - prev[0], 0, tg->mid[2] - prev[2]}, tl = sqrtf(to[0] * to[0] + to[2] * to[2]);
        if (v > ARROW_FLY_MPS && tl > 1e-3f && (dir[0] * to[0] + dir[2] * to[2]) / tl > 0.3f) memcpy(r->fly_dir, dir, 12);
        float hx = p[0] - tg->mid[0], hz = p[2] - tg->mid[2], axis = sqrtf(hx * hx + hz * hz), up = p[1] - tg->lo[1] + PROJ_BODY_LO;
        if (v > 1.0f && dist < ARROW_BODY_R) {
            arrow_hit_send(r, tg, p, dir, dist, v, "through the body");
        } else if (r->top_v > 2 * ARROW_FLY_MPS && v < 3.0f && axis < ARROW_STOP_R && up > 0.3f && up < 2.1f) {
            // (stopped dead at the avatar: stuck in or bounced off its collision body)
            arrow_hit_send(r, tg, p, dir, axis, r->top_v, "stopped at the body");
        }
    }
}

// (rt_coop_frame: no world: loading, or the title screen)
static void arrows_not_in_world(void) { proj_not_in_world(); }

// (coop_reset: the game rebooted, its actors and guest memory are gone: nothing is touched)
static void arrows_reset(void) {
    memset(arrows, 0, sizeof arrows);
    memset(arrow_fly, 0, sizeof arrow_fly);
    memset(arrow_str, 0, sizeof arrow_str);
    arrow_fx_mem = 0, arrow_seen_id = 0, arrow_scan_ns = 0;
    memset(arrow_done_ids, 0, sizeof arrow_done_ids);
    memset(&proj_restore, 0, sizeof proj_restore);
    proj_epoch++, proj_ready = false, proj_since_ns = proj_done_frame = proj_gap_ns = 0;
    arrow_done_n = 0;
}
