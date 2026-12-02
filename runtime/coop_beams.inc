// Part of runtime/coop.c (included there, same translation unit): Guardian targeting lasers and beam shots, in every
// game. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/beams.inc (beam_shot_seen / beam_shot_send, beam_lasers_owner, beam_lasers_view,
// beam_copies_quiet, beam_shot_show, beam_ev, beams_frame). Wire: COOP_EV_BEAM / CoopBeam (coop_net.h, protocol 90, already
// there). Not ported: nothing of the reference's beams.inc is left out; what differs is below.
//
// Include after coop_arrows.inc (proj_*), coop_runes.inc (runes_code, runes_spawn_mtx), coop_water.inc (cwp_find_ai),
// coop_drops.inc (drop_me), coop_enemies.inc (Enemy) and coop_avatar.inc (avx_live, avx_kill).
//
// The problem: only the game that runs a Guardian's AI (coop_enemies.inc: e->mine && !e->following, "the owner") aims and
// fires; the copies in the other games have their AI off. So the other player saw no red targeting line and no beam, and
// in the owner's game the beam flew at the other player's avatar and hurt nobody. Facts used (Ghidra, 1.9.0, the reference's):
//  - The beam is its own actor "GuardianBeam" / "GuardianMiniBeam" / "GuardianMiniBeam_Junior" (Attack Power 52 for the
//    first). Its AI takes its direction, on enter, from the actor's matrix z column (actor+0x3a0 / 0x3b0 / 0x3c0) and its speed
//    from its own Speed parameter (200 m/s). So a beam created with a matrix whose z column points at a player flies at that
//    player, with the game's own hit, guard, perfect-guard reflect and explosion, decided in the game of that player.
//  - The targeting laser is the AI action GuardianAimBeam (vtable 0x7001c05750, run on the Guardian's "GuardianBeamCannon" part
//    for a Stalker, on the body for the others): ELink keys "Target" (handle at action+0x90) and "Laser" (handle at action+0xa0)
//    emitted on that actor with 0x7001100bd0 (x0 = the actor, x1 = the key, x8 = the handle out); each frame the Laser effect
//    gets a 3x4 matrix (z column = direction, translation = origin) at fx+0xc0, its length at fx+0x110 (fx+0x10c = 1), flags
//    |= 0x408; the Target effect its position at fx+0xa8; the frame counter is at action+0x140, the end point at action+0x144.
//    On the end both are killed (0x700056d010) and "Target_End" fired at the end point. Sounds: SLink "BeamSightSearch"
//    (loop, stopped with 0x700056cc8c) while aiming, "BeamSightLocked" at the end.
// The owner sends each new beam shot once (COOP_BEAM_SHOT: start, direction, the player it flies at as an offset from that
// player's body) and, while a laser is live, its end point as COOP_BEAM_AIM (every 0.3 s and when it moves) and AIM_END.
// Followers draw the laser from their copy's cannon to the same player (their own Link when it is them, else that player's
// avatar) and create the beam so that it flies at that player. No damage is sent: the beam itself hits the targeted player in
// their own game (a perfect guard there sends it back into the Guardian copy, whose damage the enemy sync gives the owner).
//
// More than two players: the event goes to everyone (coop_net_send_event is a broadcast, the host relays a guest's); a
// receiver resolves the target player id among its own Link and the avatars it shows, and draws the laser only when it has
// a copy of that Guardian (enemies are shared with the world partner, coop_enemies.inc); the shot needs no copy.
//
// What differs from the reference (polling only, no function wraps, the same in Native and Recompiled mode):
//  - The process ring is walked natively (proj_ring) for new beams every frame only while a laser of a Guardian we run is on
//    or ended less than GBM_HOT_NS ago (the aim is what comes before a shot); else every 4th frame, and only while one is
//    within GBM_NEAR_M of us. A shot with no laser (a turret that fires without GuardianAimBeam) can then be seen once only
//    and not confirmed as a flight: it is not sent (risk, see the report).
//  - Beam shots received are queued (4) and created from the frame (not inside the event), after proj_hold / spawn_turn /
//    PROJ_GAP_NS, with runes_spawn_mtx (the "@M" creation matrix), at most 6 a second and one per Guardian per 0.4 s.
//  - "Our copies stay quiet": the copies' own laser effects are put out and a beam that starts at a copy is deleted after the
//    ring walk (not inside it). Walked every 2nd frame while a copy is within GBM_NEAR_M.
//  - Code check: runes_code() (the "@M" key, the emit and kill functions) and the first words of the two sound functions.
// Switches: SAVAGEWIND_COOP_BEAMS=0 all of it off; SAVAGEWIND_COOP_BEAMLASER=0 no laser (shots only);
// SAVAGEWIND_COOP_BEAMSOUND=0 the laser without its sounds; SAVAGEWIND_COOP_BEAMSCOUT=0 Guardian Scouts' beams not shared
// (Stalker / Skywatcher / Turret only); SAVAGEWIND_COOP_BEAMQUIET=0 our copies' own lasers and beams are left alone.

#define GBM_A_SND_EMIT 0x7001395354ull  // (out x8: handle, actor, key, 0): SLink emit with a handle
#define GBM_A_SND_STOP 0x700056cc8cull  // (handle, 0)
#define GBM_A_FX_EMIT 0x7001100bd0ull   // (out x8: handle {fx, gen}, actor, key, 0): ELink emit with a handle
#define GBM_A_FX_KILL 0x700056d010ull   // (handle)
#define GBM_VT_AIM_BEAM 0x7001c05750ull  // GuardianAimBeam
#define GBM_AIMB_TARGET_H 0x90
#define GBM_AIMB_LASER_H 0xa0
#define GBM_AIMB_TICK 0x140
#define GBM_AIMB_END 0x144
#define GBM_FOE_M 20.0f          // a new beam this close to a Guardian we run is that Guardian's
#define GBM_SPEED 200.0f         // GuardianBeam's Speed parameter
#define GBM_HIT_R 6.0f           // the player whose body the beam's line passes nearest within this is its target
#define GBM_COPY_R 4.5f          // a follower's beam starts outside this sphere around the Guardian copy's middle
#define GBM_BODY_UP 0.8f         // a player's body centre above the feet
#define GBM_NEAR_M 150.0f        // the ring is looked at only while a Guardian is this near our Link
#define GBM_HOT_NS 2000000000ull // after a laser ended, the ring is walked every frame this long
#define GBM_AIM_KEEP_NS 300000000ull
#define GBM_AIM_GAP_NS 150000000ull
#define GBM_AIM_TIMEOUT_NS 1200000000ull
#define GBM_LASERS 6
#define GBM_FLIGHTS 8
#define GBM_PEND 4

