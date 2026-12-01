// Part of runtime/coop.c (included there after coop_spawned.inc, same translation unit): the other players are solid, and so are
// their horses. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/objects.inc (collide_on, collide_state_off, collide_frame, hcol, horse_body_frame, the
// RAFTRIDER claim rule, raft_shared_ride), looks.inc (looks_rb_is_avatar_body: not needed here, no name tag ray) and evcalm.inc
// (the avatars' bodies parked while an event holds our Link; our half of it is story_calm in coop_story.inc).
//
// Each other player's figure (fig[f]) gets a body of its own, a model-less actor made by the overlay (coop_overlay.c, version
// android-p6-1): Dm_CoopBody, one Keyframed capsule (r 0.4, from the feet to 1.9 m, layer EntityObject) and Dm_CoopHorseBody, the
// same lying along the horse (r 0.55, chest to rump at 1.25 m). Every frame (ccol_frame, from net_frame after the figures) the body
// is put on the figure with the game's RigidBody setTransform and given its velocity (a keyframed body that moves pushes our
// Link's controller smoothly: the same call coop_objects.inc makes for a shared object), or parked 60 m under it while it must
// not collide. The state is per figure (CcolBody ccol_b[f], ccol_h[f]); the reference has one set per swapped context.
// A body is parked (never deleted for it) when: the switches say so; the other player's state is older than 0.5 s; it jumped
// (a teleport, a respawn: 1 s; also when OUR Link jumped); it climbs, swims, glides, dives, rides, lies dead or is in a ragdoll
// (shapes far from a standing capsule); its figure is hidden (the entry effect of coop_entry.inc, a shared cutscene
// story_calm_hide); an event holds our Link (story_calm.held: the event walks him along its marks), he is taken into a shrine
// (ride_bring / ride_riding), is put beside the host (arrive), or is dead; our Cryonis block is under it (the body broke it).
// Two rules keep a body from pushing our Link into the ground or off a platform: (1) hysteresis: a body starts parked, and is
// switched on only when the two Links are apart; once they overlap again while it is off (a spawn, a teleport, an arrival) it
// stays off until they have been farther than ~1.3 m once (CcolBody.need_apart); one that is on and ends up deep inside our
// Link is parked too. (2) a body beside our Link (< 2.5 m) is off while the two Links do not move relative to each other (two
// standing still, or on an elevator or a raft together: nothing to push); it is on again as soon as they do.
// The body actors are made only when no load, event, menu or death is on (spawn_turn, one a frame), deleted likewise and never
// during those; a body whose figure left is parked at once and deleted when that is allowed. Nothing is touched while a menu
// stands the game's clock still or a save loads. Inert when the overlay has no body actors (coop_gear.txt), the code differs
// (objects_code) or the switches say so. No hooks: polling and guest calls on the game thread, nothing on the wire.
//
// Also here, for the files that decide who owns what: ccol_near_avatar (a body is right there: a copy pushed by it is not our
// player's move) and ccol_calm_off (that rule, and RAFTRIDER: a raft the other player's body is on belongs to its owner), and
// ccol_raft_shared (RAFTCALM, used by coop_pvp.inc's Korok Leaf wind: both players on one raft: the gust goes into the sail).
// SAVAGEWIND_COOP_COLLIDE=0: no avatar bodies; SAVAGEWIND_COOP_HORSECOLLIDE=0: no horse bodies; SAVAGEWIND_COOP_BODYLIFT=0: the
// avatar body on the ground (lifted 0.25 m by default: its round bottom scraped the ground and the partner's steps sounded
// like a rock); SAVAGEWIND_COOP_ICESAFE=0: bodies stay on beside our ice blocks; SAVAGEWIND_COOP_RAFTRIDER=0, _RAFTCALM=0.
// Not ported: the dev probes (coltrace, rbmove, nodrive).
#define CCOL_PARK_M 60.0f
#define CCOL_LIFT_M 0.25f
#define CCOL_BODY "Dm_CoopBody"
#define CCOL_HORSE "Dm_CoopHorseBody"
#define CCOL_STALE_S 0.5
#define CCOL_OFF_NS 1000000000ull
#define CCOL_STILL_NS 400000000ull
#define CCOL_STILL_MPS 0.8f      // the two Links move this much relative to each other: not still
#define CCOL_BESIDE_M 2.5f

typedef struct {
    Pup pup;                           // the body actor
    uint64_t rb, body, look_ns;        // its physics wrapper and havok body (looked for once a second)
    bool on, parked, need_apart, said;
    float last[3], sm[3], rs_last[3];  // (last place put, the smoothed target, the last received position)
    bool sm_have, rs_have, rel_have;
    float rel[3];                      // the figure's place relative to our Link last frame
    uint64_t last_ns, off_until_ns, moving_ns;
} CcolBody;
static CcolBody ccol_b[FIGURES], ccol_h[FIGURES];
static float ccol_me_last[3];
static bool ccol_me_have;
static uint64_t ccol_me_off_ns;
static unsigned ccol_said;
#define CCOL_LOG(...) do { if (ccol_said < 400) ccol_said++, LOG(__VA_ARGS__); } while (0)

static bool ccol_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_COLLIDE", &on); }
static bool ccol_horse_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_HORSECOLLIDE", &on); }
static bool ccol_pack(const char *name, int *cache) {  // (the overlay has the body actor: coop_gear.txt, looked up once)
    if (*cache < 0) {
        astree_names_load();
        *cache = in_table(gear_names, gear_count, name);
        if (!*cache && rt_coop_wanted()) LOG("[coop] collide: no %s in the overlay (rebuild it): no collision\n", name);
    }
    return *cache > 0;
}

// States where the other player's body is not a standing capsule (or moves on things our game does not have).
static bool ccol_state_off(int a) {
    switch (a) {
    case COOP_ANIM_CLIMB_WAIT: case COOP_ANIM_CLIMB: case COOP_ANIM_CLIMB_DOWN: case COOP_ANIM_CLIMB_LEFT: case COOP_ANIM_CLIMB_RIGHT:
    case COOP_ANIM_CLIMB_DASH: case COOP_ANIM_CLIMB_SLIP: case COOP_ANIM_CLIMB_JUMP: case COOP_ANIM_CLIMB_EDGE:
    case COOP_ANIM_CLIMB_TREE_TOP: case COOP_ANIM_CLIMB_TREE_ED: case COOP_ANIM_CLIMB_TREE_TURN:
    case COOP_ANIM_SWIM_WAIT: case COOP_ANIM_SWIM: case COOP_ANIM_SWIM_FAST: case COOP_ANIM_SWIM_DIE: case COOP_ANIM_SWIM_JUMP:
    case COOP_ANIM_SWIM_ATTACK: case COOP_ANIM_DIVE: case COOP_ANIM_WATERFALL: case COOP_ANIM_GLIDE:
    case COOP_ANIM_HORSE_WAIT: case COOP_ANIM_HORSE_RUN: case COOP_ANIM_HORSE_SOOTHE: case COOP_ANIM_HORSE_RODEO:
    case COOP_ANIM_HORSE_JUMP: case COOP_ANIM_HORSE_CRASH: case COOP_ANIM_HORSE_SLIP: case COOP_ANIM_HORSE_COURBETTE:
    case COOP_ANIM_HORSE_DEAD: case COOP_ANIM_HORSE_SPUR: case COOP_ANIM_CUT_HORSE: case COOP_ANIM_CUT_HORSE_CHARGE:
    case COOP_ANIM_LADDER_WAIT: case COOP_ANIM_LADDER_UP: case COOP_ANIM_LADDER_DOWN: case COOP_ANIM_LADDER_JUMP:
    case COOP_ANIM_LADDER_TO_CLIMB: case COOP_ANIM_WAKEBOARD: case COOP_ANIM_WAKEBOARD_AIR: case COOP_ANIM_MOUNT:
    case COOP_ANIM_DISMOUNT: case COOP_ANIM_DIE: case COOP_ANIM_MASTER_DEAD: case COOP_ANIM_WALL_OFF:
    case COOP_ANIM_WALL_OFF_SQUAT: case COOP_ANIM_GROUND_DOWN_WALL:
        return true;
    default:
        return false;
    }
}