static int gbm_c = -1, gbm_laser_c = -1, gbm_sound_c = -1, gbm_scout_c = -1, gbm_quiet_c = -1;
static bool gbm_on(void) { return proj_sw("SAVAGEWIND_COOP_BEAMS", &gbm_c); }
static bool gbm_laser_on(void) { return gbm_on() && proj_sw("SAVAGEWIND_COOP_BEAMLASER", &gbm_laser_c); }
static bool gbm_sound_on(void) { return proj_sw("SAVAGEWIND_COOP_BEAMSOUND", &gbm_sound_c); }
static bool gbm_quiet_on(void) { return proj_sw("SAVAGEWIND_COOP_BEAMQUIET", &gbm_quiet_c); }
static const char *const gbm_kind_names[COOP_BEAM_KINDS] = {"GuardianBeam", "GuardianMiniBeam", "GuardianMiniBeam_Junior"};
static int gbm_shots_sent, gbm_shots_shown, gbm_aims_sent, gbm_aims_shown, gbm_copy_kills, gbm_copy_dels;  // (the log)

static bool gbm_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = runes_code() && LD32(G(GBM_A_SND_EMIT)) == 0xf942b409u && LD32(G(GBM_A_SND_STOP)) == 0xa9bd7bfdu;
        if (!ok) LOG("[coop] beams: 1.9.0's code differs (or the runes' check failed): off\n");
    }
    return ok > 0;
}

static bool gbm_kind_on(int k) {
    return k == 0 || (k > 0 && k < COOP_BEAM_KINDS && proj_sw("SAVAGEWIND_COOP_BEAMSCOUT", &gbm_scout_c));
}
static bool gbm_guardian_name(const char *n) { return !strncmp(n, "Enemy_Guardian", 14); }
static bool gbm_live(uint64_t a, uint64_t unit, uint32_t id) {
    return in_window(a) && in_window(unit) && LD32(unit + UNIT_ID) == id && LD64(unit + UNIT_ACTOR) == a &&
           LD8(a + PROC_STATE) != 3;
}
static bool gbm_mpos(uint64_t a, float p[3]) {
    if (!in_window(a + ACTOR_MTX + 0x30)) return false;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    p[0] = m[3], p[1] = m[7], p[2] = m[11];
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]);
}
static uint64_t gbm_player_actor(void) {
    uint64_t pinfo = proj_pinfo();
    uint64_t pa = pinfo ? LD64(pinfo + PINFO_PLAYER) : 0;
    return in_window(pa) ? pa : 0;
}

// The Guardian we run (loaded, e->mine, not following) nearest to p within r, or NULL
static struct Enemy *gbm_foe(const float p[3], float r) {
    struct Enemy *best = NULL;
    for (int i = 0; i < enemy_count; i++) {
        struct Enemy *e = &enemies[i];
        float q[3];
        if (!e->actor || !e->mine || e->following || e->last <= 0 || !gbm_guardian_name(e->name) || !gbm_mpos(e->actor, q)) continue;
        float d = proj_dist3(p, q);
        if (d < r) r = d, best = e;
    }
    return best;
}
// Our copy (following) nearest to p within r, or NULL
static struct Enemy *gbm_copy_near(const float p[3], float r) {
    struct Enemy *best = NULL;
    for (int i = 0; i < enemy_count; i++) {
        struct Enemy *e = &enemies[i];
        float q[3];
        if (!e->actor || !e->following || !gbm_guardian_name(e->name) || !gbm_mpos(e->actor, q)) continue;
        float d = proj_dist3(p, q);
        if (d < r) r = d, best = e;
    }
    return best;
}
static struct Enemy *gbm_enemy_by_hash(uint32_t hash) {
    for (int i = 0; hash && i < enemy_count; i++)
        if (enemies[i].hash == hash) return &enemies[i];
    return NULL;
}
// Is a Guardian of the kind (mine: we run it, else our copy) within GBM_NEAR_M of us?
static bool gbm_near(const float me[3], bool mine) {
    for (int i = 0; i < enemy_count; i++) {
        const struct Enemy *e = &enemies[i];
        float q[3];
        if (!e->actor || e->last <= 0 || !gbm_guardian_name(e->name)) continue;
        if (mine ? !(e->mine && !e->following) : !e->following) continue;
        if (gbm_mpos(e->actor, q) && proj_dist3(q, me) < GBM_NEAR_M) return true;
    }
    return false;
}

// ---- the players' bodies here: our Link (our player id) and every avatar (its player id)
struct GbmBody { int pid; float c[3]; };
static int gbm_bodies(struct GbmBody *b) {
    int n = 0, me = coop_net_my_id();
    uint64_t pinfo = proj_pinfo();
    if (!pinfo) return 0;
    if (me >= 0 && me < COOP_MAX_PLAYERS) {
        drop_me(b[n].c);
        b[n].c[1] += GBM_BODY_UP;
        b[n++].pid = me;
    }
    for (int i = 0; i < FIGURES && n < COOP_MAX_PLAYERS + 1; i++) {
        if (fig[i].pid < 0 || fig[i].pid >= COOP_MAX_PLAYERS || fig[i].pid == me || !fig[i].avatar || !owned_alive(&fig[i].o, pinfo)) continue;
        if (!gbm_mpos(fig[i].o.actor, b[n].c)) continue;
        b[n].c[1] += GBM_BODY_UP;
        b[n++].pid = fig[i].pid;
    }
    return n;
}
// Where a received aim points here: that player's body centre + the offset (our Link when it is us), or the point itself.
static bool gbm_resolve(const CoopBeam *e, float out[3]) {
    if (e->target < 0) { memcpy(out, e->aim, 12); return true; }
    struct GbmBody b[COOP_MAX_PLAYERS + 1];
    int n = gbm_bodies(b);
    for (int i = 0; i < n; i++)
        if (b[i].pid == e->target) {
            for (int k = 0; k < 3; k++) out[k] = b[i].c[k] + e->aim[k];
            return true;
        }
    return false;
}
// The target of a point (the laser's end): the body nearest to it within r, as an offset; else the point itself.
static void gbm_aim_at_point(const float p[3], float r, CoopBeam *e) {
    struct GbmBody b[COOP_MAX_PLAYERS + 1];
    int n = gbm_bodies(b), best = -1;
    for (int i = 0; i < n; i++) {
        float d = proj_dist3(p, b[i].c);
        if (d < r) r = d, best = i;
    }
    e->target = best >= 0 ? (int8_t)b[best].pid : -1;
    for (int k = 0; k < 3; k++) e->aim[k] = best >= 0 ? p[k] - b[best].c[k] : p[k];
    if (best >= 0)
        for (int k = 0; k < 3; k++) e->aim[k] = e->aim[k] > 19.0f ? 19.0f : e->aim[k] < -19.0f ? -19.0f : e->aim[k];
}

// Guest memory: ELink / SLink key names (hle_alloc never frees: allocated once per boot)
static uint64_t gbm_keys;  // "Laser" @0, "Target" @0x10, "Target_End" @0x20, "BeamSightSearch" @0x30, "BeamSightLocked" @0x50
static bool gbm_mem(void) {
    if (gbm_keys) return true;
    uint64_t k = (uint64_t)(uintptr_t)hle_alloc(0x80);
    if (!k) return false;
    memset((void *)(uintptr_t)k, 0, 0x80);
    strcpy((char *)(uintptr_t)k, "Laser");
    strcpy((char *)(uintptr_t)(k + 0x10), "Target");
    strcpy((char *)(uintptr_t)(k + 0x20), "Target_End");
    strcpy((char *)(uintptr_t)(k + 0x30), "BeamSightSearch");
    strcpy((char *)(uintptr_t)(k + 0x50), "BeamSightLocked");
    gbm_keys = k;
    return true;
}
static uint64_t gbm_emit(Cpu *c, uint64_t fn, uint64_t actor, uint64_t key, uint64_t handle) {
    if (!in_window(actor) || !in_window(handle)) return 0;
    memset((void *)(uintptr_t)handle, 0, 16);
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = key, c->x[2] = 0, c->x[8] = handle;  // (AArch64 indirect return)
    guest_call(c, G(fn));
    *c = saved;
    return fn == GBM_A_FX_EMIT ? avx_live(handle) : LD64(handle);
}
static void gbm_call1(Cpu *c, uint64_t fn, uint64_t handle) {
    Cpu saved = *c;
    c->x[0] = handle, c->x[1] = 0;
    guest_call(c, G(fn));
    *c = saved;
}
static void gbm_fx_pos(uint64_t fx, const float p[3]) {
    static const float one[3] = {1, 1, 1};
    memcpy((void *)(uintptr_t)(fx + 0xa8), p, 12);
    memcpy((void *)(uintptr_t)(fx + 0xb4), one, 12);
    ST32(fx + 0x180, LD32(fx + 0x180) | 4);
}
// A row-major 3x4 whose z column is d (unit) and translation p (the laser effect's and the beam's creation matrix).
static void gbm_basis(const float d[3], const float p[3], float m[12]) {
    float x0 = d[2], x1 = 0, x2 = -d[0];
    if (fabsf(d[1]) > 0.99f) x0 = 0, x1 = -d[2], x2 = d[1];
    float l = sqrtf(x0 * x0 + x1 * x1 + x2 * x2);
    if (l < 1e-4f) x0 = 1, x1 = 0, x2 = 0, l = 1;
    x0 /= l, x1 /= l, x2 /= l;
    float y0 = d[1] * x2 - d[2] * x1, y1 = d[2] * x0 - d[0] * x2, y2 = d[0] * x1 - d[1] * x0;
    float r[12] = {x0, y0, d[0], p[0], x1, y1, d[1], p[1], x2, y2, d[2], p[2]};
    memcpy(m, r, sizeof r);
}

// ======== owner: beams fired by Guardians we run
// (the reference's test_beams run 1: the ring showed a flying beam as a new process id on each of its 4 frames of flight,
// and after the hit a resting beam stayed at the impact point, seen as new ~17 times a second. So flights are followed by
// their path, not by id: a beam is sent once it is seen again ahead on its own line (it flies), each flight once; resting
// beams are never sent.)
static uint32_t gbm_made_ids[32];  // beams we created (followers): never sent
static unsigned gbm_made_n;
static bool gbm_made(uint32_t id) {
    for (int i = 0; i < 32; i++)
        if (gbm_made_ids[i] == id && id) return true;
    return false;
}
static struct GbmFlight {
    float first[3], last[3], dir[3];
    uint64_t first_ns, last_ns;
    bool sent;
    int8_t kind;
} gbm_fl[GBM_FLIGHTS];
static struct { uint32_t hash; uint64_t ns; } gbm_foe_sent[8];  // (a Guardian fires at most once a second)
static int gbm_kind(const char *nm) {
    for (int k = 0; k < COOP_BEAM_KINDS; k++)
        if (!strcmp(nm, gbm_kind_names[k])) return k;
    return -1;
}
struct GbmScan { uint32_t area; uint64_t now; };
static void gbm_shot_send(const struct GbmFlight *f, uint32_t area, const char *nm, uint64_t now) {
    int k = f->kind;
    const float *p = f->first, *d = f->dir;
    struct Enemy *foe = gbm_foe(p, GBM_FOE_M);
    if (!foe) return;
    int slot = 0;
    for (int i = 0; i < 8; i++) {
        if (gbm_foe_sent[i].hash == foe->hash) { slot = i; break; }
        if (gbm_foe_sent[i].ns < gbm_foe_sent[slot].ns) slot = i;
    }
    if (gbm_foe_sent[slot].hash == foe->hash && now - gbm_foe_sent[slot].ns < 1000000000ull) return;
    gbm_foe_sent[slot].hash = foe->hash, gbm_foe_sent[slot].ns = now;
    CoopBeam e = {foe->hash, area, COOP_BEAM_SHOT, (uint8_t)k, -1, 0, {p[0], p[1], p[2]}, {0}, GBM_SPEED};
    // its target: the body whose centre the line passes nearest (ahead of it, within GBM_HIT_R)
    struct GbmBody b[COOP_MAX_PLAYERS + 1];
    int n = gbm_bodies(b), best = -1;
    float bd = GBM_HIT_R, bt = 0;
    for (int i = 0; i < n; i++) {
        float w[3] = {b[i].c[0] - p[0], b[i].c[1] - p[1], b[i].c[2] - p[2]};
        float t = w[0] * d[0] + w[1] * d[1] + w[2] * d[2];
        if (t < 0.5f) continue;
        float q[3] = {p[0] + d[0] * t, p[1] + d[1] * t, p[2] + d[2] * t}, off = proj_dist3(q, b[i].c);
        if (off < bd) bd = off, best = i, bt = t;
    }
    if (best >= 0) {
        e.target = (int8_t)b[best].pid;
        for (int j = 0; j < 3; j++) e.aim[j] = p[j] + d[j] * bt - b[best].c[j];
    } else {
        for (int j = 0; j < 3; j++) e.aim[j] = p[j] + d[j] * 100.0f;
    }
    bool ok = coop_beam_ok(&e) && coop_net_send_event(COOP_EV_BEAM, &e, sizeof e);
    if (ok) gbm_shots_sent++;
    static unsigned said;
    if (said++ < 80)
        LOG("[coop] beams: %s's %s fired at %s %d (%.2f m off the body centre) from %.1f %.1f %.1f: %s\n", foe->name, nm,
            best >= 0 ? "player" : "nobody, aim", best >= 0 ? b[best].pid : -1, best >= 0 ? bd : 0.0f, p[0], p[1], p[2],
            ok ? "sent" : "NOT sent");
}
static void gbm_shot_seen(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    (void)u;
    int k = gbm_kind(nm);
    if (k < 0 || !gbm_kind_on(k) || gbm_made(LD32(a + PROC_ID))) return;  // (one we created: not ours to send)
    struct GbmScan *sc = ctx;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    float p[3] = {m[3], m[7], m[11]}, d[3] = {m[2], m[6], m[10]};
    float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || !(dl > 0.5f && dl < 2.0f)) return;
    for (int j = 0; j < 3; j++) d[j] /= dl;
    // the same flight as one followed? (resting where it was, or further on along its line)
    int free_i = -1, oldest = 0;
    for (int i = 0; i < GBM_FLIGHTS; i++) {
        struct GbmFlight *f = &gbm_fl[i];
        if (!f->last_ns || sc->now - f->last_ns > 500000000ull) { if (free_i < 0) free_i = i; continue; }
        if (f->last_ns < gbm_fl[oldest].last_ns) oldest = i;
        if (f->kind != k) continue;
        float w[3] = {p[0] - f->last[0], p[1] - f->last[1], p[2] - f->last[2]};
        float t = w[0] * f->dir[0] + w[1] * f->dir[1] + w[2] * f->dir[2], w2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
        if (w2 < 0.6f * 0.6f) { f->last_ns = sc->now; return; }  // (resting: not a shot)
        float perp2 = w2 - t * t;
        if (t > 0.5f && t < 25.0f && perp2 < 1.2f * 1.2f) {  // (flew on along its line)
            memcpy(f->last, p, 12);
            f->last_ns = sc->now;
            if (!f->sent) {
                f->sent = true;
                float v[3] = {p[0] - f->first[0], p[1] - f->first[1], p[2] - f->first[2]};
                float vl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (vl > 0.5f) for (int j = 0; j < 3; j++) f->dir[j] = v[j] / vl;
                gbm_shot_send(f, sc->area, nm, sc->now);
            }
            return;
        }
    }
    // a new one: followed if it starts near a Guardian we run (a beam first seen far from the muzzle: not taken)
    if (!gbm_foe(p, GBM_FOE_M)) return;
    struct GbmFlight *f = &gbm_fl[free_i >= 0 ? free_i : oldest];
    memset(f, 0, sizeof *f);
    memcpy(f->first, p, 12), memcpy(f->last, p, 12), memcpy(f->dir, d, 12);
    f->first_ns = f->last_ns = sc->now, f->kind = (int8_t)k;
}