// Our Cryonis block near p: the body touching it broke our real block while the other player stood on its copy (reference
// probe 2026-11-17). ICESAFE.
static bool ccol_ice_near(const float p[3]) {
    static int on = -1;
    if (!ice_mine_n || !cop_on("SAVAGEWIND_COOP_ICESAFE", &on)) return false;
    for (int i = 0; i < ice_mine_n; i++) {
        const RuneIce *b = &ice_mine[i];
        if (!in_window(b->actor)) continue;
        const float *m = (const float *)(uintptr_t)(b->actor + ACTOR_MTX);
        if (m[3] == 0 && m[7] == 0 && m[11] == 0) continue;  // (a pooled block without a position)
        float dx = p[0] - m[3], dz = p[2] - m[11], dy = p[1] - m[7];
        if (dx * dx + dz * dz < 2.5f * 2.5f && dy > -2.0f && dy < 6.0f) return true;
    }
    return false;
}

// Horizontal distance from p to the horse body's capsule axis (chest z 1.1 to rump z -0.8 in the horse's frame).
static float ccol_axis_dist(const float m[12], const float p[3]) {
    float a[3], b[3], ab[3], ap[3];
    for (int i = 0; i < 3; i++) a[i] = m[i * 4 + 3] + m[i * 4 + 2] * 1.1f, b[i] = m[i * 4 + 3] - m[i * 4 + 2] * 0.8f;
    for (int i = 0; i < 3; i++) ab[i] = b[i] - a[i], ap[i] = p[i] - a[i];
    float l2 = ab[0] * ab[0] + ab[2] * ab[2], t = l2 > 1e-4f ? (ap[0] * ab[0] + ap[2] * ab[2]) / l2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float dx = ap[0] - ab[0] * t, dz = ap[2] - ab[2] * t;
    return sqrtf(dx * dx + dz * dz);
}

// The body's wrapper and havok body: *(actor + 0x190) + 0x78 is the main body, its +0x18 the wrapper (back pointer at +0x78).
static bool ccol_find(CcolBody *b, const char *tag, uint64_t now) {
    if (b->rb && in_window(b->body) && LD64(b->rb + 0x78) == b->body && LD64(b->body) == G(A_RIGID_BODY_VT)) return true;
    b->rb = 0;
    if (now < b->look_ns) return false;
    b->look_ns = now + 1000000000ull;
    uint64_t pi = LD64(b->pup.o.actor + 0x190), body = in_window(pi) ? LD64(pi + 0x78) : 0;
    if (in_window(body) && LD64(body) == G(A_RIGID_BODY_VT)) {
        uint64_t rb = LD64(body + 0x18);
        if (in_window(rb) && LD64(rb + 0x78) == body) b->rb = rb, b->body = body;
    }
    if (b->rb) CCOL_LOG("[coop] %s: body %llx (actor %llx rb %llx, flags %08x)\n", tag, (unsigned long long)b->body,
                        (unsigned long long)b->pup.o.actor, (unsigned long long)b->rb, LD32(b->rb + RB_FLAGS));
    else if (!b->said) {
        b->said = true;
        CCOL_LOG("[coop] %s: %s has no body yet\n", tag, b->pup.name);
    }
    return b->rb != 0;
}