// ======== owner: targeting lasers of Guardians we run
static struct GbmSrc {
    uint64_t actor, unit, action;  // the actor running GuardianAimBeam (cannon or body) and the action
    uint32_t id, hash;
    uint8_t kind;                  // 0 cannon part, 1 the body itself
    uint64_t body;                 // the Guardian's body actor (enemies[])
    bool on;
    uint32_t tick;
    uint64_t tick_ns, sent_ns, next_find_ns;
    CoopBeam last;
} gbm_src[GBM_LASERS];
static uint64_t gbm_src_scan_ns, gbm_hot_ns;  // (hot: the last time a laser of ours was on)
static void gbm_src_seen(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    (void)ctx;
    bool body = gbm_guardian_name(nm), cannon = !strncmp(nm, "GuardianBeamCannon", 18);
    if (!body && !cannon) return;
    uint32_t id = LD32(a + PROC_ID);
    int free_i = -1;
    for (int i = 0; i < GBM_LASERS; i++) {
        if (gbm_src[i].actor == a && gbm_src[i].id == id) return;
        if (free_i < 0 && (!gbm_src[i].actor || !gbm_live(gbm_src[i].actor, gbm_src[i].unit, gbm_src[i].id))) free_i = i;
    }
    float p[3];
    if (free_i < 0 || !gbm_mpos(a, p)) return;
    struct Enemy *foe = NULL;
    if (body) {
        for (int i = 0; i < enemy_count && !foe; i++)
            if (enemies[i].actor == a && enemies[i].mine && !enemies[i].following) foe = &enemies[i];
    } else {
        foe = gbm_foe(p, 12.0f);
    }
    if (!foe) return;
    struct GbmSrc *s = &gbm_src[free_i];
    memset(s, 0, sizeof *s);
    s->actor = a, s->unit = u, s->id = id, s->hash = foe->hash, s->kind = body ? 1 : 0, s->body = foe->actor;
}
static bool gbm_src_ok(const struct GbmSrc *s) {
    if (!s->actor || !gbm_live(s->actor, s->unit, s->id) || !in_window(s->body) || LD8(s->body + PROC_STATE) == 3) return false;
    struct Enemy *e = gbm_enemy_by_hash(s->hash);
    return e && e->actor == s->body && e->mine && !e->following;
}
static void gbm_aim_send(struct GbmSrc *s, uint32_t area, uint8_t what, const float org[3], const float end[3], uint64_t now) {
    CoopBeam e = {s->hash, area, what, s->kind, -1, 0, {0}, {0}, 0};
    float bp[3];
    if (!gbm_mpos(s->body, bp)) return;
    if (what == COOP_BEAM_AIM) {
        for (int k = 0; k < 3; k++) e.pos[k] = org[k] - bp[k];
        gbm_aim_at_point(end, 5.0f, &e);
    }
    bool ok = coop_beam_ok(&e) && coop_net_send_event(COOP_EV_BEAM, &e, sizeof e);
    if (ok && what == COOP_BEAM_AIM) gbm_aims_sent++;
    bool change = what != COOP_BEAM_AIM || !s->last.what || s->last.target != e.target;
    static unsigned said;
    if (change && said++ < 80)
        LOG("[coop] beams: laser of %llx (Guardian %u) %s%s%d: %s\n", (unsigned long long)s->actor, s->hash,
            what == COOP_BEAM_AIM ? "on player " : "off", what == COOP_BEAM_AIM ? "" : " ",
            what == COOP_BEAM_AIM ? e.target : 0, ok ? "sent" : "NOT sent");
    s->last = e, s->sent_ns = now;
}
static void gbm_lasers_owner(uint32_t area, uint64_t now, bool scan, uint64_t pa) {
    if (scan && now >= gbm_src_scan_ns) {
        gbm_src_scan_ns = now + 1000000000ull;
        proj_ring(pa, gbm_src_seen, NULL);
    }
    for (int i = 0; i < GBM_LASERS; i++) {
        struct GbmSrc *s = &gbm_src[i];
        if (!s->actor) continue;
        if (!gbm_src_ok(s)) {
            if (s->on) {
                CoopBeam e = {s->hash, area, COOP_BEAM_AIM_END, s->kind, -1, 0, {0}, {0}, 0};
                if (coop_beam_ok(&e)) coop_net_send_event(COOP_EV_BEAM, &e, sizeof e);
            }
            memset(s, 0, sizeof *s);
            continue;
        }
        if (!s->action || LD64(s->action) != G(GBM_VT_AIM_BEAM) || LD64(s->action + 8) != s->actor) {
            s->action = 0;
            if (now < s->next_find_ns) continue;
            s->action = cwp_find_ai(s->actor, G(GBM_VT_AIM_BEAM));
            s->next_find_ns = now + 5000000000ull;
            if (!s->action) continue;
            static unsigned said;
            if (said++ < 20)
                LOG("[coop] beams: %s %llx (Guardian %u) aims with GuardianAimBeam %llx\n", s->kind ? "body" : "cannon",
                    (unsigned long long)s->actor, s->hash, (unsigned long long)s->action);
        }
        uint64_t fx = avx_live(s->action + GBM_AIMB_LASER_H);
        uint32_t tick = LD32(s->action + GBM_AIMB_TICK);
        if (tick != s->tick) s->tick = tick, s->tick_ns = now;
        bool on = fx && now - s->tick_ns < 120000000ull;
        if (on) {
            float len = LDF32(fx + 0x110);
            float org[3] = {LDF32(fx + 0xcc), LDF32(fx + 0xdc), LDF32(fx + 0xec)};
            float end[3] = {LDF32(s->action + GBM_AIMB_END), LDF32(s->action + GBM_AIMB_END + 4), LDF32(s->action + GBM_AIMB_END + 8)};
            if (!(isfinite(len) && len > 0 && len < 1000.0f)) on = false;
            for (int k = 0; k < 3 && on; k++) on = isfinite(org[k]) && isfinite(end[k]);
            float bp[3];
            if (on) on = gbm_mpos(s->body, bp) && proj_dist3(org, bp) <= 30.0f;
            if (on) {
                CoopBeam probe = {0};
                gbm_aim_at_point(end, 5.0f, &probe);
                bool moved = !s->on || probe.target != s->last.target ||
                             fabsf(probe.aim[0] - s->last.aim[0]) + fabsf(probe.aim[1] - s->last.aim[1]) +
                                     fabsf(probe.aim[2] - s->last.aim[2]) > 0.5f;
                if ((moved && now - s->sent_ns >= GBM_AIM_GAP_NS) || !s->on || now - s->sent_ns >= GBM_AIM_KEEP_NS)
                    gbm_aim_send(s, area, COOP_BEAM_AIM, org, end, now);
                s->on = true;
                gbm_hot_ns = now;
                continue;
            }
        }
        if (s->on) {
            float z[3] = {0};
            gbm_aim_send(s, area, COOP_BEAM_AIM_END, z, z, now);
            memset(&s->last, 0, sizeof s->last);
            s->on = false;
        }
    }
}

// ======== followers: lasers drawn from our copy
static struct GbmView {
    uint32_t hash;
    uint8_t kind;
    int8_t target;
    float org_off[3], aim[3];
    uint64_t emitter, unit;  // our copy's cannon (or body)
    uint32_t id;
    uint64_t h_laser, h_target, h_snd, h_tmp;  // guest handles (16 bytes each)
    uint64_t last_ns, retry_ns, find_ns;
    bool on;
    float end[3];
} gbm_view[GBM_LASERS];
struct GbmFind { float at[3]; float best; uint64_t a, u; };
static void gbm_cannon_seen(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    struct GbmFind *f = ctx;
    float p[3];
    if (strncmp(nm, "GuardianBeamCannon", 18) || !gbm_mpos(a, p)) return;
    float d = proj_dist3(p, f->at);
    if (d < f->best) f->best = d, f->a = a, f->u = u;
}
static void gbm_view_clear_handles(struct GbmView *v) {
    if (!v->h_laser) return;
    memset((void *)(uintptr_t)v->h_laser, 0, 16), memset((void *)(uintptr_t)v->h_target, 0, 16);
    memset((void *)(uintptr_t)v->h_snd, 0, 16);
}
static void gbm_view_stop(Cpu *c, struct GbmView *v, bool end_fx) {
    if (!v->on) return;
    if (avx_live(v->h_laser)) gbm_call1(c, GBM_A_FX_KILL, v->h_laser);
    if (avx_live(v->h_target)) gbm_call1(c, GBM_A_FX_KILL, v->h_target);
    if (v->h_snd && LD64(v->h_snd)) gbm_call1(c, GBM_A_SND_STOP, v->h_snd);
    if (end_fx && gbm_live(v->emitter, v->unit, v->id) && proj_ready) {
        uint64_t fx = gbm_emit(c, GBM_A_FX_EMIT, v->emitter, gbm_keys + 0x20, v->h_tmp);
        if (fx) gbm_fx_pos(fx, v->end);
        if (gbm_sound_on()) gbm_emit(c, GBM_A_SND_EMIT, v->emitter, gbm_keys + 0x50, v->h_tmp);
    }
    gbm_view_clear_handles(v);
    v->on = false;
    static unsigned said;
    if (said++ < 80) LOG("[coop] beams: shown laser of Guardian %u ended\n", v->hash);
}
static struct GbmView *gbm_view_for(uint32_t hash, bool make) {
    struct GbmView *fr = NULL;
    for (int i = 0; i < GBM_LASERS; i++) {
        if (gbm_view[i].hash == hash && (gbm_view[i].on || gbm_view[i].last_ns)) return &gbm_view[i];
        if (!fr && !gbm_view[i].on && !gbm_view[i].last_ns) fr = &gbm_view[i];
    }
    if (!make || !fr) return NULL;
    if (!fr->h_laser) {
        fr->h_laser = (uint64_t)(uintptr_t)hle_alloc(16), fr->h_target = (uint64_t)(uintptr_t)hle_alloc(16);
        fr->h_snd = (uint64_t)(uintptr_t)hle_alloc(16), fr->h_tmp = (uint64_t)(uintptr_t)hle_alloc(16);
        if (!fr->h_laser || !fr->h_target || !fr->h_snd || !fr->h_tmp) { fr->h_laser = 0; return NULL; }
        memset((void *)(uintptr_t)fr->h_laser, 0, 16), memset((void *)(uintptr_t)fr->h_target, 0, 16);
        memset((void *)(uintptr_t)fr->h_snd, 0, 16), memset((void *)(uintptr_t)fr->h_tmp, 0, 16);
    }
    fr->hash = hash;
    return fr;
}
// Each frame: every shown laser from our copy's emitter to the player it is on.
static void gbm_lasers_view(Cpu *c, uint64_t pa, uint64_t now) {
    for (int i = 0; i < GBM_LASERS; i++) {
        struct GbmView *v = &gbm_view[i];
        if (!v->last_ns && !v->on) continue;
        struct Enemy *e = gbm_enemy_by_hash(v->hash);
        bool keep = now - v->last_ns < GBM_AIM_TIMEOUT_NS && e && e->actor && e->following && enemy_alive(e);
        float bp[3] = {0}, org[3], tgt[3];
        CoopBeam q = {0};
        q.target = v->target;
        memcpy(q.aim, v->aim, 12);
        if (keep) {
            keep = gbm_mpos(e->actor, bp);
            for (int k = 0; k < 3; k++) org[k] = bp[k] + v->org_off[k];
            keep = keep && gbm_resolve(&q, tgt);
        }
        if (keep && !gbm_live(v->emitter, v->unit, v->id)) {
            v->emitter = 0;
            if (v->kind == 1) {
                v->emitter = e->actor, v->unit = LD64(e->actor + PROC_UNIT), v->id = LD32(e->actor + PROC_ID);
            } else if (now >= v->find_ns) {
                v->find_ns = now + 500000000ull;  // (the ring is not walked every frame for a cannon that is not there)
                struct GbmFind f = {{bp[0], bp[1], bp[2]}, 12.0f, 0, 0};
                proj_ring(pa, gbm_cannon_seen, &f);
                if (f.a) v->emitter = f.a, v->unit = f.u, v->id = LD32(f.a + PROC_ID);
            }
            if (v->on) {  // (a new emitter: its effects start again)
                gbm_view_clear_handles(v);
                v->on = false;
            }
            keep = v->emitter != 0;
        }
        if (!keep) {
            if (v->on && !(e && e->actor)) gbm_view_clear_handles(v), v->on = false;  // (its copy is gone: so are its effects)
            else gbm_view_stop(c, v, false);
            if (!v->on) v->last_ns = 0, v->hash = 0, v->emitter = 0;
            continue;
        }
        float d[3] = {tgt[0] - org[0], tgt[1] - org[1], tgt[2] - org[2]};
        float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!(len > 0.2f && len < 300.0f)) continue;
        for (int k = 0; k < 3; k++) d[k] /= len;
        memcpy(v->end, tgt, 12);
        uint64_t fl = v->on ? avx_live(v->h_laser) : 0, ft = v->on ? avx_live(v->h_target) : 0;
        if (!v->on) {
            ft = gbm_emit(c, GBM_A_FX_EMIT, v->emitter, gbm_keys + 0x10, v->h_target);
            fl = gbm_emit(c, GBM_A_FX_EMIT, v->emitter, gbm_keys, v->h_laser);
            if (gbm_sound_on()) gbm_emit(c, GBM_A_SND_EMIT, v->emitter, gbm_keys + 0x30, v->h_snd);
            v->on = true;
            gbm_aims_shown++;
            static unsigned said;
            if (said++ < 80)
                LOG("[coop] beams: showing the laser of Guardian %u on player %d (%.1f m; effects laser %s, target %s)\n",
                    v->hash, v->target, len, fl ? "ok" : "MISSING", ft ? "ok" : "MISSING");
        } else if ((!fl || !ft) && now >= v->retry_ns) {  // (the reference's run 1: an emit now and then gave no effect: again)
            v->retry_ns = now + 250000000ull;
            if (!ft) ft = gbm_emit(c, GBM_A_FX_EMIT, v->emitter, gbm_keys + 0x10, v->h_target);
            if (!fl) fl = gbm_emit(c, GBM_A_FX_EMIT, v->emitter, gbm_keys, v->h_laser);
            static unsigned said;
            if (said++ < 20)
                LOG("[coop] beams: laser effects emitted again: laser %s, target %s\n", fl ? "ok" : "MISSING", ft ? "ok" : "MISSING");
        }
        if (fl) {
            float m[12];
            gbm_basis(d, org, m);
            static const float one[3] = {1, 1, 1};
            const float size[2] = {1.0f, len};
            memcpy((void *)(uintptr_t)(fl + 0xb4), one, 12);
            memcpy((void *)(uintptr_t)(fl + 0xc0), m, sizeof m);
            memcpy((void *)(uintptr_t)(fl + 0x10c), size, sizeof size);
            ST32(fl + 0x180, LD32(fl + 0x180) | 0x408);
        }
        if (ft) gbm_fx_pos(ft, tgt);
    }
}