// Parks the body 60 m under `at` (a matrix: the figure's rotation), no velocity.
static void ccol_park(Cpu *c, CcolBody *b, const float at[12], const char *tag, const char *why) {
    static const float zero[3] = {0, 0, 0};
    const float *bp = (const float *)(uintptr_t)(b->body + 0x1a0);
    float pos[3] = {at[3], at[7], at[11]};
    if (!b->on && b->parked && obj_dist(bp, pos) > CCOL_PARK_M - 5.0f) return;  // (parked there: left alone)
    float m[12];
    memcpy(m, at, sizeof m);
    m[7] -= CCOL_PARK_M;
    if (LD32(b->rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, b->rb, false);
    obj_rb_transform(c, b->rb, m);
    obj_rb_linvel(c, b->rb, zero);
    if (b->on) CCOL_LOG("[coop] %s: off (%s)\n", tag, why ? why : "parked");
    b->on = false, b->parked = true;
}

// The body actor for `want`: made (parked 60 m down, when nothing is loading) or deleted (the same). True when it is up with a
// physics wrapper. `at` is where it would be made.
static bool ccol_ensure(Cpu *c, CcolBody *b, const char *name, const char *tag, bool want, bool quiet, uint64_t pinfo,
                        const float at[3], uint64_t now) {
    bool alive = owned_alive(&b->pup.o, pinfo);
    if (!alive) {
        uint64_t retry = b->pup.retry_frame;
        bool said = b->said;
        memset(b, 0, sizeof *b);
        b->pup.retry_frame = retry, b->said = said, b->need_apart = true;
        if (!want || quiet || !spawn_turn() || net_frames < b->pup.retry_frame) return false;
        float lo[3] = {at[0], at[1] - CCOL_PARK_M, at[2]};
        owned_set(&b->pup.o, spawn_now(c, name, lo), pinfo);
        b->pup.retry_frame = net_frames + (b->pup.o.actor ? 10 : 60);  // (a failing creation is not tried every frame)
        if (!b->pup.o.actor) return false;
        snprintf(b->pup.name, sizeof b->pup.name, "%s", name);
        CCOL_LOG("[coop] %s: body %s made\n", tag, name);
        return false;  // (its physics are there a frame or two later)
    }
    if (!want) {
        if (b->rb && b->body && b->on && !load_on && !share_paused()) {
            float m[12] = {1, 0, 0, b->last[0], 0, 1, 0, b->last[1], 0, 0, 1, b->last[2]};
            ccol_park(c, b, m, tag, "no figure");
        }
        if (!quiet) {
            despawn_now(c, b->pup.o.actor);
            CCOL_LOG("[coop] %s: body deleted\n", tag);
            memset(b, 0, sizeof *b);
        }
        return false;
    }
    return ccol_find(b, tag, now);
}

// Our Link's own state that keeps every body parked ("": none).
static const char *ccol_hold(uint64_t now, const float me[3]) {
    if (ccol_me_have && obj_dist(me, ccol_me_last) > 2.0f) ccol_me_off_ns = now + CCOL_OFF_NS;  // (a teleport, a respawn, an arrival)
    memcpy(ccol_me_last, me, 12), ccol_me_have = true;
    if (revive_holding()) return "our Link is dead";
    if (story_calm.held) return "an event holds our Link";  // (DEMOCALM: coop_story.inc; the event walks him along its marks)
    if (ride_bring.on || ride_riding) return "a shrine ride";
    if (arrive.armed && !coop_net_is_host()) return "we are put beside the host";
    if (now < ccol_me_off_ns) return "our Link jumped";
    return NULL;
}

// The hysteresis and the "still beside us" rule for one body. `d` is the horizontal distance of the overlap test, dy the height
// of our Link over the body; overlap / apart / inside / beside say how the two stand. Returns the reason to be parked, or NULL.
static const char *ccol_rules(CcolBody *b, const float pos[3], const float me[3], uint64_t now, bool overlap, bool apart, bool inside,
                              bool beside) {
    // relative motion: a Link and a body that keep their place relative to each other push nobody
    float rel[3] = {pos[0] - me[0], pos[1] - me[1], pos[2] - me[2]};
    if (!b->rel_have) b->moving_ns = now;
    else if (b->last_ns && now > b->last_ns + 5000000ull) {
        float dt = (float)(now - b->last_ns) / 1e9f;
        if (dt < 0.5f && obj_dist(rel, b->rel) / dt > CCOL_STILL_MPS) b->moving_ns = now;
    }
    memcpy(b->rel, rel, sizeof rel), b->rel_have = true;
    if (!b->on && overlap) b->need_apart = true;
    if (apart) b->need_apart = false;
    if (b->on && inside) {
        b->need_apart = true;
        return "inside our Link";
    }
    if (b->need_apart) return "overlaps us";
    if (beside && now - b->moving_ns > CCOL_STILL_NS) return "still beside us";
    return NULL;
}

static void ccol_figure(Cpu *c, int f, uint64_t pinfo, const float me[3], uint64_t now, bool quiet, bool hold_io, const char *hold) {
    static int body_pack = -1, horse_pack = -1;
    CcolBody *b = &ccol_b[f], *h = &ccol_h[f];
    struct HorseRx *hr = &horse_rx[f];
    bool fig_ok = fig[f].pid >= 0 && fig[f].avatar && fig[f].born && net_frames - fig[f].born >= 15 && owned_alive(&fig[f].o, pinfo);
    CoopState rs = {0};
    double age = 99;
    bool have = false;
    if (fig_ok) {
        coop_net_view(fig[f].pid);
        have = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
    }
    bool fresh = have && age <= CCOL_STALE_S;
    const float *am = fig_ok ? (const float *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX) : NULL;

    // ---- the avatar's body
    bool want = ccol_on() && fig_ok && ccol_pack(CCOL_BODY, &body_pack);
    bool up = ccol_ensure(c, b, CCOL_BODY, "collide", want, quiet, pinfo, fig[f].pos, now);
    if (up && want && !hold_io) {
        float pos[3] = {fig[f].pos[0], fig[f].pos[1], fig[f].pos[2]};
        float dt = b->last_ns && now > b->last_ns ? (float)((now - b->last_ns) / 1e9) : 0;
        if (!b->sm_have || obj_dist(b->sm, pos) > 1.5f) memcpy(b->sm, pos, 12), b->sm_have = true;
        else {
            float k = dt * 20 > 1 ? 1 : dt * 20;  // (the figure is put at each received place, 20 a second: the body glides)
            for (int i = 0; i < 3; i++) b->sm[i] += (pos[i] - b->sm[i]) * k;
        }
        float step = have && b->rs_have ? obj_dist(rs.pos, b->rs_last) : 0;
        if (have) memcpy(b->rs_last, rs.pos, 12), b->rs_have = true;
        if (step > 2.0f) b->off_until_ns = now + CCOL_OFF_NS;
        float dx = me[0] - pos[0], dz = me[2] - pos[2], dyy = me[1] - pos[1], d = sqrtf(dx * dx + dz * dz);
        bool overlap = d < 0.85f && dyy > -1.9f && dyy < 1.9f, apart = d > 1.3f || dyy < -2.2f || dyy > 2.2f;
        bool inside = d < 0.45f && dyy > -1.5f && dyy < 1.5f, beside = d < CCOL_BESIDE_M && fabsf(dyy) < 2.2f;
        const char *why = ccol_rules(b, pos, me, now, overlap, apart, inside, beside);
        bool hidden = am && am[7] < fig[f].pos[1] - 5.0f;  // (the entry effect or a shared cutscene put the figure out of sight)
        if (hold) why = hold;
        else if (!fresh) why = "stale";
        else if (ccol_state_off(rs.anim) || hr->riding || mt_rx[f].riding) why = "state";
        else if (rgf[f].w > 0.02f) why = "ragdoll";
        else if (hidden || entry_fig[f].parked || entry_fig[f].form_ns || entry_fig[f].gone_ns) why = "figure hidden";
        else if (now < b->off_until_ns) why = "jump";
        else if (ccol_ice_near(pos)) why = "on our ice block";
        float m[12], vel[3] = {0, 0, 0};
        memcpy(m, am, sizeof m);
        m[3] = b->sm[0], m[7] = b->sm[1], m[11] = b->sm[2];
        if (!why) {
            static int lift = -1;
            if (lift < 0) {
                cop_on("SAVAGEWIND_COOP_BODYLIFT", &lift);
                CCOL_LOG("[coop] collide: body lifted off the ground: %s\n", lift ? "on" : "off");
            }
            if (dt > 0.001f && dt < 0.2f)
                for (int i = 0; i < 3; i++) vel[i] = (b->sm[i] - b->last[i]) / dt;
            float sp = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
            if (sp > 12.0f) for (int i = 0; i < 3; i++) vel[i] *= 12.0f / sp;
            if (lift) m[7] += CCOL_LIFT_M;
            if (LD32(b->rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, b->rb, false);
            obj_rb_transform(c, b->rb, m);
            obj_rb_linvel(c, b->rb, vel);
            if (!b->on) CCOL_LOG("[coop] collide: player %d's body on at %.1f %.1f %.1f\n", fig[f].pid, pos[0], pos[1], pos[2]);
            b->on = true, b->parked = false;
        } else
            ccol_park(c, b, m, "collide", why);
        memcpy(b->last, b->sm, 12), b->last_ns = now;
    } else if (!up) {
        b->on = false;
    }

    // ---- the horse's body: the other player's horse puppet (coop_horse.inc), solid while it stands there
    bool hwant = ccol_horse_on() && fig_ok && owned_alive(&hr->p[0].o, pinfo) && hr->placed && hr->p[0].frames >= 6 &&
                 ccol_pack(CCOL_HORSE, &horse_pack);
    const float *hm = hwant ? (const float *)(uintptr_t)(hr->p[0].o.actor + ACTOR_MTX) : NULL;
    float hat[3] = {hm ? hm[3] : fig[f].pos[0], hm ? hm[7] : fig[f].pos[1], hm ? hm[11] : fig[f].pos[2]};
    bool hup = ccol_ensure(c, h, CCOL_HORSE, "horse collide", hwant, quiet, pinfo, hat, now);
    if (hup && hwant && !hold_io) {
        float m[12], pos[3] = {hm[3], hm[7], hm[11]}, hdt = h->last_ns && now > h->last_ns ? (float)((now - h->last_ns) / 1e9) : 0;
        memcpy(m, hm, sizeof m);
        if (h->sm_have && obj_dist(pos, h->last) > 3.0f) h->off_until_ns = now + CCOL_OFF_NS;
        h->sm_have = true;
        float dyy = me[1] - pos[1], d = ccol_axis_dist(m, me);
        bool overlap = d < 1.1f && dyy > -1.5f && dyy < 2.5f, apart = d > 1.6f || dyy < -1.8f || dyy > 2.8f;
        uint64_t ours = horse_tx.part[0].actor;
        if (ours && in_window(ours) && LD8(ours + PROC_STATE) != 3) {  // (our own horse: the same hysteresis)
            const float *om = (const float *)(uintptr_t)(ours + ACTOR_MTX);
            float op[3] = {om[3], om[7], om[11]}, od = ccol_axis_dist(m, op);
            if (od < 1.6f && fabsf(op[1] - pos[1]) < 2.0f) overlap = true;
            if (od < 2.1f && fabsf(op[1] - pos[1]) < 2.4f) apart = false;
        }
        bool inside = d < 0.6f && dyy > -1.2f && dyy < 2.0f, beside = d < CCOL_BESIDE_M && fabsf(dyy) < 2.5f;
        const char *why = ccol_rules(h, pos, me, now, overlap, apart, inside, beside);
        if (hold) why = hold;
        else if (!fresh) why = "stale";
        else if (now < h->off_until_ns) why = "jump";
        if (!why) {
            float vel[3] = {0, 0, 0};
            if (hdt > 0.001f && hdt < 0.2f)
                for (int i = 0; i < 3; i++) vel[i] = (pos[i] - h->last[i]) / hdt;
            float sp = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
            if (sp > 25.0f) for (int i = 0; i < 3; i++) vel[i] *= 25.0f / sp;
            if (LD32(h->rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, h->rb, false);
            obj_rb_transform(c, h->rb, m);
            obj_rb_linvel(c, h->rb, vel);
            if (!h->on) CCOL_LOG("[coop] horse collide: player %d's horse body on at %.1f %.1f %.1f\n", fig[f].pid, pos[0], pos[1], pos[2]);
            h->on = true, h->parked = false;
        } else
            ccol_park(c, h, m, "horse collide", why);
        memcpy(h->last, pos, 12), h->last_ns = now;
    } else if (!hup) {
        h->on = false;
    }
}

// Once a frame from net_frame, after the figures were placed (their matrices, armor, gear and horse puppets are this frame's).
static void ccol_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    if (!ccol_on() && !ccol_horse_on()) return;
    if (!objects_code() || !isfinite(me[0]) || !isfinite(me[1]) || !isfinite(me[2])) return;
    uint64_t now = plat_now_ns();
    // (no actor made or deleted while a scene loads, an event or a menu runs, our Link is dead or the world has just come up;
    // nothing written while a save loads or a menu stands the clock still)
    bool quiet = load_on || revive_holding() || framepace_in_event() || share_paused() || !share_in_world();
    bool hold_io = load_on || share_paused() || !share_in_world();
    const char *hold = ccol_hold(now, me);
    for (int f = 0; f < FIGURES; f++) ccol_figure(c, f, pinfo, me, now, quiet, hold_io, hold);
}

// A body of a figure is on and right at p (within r of its middle): what it pushes is not our player's move.
static bool ccol_near_avatar(const float p[3], float r) {
    for (int f = 0; f < FIGURES; f++) {
        if (!ccol_b[f].on || fig[f].pid < 0 || !fig[f].o.actor) continue;
        float a[3] = {fig[f].pos[0], fig[f].pos[1] + 0.9f, fig[f].pos[2]};
        if (obj_dist(p, a) < r) return true;
    }
    return false;
}

// coop_objects.inc: true when our copy of this object is not to be claimed now: another player's body pushes it (not our Link
// near it), or it is a raft their body is on (RAFTRIDER: the rider's weight and leaf move it; the copy's drift never does).
static bool ccol_calm_off(const char *name, const float pos[3], const float me[3], int owner) {
    static int raft = -1;
    if (ccol_near_avatar(pos, 1.8f) && obj_dist(pos, me) > 1.6f) return true;
    return strstr(name, "Raft") && cop_on("SAVAGEWIND_COOP_RAFTRIDER", &raft) && ccol_near_avatar(pos, 3.5f) &&
           (obj_dist(pos, me) > 3.5f || owner == 2);
}

// coop_pvp.inc: we and the other player both stand on the same shared raft: the Korok Leaf's gust goes into the sail, it does
// not knock us down (RAFTCALM; a two-game test of the reference, 2026-11-21).
static bool ccol_raft_shared(const float me[3], const float other[3]) {
    static int on = -1;
    if (!cop_on("SAVAGEWIND_COOP_RAFTCALM", &on)) return false;
    for (int i = 0; i < obj_n; i++) {
        const struct Obj *o = &objs[i];
        if (!o->body || !strstr(o->name, "Raft") || strstr(o->name, "Sail") || !in_window(o->body + 0x1a0)) continue;
        const float *p = (const float *)(uintptr_t)(o->body + 0x1a0);
        bool a = hypotf(me[0] - p[0], me[2] - p[2]) < 2.8f && me[1] - p[1] > -1.0f && me[1] - p[1] < 2.5f;
        bool b = hypotf(other[0] - p[0], other[2] - p[2]) < 2.8f && other[1] - p[1] > -1.0f && other[1] - p[1] < 2.5f;
        if (a && b) return true;
    }
    return false;
}

// (rt_coop_frame: no world: loading, or the title screen) and (coop_reset): the actors are gone, only the state is forgotten
// (a body actor that is still up - a scene that looked like a load for a moment - stays ours and is parked by the next frame)
// (a scene is loading but the figures and bodies may live on for a while: no solid body without its figure)
static void ccol_park_all(Cpu *c, uint64_t pinfo) {
    if (!in_window(pinfo) || load_on) return;
    for (int f = 0; f < FIGURES; f++) {
        CcolBody *two[2] = {&ccol_b[f], &ccol_h[f]};
        for (int k = 0; k < 2; k++) {
            CcolBody *b = two[k];
            if (!b->on || !b->rb || !owned_alive(&b->pup.o, pinfo) || !in_window(b->body) || LD64(b->rb + 0x78) != b->body) continue;
            float m[12] = {1, 0, 0, b->last[0], 0, 1, 0, b->last[1], 0, 0, 1, b->last[2]};
            ccol_park(c, b, m, "collide", "a scene is loading");
        }
    }
}
static void ccol_not_in_world(void) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    for (int f = 0; f < FIGURES; f++) {
        CcolBody *two[2] = {&ccol_b[f], &ccol_h[f]};
        for (int k = 0; k < 2; k++) {
            Pup keep = two[k]->pup;
            memset(two[k], 0, sizeof *two[k]);
            if (in_window(pinfo) && owned_alive(&keep.o, pinfo)) two[k]->pup = keep, two[k]->need_apart = true;
        }
    }
    ccol_me_have = false, ccol_me_off_ns = 0;
}
static void ccol_reset(void) {
    memset(ccol_b, 0, sizeof ccol_b), memset(ccol_h, 0, sizeof ccol_h);
    ccol_me_have = false, ccol_me_off_ns = 0, ccol_said = 0;
}