// ======== followers: our copies stay quiet
// (the reference's test_beams run 1: a red laser from the host's copy to the HOST's Link while the owner's went to the
// guest's avatar: the copy's body has its AI off, but its GuardianBeamCannon part is its own actor whose AI still aims at
// our Link. Its laser effects are killed here each time they start (the calc then skips them: the handle is stale), and a
// beam we did not create that starts at a copy is deleted: only the owner's beams count.)
static struct { uint64_t actor, unit, action, next_find_ns; uint32_t id; } gbm_copy[GBM_LASERS];
static uint64_t gbm_copy_scan_ns;
static void gbm_copy_seen(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    (void)ctx;
    float p[3];
    if ((!gbm_guardian_name(nm) && strncmp(nm, "GuardianBeamCannon", 18)) || !gbm_mpos(a, p)) return;
    if (!gbm_copy_near(p, 12.0f)) return;
    uint32_t id = LD32(a + PROC_ID);
    int free_i = -1;
    for (int i = 0; i < GBM_LASERS; i++) {
        if (gbm_copy[i].actor == a && gbm_copy[i].id == id) return;
        if (free_i < 0 && (!gbm_copy[i].actor || !gbm_live(gbm_copy[i].actor, gbm_copy[i].unit, gbm_copy[i].id))) free_i = i;
    }
    if (free_i < 0) return;
    memset(&gbm_copy[free_i], 0, sizeof gbm_copy[free_i]);
    gbm_copy[free_i].actor = a, gbm_copy[free_i].unit = u, gbm_copy[free_i].id = id;
}
struct GbmDel { uint64_t a[4]; uint32_t id[4]; int n; };
static void gbm_copy_shot_seen(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    (void)u;
    struct GbmDel *del = ctx;
    int k = gbm_kind(nm);
    float p[3];
    if (k < 0 || !gbm_kind_on(k) || gbm_made(LD32(a + PROC_ID)) || del->n >= 4 || !gbm_mpos(a, p)) return;
    struct Enemy *cp = gbm_copy_near(p, GBM_FOE_M);
    if (!cp || gbm_foe(p, GBM_FOE_M)) return;  // (near a Guardian we run too: may be its own)
    del->a[del->n] = a, del->id[del->n++] = LD32(a + PROC_ID);
    static unsigned said;
    if (said++ < 20)
        LOG("[coop] beams: our copy of %s %u fired a beam of its own at %.1f %.1f %.1f: deleting it\n", cp->name, cp->hash, p[0], p[1], p[2]);
}
static void gbm_copies_quiet(Cpu *c, uint64_t pa, const float me[3], uint64_t now, bool walk_now) {
    if (!gbm_quiet_on()) return;
    if (!gbm_near(me, false)) { memset(gbm_copy, 0, sizeof gbm_copy); return; }
    if (walk_now) {
        struct GbmDel del = {{0}, {0}, 0};
        proj_ring(pa, gbm_copy_shot_seen, &del);
        for (int i = 0; i < del.n; i++) {  // (deleted after the walk, not inside it)
            if (!in_window(del.a[i]) || LD32(del.a[i] + PROC_ID) != del.id[i] || LD8(del.a[i] + PROC_STATE) == 3 || proj_hold()) continue;
            despawn_now(c, del.a[i]);
            gbm_copy_dels++;
        }
    }
    if (now >= gbm_copy_scan_ns) {
        gbm_copy_scan_ns = now + 1000000000ull;
        proj_ring(pa, gbm_copy_seen, NULL);
    }
    for (int i = 0; i < GBM_LASERS; i++) {
        if (!gbm_copy[i].actor) continue;
        if (!gbm_live(gbm_copy[i].actor, gbm_copy[i].unit, gbm_copy[i].id)) { memset(&gbm_copy[i], 0, sizeof gbm_copy[i]); continue; }
        uint64_t act = gbm_copy[i].action;
        if (!act || LD64(act) != G(GBM_VT_AIM_BEAM) || LD64(act + 8) != gbm_copy[i].actor) {
            gbm_copy[i].action = 0;
            if (now < gbm_copy[i].next_find_ns) continue;
            gbm_copy[i].next_find_ns = now + 5000000000ull;
            if (!(act = cwp_find_ai(gbm_copy[i].actor, G(GBM_VT_AIM_BEAM)))) continue;
            gbm_copy[i].action = act;
        }
        bool killed = false;
        if (avx_live(act + GBM_AIMB_LASER_H)) gbm_call1(c, GBM_A_FX_KILL, act + GBM_AIMB_LASER_H), killed = true;
        if (avx_live(act + GBM_AIMB_TARGET_H)) gbm_call1(c, GBM_A_FX_KILL, act + GBM_AIMB_TARGET_H), killed = true;
        if (killed) {
            gbm_copy_kills++;
            static unsigned said;
            if (said++ < 20)
                LOG("[coop] beams: our copy's own laser (%llx) put out (%d so far)\n", (unsigned long long)gbm_copy[i].actor, gbm_copy_kills);
        }
    }
}

// ======== followers: a beam shot created here
static void gbm_shot_show(Cpu *c, const CoopBeam *e) {
    float tgt[3];
    if (!gbm_resolve(e, tgt)) {
        LOG("[coop] beams: a beam at player %d, who is not here: not shown\n", e->target);
        return;
    }
    float p[3] = {e->pos[0], e->pos[1], e->pos[2]};
    float d[3] = {tgt[0] - p[0], tgt[1] - p[1], tgt[2] - p[2]};
    float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(len > 0.3f && len < 400.0f)) return;
    for (int k = 0; k < 3; k++) d[k] /= len;
    // start outside our copy of the Guardian (the beam has no shooter here and would burst on the copy's body)
    struct Enemy *foe = gbm_enemy_by_hash(e->hash);
    float t0 = 0, bc[3];
    if (foe && foe->actor && gbm_mpos(foe->actor, bc)) {
        bc[1] += 2.5f;
        float w[3] = {bc[0] - p[0], bc[1] - p[1], bc[2] - p[2]};
        float tc = w[0] * d[0] + w[1] * d[1] + w[2] * d[2], w2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
        float h2 = GBM_COPY_R * GBM_COPY_R - (w2 - tc * tc);  // (ray-sphere: exit at tc + sqrt(h2))
        if (h2 > 0) t0 = tc + sqrtf(h2);
        if (t0 < 0) t0 = 0;
        if (t0 > len - 1.5f) t0 = len - 1.5f > 0 ? len - 1.5f : 0;
    }
    float s[3] = {p[0] + d[0] * t0, p[1] + d[1] * t0, p[2] + d[2] * t0}, m[12];
    gbm_basis(d, s, m);
    uint64_t t_start = plat_now_ns();
    uint64_t a = runes_spawn_mtx(c, gbm_kind_names[e->kind], m);
    spawn_spent_ns += plat_now_ns() - t_start;
    if (a) {
        gbm_made_ids[gbm_made_n++ % 32] = LD32(a + PROC_ID);
        gbm_shots_shown++;
    }
    static unsigned said;
    if (said++ < 80)
        LOG("[coop] beams: %s of Guardian %u at player %d, %.1f m (start pushed %.1f m): %s\n", gbm_kind_names[e->kind], e->hash,
            e->target, len - t0, t0, a ? "created" : "NOT created");
}

static struct { CoopBeam e; uint64_t ns; } gbm_pend[GBM_PEND];
static int gbm_pend_n;

// COOP_EV_BEAM from another player (game thread, the event dispatch)
static void gbm_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)origin;
    if (type != COOP_EV_BEAM || len != (int)sizeof(CoopBeam) || !gbm_on() || !gbm_code_ok()) return;
    CoopBeam e;
    memcpy(&e, data, sizeof e);
    if (!coop_beam_ok(&e)) {
        LOG("[coop] beams: bad event dropped\n");
        return;
    }
    if (!proj_ready || !proj_pinfo() || local_area() != e.area) return;
    struct Enemy *foe = gbm_enemy_by_hash(e.hash);
    if (foe && foe->mine && !foe->following) return;  // (we run that Guardian: ours is the real one)
    if (e.what == COOP_BEAM_SHOT) {
        if (!gbm_kind_on(e.kind) || !foe || !foe->actor) return;  // (a shot needs its Guardian here)
        struct GbmView *v = gbm_view_for(e.hash, false);
        if (v && gbm_mem()) gbm_view_stop(c, v, true), v->last_ns = 0, v->hash = 0;
        float me[3];
        drop_me(me);
        if (proj_dist3(me, e.pos) > 250.0f) return;
        // Each shown shot creates an actor: rate-limited, so a flood of events cannot pile them up. Real Guardians fire
        // every few seconds: at most one shot per Guardian per 0.4 s and six a second in all.
        static struct { uint32_t hash; uint64_t ns; } last_shot[16];
        static uint64_t window_ns;
        static int window_n;
        uint64_t now = plat_now_ns();
        int slot = -1, oldest = 0;
        for (int i = 0; i < 16; i++) {
            if (last_shot[i].hash == e.hash) { slot = i; break; }
            if (last_shot[i].ns < last_shot[oldest].ns) oldest = i;
        }
        if (slot >= 0 && now - last_shot[slot].ns < 400000000ull) return;
        if (now - window_ns > 1000000000ull) window_ns = now, window_n = 0;
        if (window_n >= 6) return;
        window_n++;
        if (slot < 0) slot = oldest;
        last_shot[slot].hash = e.hash, last_shot[slot].ns = now;
        if (gbm_pend_n >= GBM_PEND) memmove(&gbm_pend[0], &gbm_pend[1], sizeof gbm_pend[0] * (GBM_PEND - 1)), gbm_pend_n--;
        gbm_pend[gbm_pend_n].e = e, gbm_pend[gbm_pend_n++].ns = now;
        return;
    }
    if (!gbm_laser_on() || !gbm_mem()) return;
    if (e.what == COOP_BEAM_AIM_END) {
        struct GbmView *v = gbm_view_for(e.hash, false);
        if (v) gbm_view_stop(c, v, true), v->last_ns = 0, v->hash = 0;
        return;
    }
    if (!foe || !foe->actor || !foe->following) return;  // (no copy here to draw it from)
    for (int k = 0; k < 3; k++)
        if (fabsf(e.pos[k]) > 60.0f) return;  // (the laser starts at the Guardian: a bad peer's far point is dropped)
    struct GbmView *v = gbm_view_for(e.hash, true);
    if (!v) return;
    if (v->on && v->kind != e.kind) gbm_view_stop(c, v, false), v->emitter = 0;
    v->kind = e.kind, v->target = e.target;
    memcpy(v->org_off, e.pos, 12), memcpy(v->aim, e.aim, 12);
    v->last_ns = plat_now_ns();
}

static void gbm_forget(void) {  // (a load / an area change: the actors and their effects are gone, nothing is touched)
    for (int i = 0; i < GBM_LASERS; i++) {
        gbm_view_clear_handles(&gbm_view[i]);
        gbm_view[i].on = false, gbm_view[i].last_ns = gbm_view[i].find_ns = 0, gbm_view[i].hash = 0, gbm_view[i].emitter = 0;
    }
    memset(gbm_src, 0, sizeof gbm_src), memset(gbm_copy, 0, sizeof gbm_copy), memset(gbm_fl, 0, sizeof gbm_fl);
    memset(gbm_made_ids, 0, sizeof gbm_made_ids);
    gbm_pend_n = 0, gbm_hot_ns = 0;
}

// Every frame with a world up (net_frame, after shots_frame: the avatars are the targets). pinfo: the player info.
static void gbm_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    if (!gbm_on() || !gbm_code_ok()) return;
    static uint32_t epoch_seen;
    uint64_t now = plat_now_ns();
    bool ready = proj_tick();
    if (epoch_seen != proj_epoch) epoch_seen = proj_epoch, gbm_forget();
    if (!ready) return;
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa) || !gbm_mem()) return;
    static unsigned frame;
    frame++;
    // beam shots received: one made a frame, once the world allows it
    while (gbm_pend_n > 0 && now - gbm_pend[0].ns > 1000000000ull)  // (older than a second: the shot is over)
        memmove(&gbm_pend[0], &gbm_pend[1], sizeof gbm_pend[0] * (GBM_PEND - 1)), gbm_pend_n--;
    if (gbm_pend_n > 0 && !proj_hold() && spawn_turn() && now - proj_gap_ns >= PROJ_GAP_NS) {
        CoopBeam e = gbm_pend[0].e;
        memmove(&gbm_pend[0], &gbm_pend[1], sizeof gbm_pend[0] * (GBM_PEND - 1)), gbm_pend_n--;
        proj_gap_ns = now;
        gbm_shot_show(c, &e);
    }
    bool copies = gbm_near(me, false);
    if (copies) gbm_copies_quiet(c, pa, me, now, frame % 2 == 0);
    if (gbm_laser_on()) gbm_lasers_view(c, pa, now);
    if (!coop_net_players(3.0)) return;  // (nobody else here: nothing to send)
    uint32_t area = local_area();
    if (!area) return;
    if (!gbm_near(me, true)) {
        for (int i = 0; i < GBM_LASERS; i++) {
            if (gbm_src[i].on) {
                float z[3] = {0};
                gbm_aim_send(&gbm_src[i], area, COOP_BEAM_AIM_END, z, z, now);
            }
            memset(&gbm_src[i], 0, sizeof gbm_src[i]);
        }
        return;
    }
    bool hot = gbm_hot_ns && now - gbm_hot_ns < GBM_HOT_NS;
    if (hot || frame % 4 == 0) {
        struct GbmScan sc = {area, now};
        proj_ring(pa, gbm_shot_seen, &sc);
    }
    if (gbm_laser_on()) gbm_lasers_owner(area, now, true, pa);
    if (frame % 600 == 0 && (gbm_shots_sent || gbm_shots_shown || gbm_aims_sent || gbm_aims_shown || gbm_copy_kills || gbm_copy_dels))
        LOG("[coop] beams: shots sent %d shown %d, lasers sent %d shown %d, copies: %d lasers put out, %d beams deleted\n",
            gbm_shots_sent, gbm_shots_shown, gbm_aims_sent, gbm_aims_shown, gbm_copy_kills, gbm_copy_dels);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void gbm_not_in_world(void) {
    gbm_forget();
}

// (coop_reset: the game rebooted, its actors and guest memory are gone: nothing is touched)
static void gbm_reset(void) {
    memset(gbm_view, 0, sizeof gbm_view);
    memset(gbm_src, 0, sizeof gbm_src), memset(gbm_copy, 0, sizeof gbm_copy), memset(gbm_fl, 0, sizeof gbm_fl);
    memset(gbm_made_ids, 0, sizeof gbm_made_ids);
    memset(gbm_foe_sent, 0, sizeof gbm_foe_sent);
    gbm_pend_n = 0, gbm_hot_ns = gbm_src_scan_ns = gbm_copy_scan_ns = 0, gbm_keys = 0, gbm_made_n = 0;
}
