// Part of runtime/coop.c (included there after coop_drops.inc, same translation unit): thrown weapons and the Master Sword's
// thrown beam seen in flight by the other players (the user's wish, 2026-12-01; not in the reference). Uses coop_arrows.inc's
// proj_* helpers (process ring, puppets, epochs) and effect helpers (proj_fx, avx_*), coop_drops.inc's drops[].
//
// Wire: COOP_EV_THROW_FLY 39 (CoopThrowFly, coop_net.h, validated there: coop_throw_fly_ok; protocol 102), reliable, relayed to
// everybody. SHOT: pose, velocity, spin (and a weapon's name) when it flies; the others reckon on from that. MOVE: sent at most 20
// times a second, when the flight differs from what they reckon (THROW_ERR_M, THROW_ERR_RAD). STOP: landed / gone / caught.
//  1. Weapons (SAVAGEWIND_COOP_THROWN=0: off). coop_drops.inc's drops_throw_watch sees our held weapon fly away (thrown_start).
//     The id is the id of the drop it becomes: the others show the weapon's puppet (Dm_CoopW_<..>; the one in the figure's hand is
//     taken over while it is still there) and, landed, keep it until the drop's copy exists (at most THROW_LAND_NS). The drop itself
//     is not sent while it flies (thrown_tracks). A boomerang is followed until it is back in the hand (caught).
//     In the hand it goes by itself: gear_read sends no weapon that is farther than 0.9 m from our bones.
//  2. The Master Sword's beam (SAVAGEWIND_COOP_SWORDBEAM=0: off): the game's actor "PlayerBeam" (no model; only our own Link's
//     throw makes one here: the other players' beams are puppets of another name). The others fly the overlay's emitter puppet
//     Dm_CoopFxBeam, which fires the beam's own keys "Body" (with a handle) and, at the STOP, "MasterBeamDisappear", with their
//     sounds. The emitter is deleted afterwards (a looping sound ends with it); one is made ahead while a figure holds the sword.
// Nothing here hurts anybody. Nothing is made or deleted in an event, a menu or a load; a load / area change drops every pointer.

#define THROW_TRACKS 6
#define THROW_FLIES 8
#define THROW_SPARE (THROW_FLIES - 1)  // the slot that gets the emitter made ahead
#define THROW_ERR_M 0.35f
#define THROW_ERR_RAD 0.9f
#define THROW_MAX_NS 12000000000ull
#define THROW_LAND_NS 2000000000ull
#define THROW_VANISH_NS 1200000000ull
#define THROW_KEEP_NS 5000000000ull
#define THROW_RANGE_M 150.0f
#define THROW_BEAM_NEW_M 40.0f
#define THROW_BEAM_ACTOR "PlayerBeam"
#define THROW_BEAM_PUP "Dm_CoopFxBeam"

static int thrown_c = -1, swordbeam_c = -1;
static bool thrown_on(void) { return proj_sw("SAVAGEWIND_COOP_THROWN", &thrown_c); }
static bool swordbeam_on(void) { return proj_sw("SAVAGEWIND_COOP_SWORDBEAM", &swordbeam_c); }

// ---- quaternions (x y z w) and 3x4 matrices
static void thr_q_norm(float q[4]) {
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!isfinite(l) || l < 1e-4f) { q[0] = q[1] = q[2] = 0, q[3] = 1; return; }
    for (int k = 0; k < 4; k++) q[k] /= l;
}
static bool thr_q_of(const float m[12], float q[4]) {
    float r[9];
    for (int k = 0; k < 3; k++) {  // (columns without scale)
        float x = m[k], y = m[4 + k], z = m[8 + k], l = sqrtf(x * x + y * y + z * z);
        if (!isfinite(l) || l < 1e-4f) return false;
        r[k] = x / l, r[3 + k] = y / l, r[6 + k] = z / l;
    }
    float t = r[0] + r[4] + r[8];
    if (t > 0) {
        float s = sqrtf(t + 1) * 2;
        q[3] = s / 4, q[0] = (r[7] - r[5]) / s, q[1] = (r[2] - r[6]) / s, q[2] = (r[3] - r[1]) / s;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        float s = sqrtf(1 + r[0] - r[4] - r[8]) * 2;
        q[3] = (r[7] - r[5]) / s, q[0] = s / 4, q[1] = (r[1] + r[3]) / s, q[2] = (r[2] + r[6]) / s;
    } else if (r[4] > r[8]) {
        float s = sqrtf(1 + r[4] - r[0] - r[8]) * 2;
        q[3] = (r[2] - r[6]) / s, q[0] = (r[1] + r[3]) / s, q[1] = s / 4, q[2] = (r[5] + r[7]) / s;
    } else {
        float s = sqrtf(1 + r[8] - r[0] - r[4]) * 2;
        q[3] = (r[3] - r[1]) / s, q[0] = (r[2] + r[6]) / s, q[1] = (r[5] + r[7]) / s, q[2] = s / 4;
    }
    thr_q_norm(q);
    return true;
}
static void thr_q_mtx(const float q[4], const float p[3], float m[12]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float v[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), p[0],
                   2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), p[1],
                   2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), p[2]};
    memcpy(m, v, sizeof v);
}
static void thr_q_mul(const float a[4], const float b[4], float o[4]) {
    float v[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                  a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    memcpy(o, v, sizeof v);
}
static float thr_q_angle(const float a[4], const float b[4]) {  // (radians between them)
    float d = fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
    return d >= 1 ? 0 : 2 * acosf(d);
}
static void thr_q_spin(float q[4], const float spin[3], float dt) {  // (turned on by spin rad/s about the world axes)
    float w = sqrtf(spin[0] * spin[0] + spin[1] * spin[1] + spin[2] * spin[2]), h = w * dt / 2;
    if (!(w > 1e-3f)) return;
    float s = sinf(h) / w, d[4] = {spin[0] * s, spin[1] * s, spin[2] * s, cosf(h)};
    thr_q_mul(d, q, q);
    thr_q_norm(q);
}
static void thr_spin_of(const float q0[4], const float q1[4], float dt, float spin[3]) {
    float inv[4] = {-q0[0], -q0[1], -q0[2], q0[3]}, d[4];
    thr_q_mul(q1, inv, d);
    if (d[3] < 0)
        for (int k = 0; k < 4; k++) d[k] = -d[k];
    float s = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), ang = 2 * atan2f(s, d[3]);
    for (int k = 0; k < 3; k++) {
        spin[k] = s > 1e-4f && dt > 1e-4f ? d[k] / s * ang / dt : 0;
        if (!isfinite(spin[k]) || fabsf(spin[k]) > 99.0f) spin[k] = 0;
    }
}

// ---- ours (sender)
typedef struct { uint64_t ns; float pos[3], q[4]; } ThrSample;
typedef struct { ThrSample s[3]; int n; } ThrRing;  // (s[0] the newest)
static bool thr_sample(ThrRing *r, uint64_t actor, uint64_t now) {  // (false: the same game frame again, or nothing readable)
    if (!in_window(actor) || !in_window(actor + ACTOR_MTX + 0x30) || (r->n && now - r->s[0].ns < 1000000ull)) return false;
    float m[12];
    memcpy(m, (const void *)(uintptr_t)(actor + ACTOR_MTX), sizeof m);
    ThrSample s = {.ns = now, .pos = {m[3], m[7], m[11]}};
    for (int k = 0; k < 3; k++)
        if (!isfinite(s.pos[k]) || fabsf(s.pos[k]) > 100000.0f) return false;
    if (!thr_q_of(m, s.q)) return false;
    if (r->n && now - r->s[0].ns > 250000000ull) r->n = 0;  // (a pause: no velocity across it)
    r->s[2] = r->s[1], r->s[1] = r->s[0], r->s[0] = s;
    if (r->n < 3) r->n++;
    return true;
}
static bool thr_motion(const ThrRing *r, float vel[3], float spin[3]) {
    if (r->n < 2) return false;
    const ThrSample *a = &r->s[r->n - 1], *b = &r->s[0];
    float dt = (float)((b->ns - a->ns) / 1e9);
    if (!(dt > 0.002f)) return false;
    for (int k = 0; k < 3; k++) vel[k] = (b->pos[k] - a->pos[k]) / dt;
    thr_spin_of(r->s[1].q, b->q, (float)((b->ns - r->s[1].ns) / 1e9), spin);
    return true;
}
static float thr_len(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

static struct ThrowTrack {
    uint64_t actor, unit;
    uint32_t pid, id, area;
    uint8_t what;  // COOP_THROW_*; 0: free
    bool sent, away;
    ThrRing ring;
    float sent_pos[3], sent_vel[3], sent_spin[3], sent_q[4], sent_g;
    uint64_t start_ns, sent_ns, still_ns;
    unsigned moves;
    char name[32];
} thr[THROW_TRACKS];
static ThrRing thr_watch;       // the weapon in our hand, sampled every frame: at a throw its motion is known at once
static uint64_t thr_watch_actor;
static uint32_t thr_beam_n;

static bool thr_alive(const struct ThrowTrack *t) {
    return in_window(t->actor) && in_window(t->unit) && LD32(t->unit + UNIT_ID) == t->pid && LD64(t->unit + UNIT_ACTOR) == t->actor &&
           LD8(t->actor + PROC_STATE) != 3;
}
static bool thr_send(struct ThrowTrack *t, int op, int stop, uint64_t now) {
    const ThrSample *s = &t->ring.s[0];
    CoopThrowFly e;
    memset(&e, 0, sizeof e);
    e.id = t->id, e.area = t->area, e.what = t->what, e.op = (uint8_t)op, e.stop = (uint8_t)stop;
    memcpy(e.pos, s->pos, 12);
    for (int k = 0; k < 4; k++) e.q[k] = (int16_t)lrintf(s->q[k] * 32767.0f);
    float vel[3] = {0, 0, 0}, spin[3] = {0, 0, 0}, g = 0;
    if (op != COOP_THROW_STOP) {
        if (!thr_motion(&t->ring, vel, spin)) return false;
        float l = thr_len(vel);
        if (!isfinite(l)) return false;
        if (l > 190.0f)
            for (int k = 0; k < 3; k++) vel[k] *= 190.0f / l;
        if (op == COOP_THROW_MOVE && t->what == COOP_THROW_WEAPON) {  // (how it falls: from its own speed since the last one)
            float dt = (float)((now - t->sent_ns) / 1e9);
            g = dt > 0.03f ? (vel[1] - t->sent_vel[1]) / dt : 0;
            if (!isfinite(g) || g > 0) g = 0;
            if (g < -15.0f) g = -15.0f;
        }
        if (op == COOP_THROW_SHOT) snprintf(e.name, sizeof e.name, "%s", t->what == COOP_THROW_WEAPON ? t->name : "");
    }
    memcpy(e.vel, vel, 12), memcpy(e.spin, spin, 12), e.gravity = g;
    bool ok = coop_throw_fly_ok(&e) && coop_net_send_event(COOP_EV_THROW_FLY, &e, sizeof e);
    if (op == COOP_THROW_MOVE) t->moves++;
    memcpy(t->sent_pos, s->pos, 12), memcpy(t->sent_q, s->q, 16), memcpy(t->sent_vel, vel, 12), memcpy(t->sent_spin, spin, 12);
    t->sent_g = g, t->sent_ns = now;
    static unsigned said;
    if (op != COOP_THROW_MOVE && said++ < 120) {
        static const char *const stops[] = {"landed", "gone", "caught"};
        LOG("[coop] thrown: our %s (id %08x) %s at %.1f %.1f %.1f, %.1f m/s, spin %.1f rad/s, %u corrections: %s\n", t->name, t->id,
            op == COOP_THROW_SHOT ? "flies" : stops[stop], s->pos[0], s->pos[1], s->pos[2], thr_len(vel), thr_len(spin), t->moves,
            ok ? "sent" : "NOT sent");
    }
    return ok;
}
static struct ThrowTrack *thr_free(void) {
    for (int i = 0; i < THROW_TRACKS; i++)
        if (!thr[i].what) return &thr[i];
    return NULL;
}
static void thr_end(struct ThrowTrack *t, int stop, uint64_t now) {
    if (t->sent) thr_send(t, COOP_THROW_STOP, stop, now);
    memset(t, 0, sizeof *t);
}
static bool thrown_tracks(uint64_t actor, uint32_t pid) {  // (its flight is shown to the others now: coop_drops.inc waits for its end)
    for (int i = 0; i < THROW_TRACKS; i++)
        if (thr[i].what == COOP_THROW_WEAPON && thr[i].sent && thr[i].actor == actor && thr[i].pid == pid) return true;
    return false;
}
// coop_drops.inc, every frame: the melee weapon in our hand (or just out of it)
static void thrown_watch(uint64_t actor, uint64_t now) {
    if (actor != thr_watch_actor) memset(&thr_watch, 0, sizeof thr_watch), thr_watch_actor = actor;
    if (actor && thrown_on()) thr_sample(&thr_watch, actor, now);
}
// coop_drops.inc: it flies away (id: its drop's)
static void thrown_start(uint64_t actor, const char *name, uint32_t id, uint64_t now) {
    if (!thrown_on() || !proj_ready || !id || !in_window(actor) || strnlen(name, 32) >= 32) return;
    struct ThrowTrack *t = NULL;
    for (int i = 0; i < THROW_TRACKS; i++)
        if (thr[i].what && thr[i].actor == actor && thr[i].pid == LD32(actor + PROC_ID)) return;  // (followed already)
    if (!(t = thr_free())) return;
    memset(t, 0, sizeof *t);
    t->actor = actor, t->unit = LD64(actor + PROC_UNIT), t->pid = LD32(actor + PROC_ID);
    t->id = id, t->area = local_area(), t->what = COOP_THROW_WEAPON, t->start_ns = now;
    snprintf(t->name, sizeof t->name, "%s", name);
    if (thr_watch_actor == actor) t->ring = thr_watch;
    thr_sample(&t->ring, actor, now);
    t->sent = thr_send(t, COOP_THROW_SHOT, 0, now);
}

// Our sword's beam: the process ring, only while the Master Sword is in our hand
struct ThrBeamScan { const float *eye; uint64_t now; };
static void thr_beam_cb(uint64_t a, uint64_t u, const char *nm, void *vc) {
    struct ThrBeamScan *sc = vc;
    if (nm[0] != 'P' || strcmp(nm, THROW_BEAM_ACTOR)) return;
    uint32_t pid = LD32(a + PROC_ID);
    for (int i = 0; i < THROW_TRACKS; i++)
        if (thr[i].what && thr[i].actor == a && thr[i].pid == pid) return;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    float p[3] = {m[3], m[7], m[11]};
    struct ThrowTrack *t = proj_dist3(p, sc->eye) < THROW_BEAM_NEW_M ? thr_free() : NULL;
    if (!t) return;
    memset(t, 0, sizeof *t);
    t->actor = a, t->unit = u, t->pid = pid, t->area = local_area(), t->what = COOP_THROW_BEAM, t->start_ns = sc->now;
    t->id = coop_net_id_tag() | (++thr_beam_n & 0x03ffffffu);
    t->id &= ~COOP_DROP_ID;
    snprintf(t->name, sizeof t->name, "%s", THROW_BEAM_ACTOR);
    thr_sample(&t->ring, a, sc->now);
    static unsigned said;
    if (said++ < 40) LOG("[coop] thrown: our sword's beam (%llx) %.1f m from us\n", (unsigned long long)a, proj_dist3(p, sc->eye));
}
static bool thr_throw_as(uint64_t pa) {
    for (int s = 0; s < COOP_AS_SLOTS; s++)
        for (int l = 0; l < COOP_AS_LAYERS; l++) {
            const char *n = as_layer_name(as_layer_rec(pa, s, l));
            if (strstr(n, "Throw") || strstr(n, "Beam")) return true;
        }
    return false;
}
static bool drop_stays_in_hand(const char *name);  // (coop_drops.inc: the Master Sword)
static void thr_ours_frame(uint64_t pa, const float me[3], uint64_t now) {
    static uint64_t sword_ns, throw_ns;
    static unsigned frame;
    float eye[3] = {me[0], me[1] + 1.0f, me[2]};
    frame++;
    const Held *h = &held[COOP_GEAR_WEAPON];
    if (swordbeam_on() && drop_stays_in_hand(h->name) && held_alive(h)) sword_ns = now;
    if (sword_ns && now - sword_ns < 2000000000ull) {
        if (thr_throw_as(pa)) throw_ns = now;
        if ((throw_ns && now - throw_ns < 1000000000ull) || frame % 4 == 0) {
            struct ThrBeamScan sc = {eye, now};
            proj_ring(pa, thr_beam_cb, &sc);
        }
    }
    bool paused = framepace_in_menu();
    for (int i = 0; i < THROW_TRACKS; i++) {
        struct ThrowTrack *t = &thr[i];
        if (!t->what) continue;
        bool beam = t->what == COOP_THROW_BEAM;
        if (!(beam ? swordbeam_on() : thrown_on())) { thr_end(t, COOP_THROW_STOP_GONE, now); continue; }
        if (!thr_alive(t)) { thr_end(t, COOP_THROW_STOP_GONE, now); continue; }
        if (paused) { t->sent_ns = now, t->ring.n = 0, t->ring.s[0].ns = now, t->still_ns = 0; continue; }
        if (t->area != local_area() || (!beam && now - t->start_ns > THROW_MAX_NS)) { thr_end(t, COOP_THROW_STOP_LANDED, now); continue; }
        if (!thr_sample(&t->ring, t->actor, now)) continue;
        float vel[3], spin[3];
        if (!thr_motion(&t->ring, vel, spin)) continue;
        const ThrSample *s = &t->ring.s[0];
        float v = thr_len(vel);
        if (beam && !t->sent) {  // (one that never flies: forgotten when its actor goes)
            if (v > 3.0f) t->sent = thr_send(t, COOP_THROW_SHOT, 0, now);
            continue;
        }
        if (!beam) {
            float hand = proj_dist3(s->pos, eye);
            if (bone_have[COOP_BONE_WEAPON_R]) {
                float b[3] = {bone_now[COOP_BONE_WEAPON_R][3], bone_now[COOP_BONE_WEAPON_R][7], bone_now[COOP_BONE_WEAPON_R][11]};
                hand = proj_dist3(s->pos, b);
            }
            if (hand > 1.5f) t->away = true;
            if (t->away && hand < 0.35f) { thr_end(t, COOP_THROW_STOP_CAUGHT, now); continue; }
            if (!t->sent) {  // (no peer yet, or its motion was not known)
                if (v > 3.0f && now - t->start_ns < 1000000000ull) t->sent = thr_send(t, COOP_THROW_SHOT, 0, now);
                else if (now - t->start_ns > 1000000000ull) memset(t, 0, sizeof *t);
                continue;
            }
        }
        if (v > 0.6f) t->still_ns = 0;
        else if (!t->still_ns) t->still_ns = now;
        if (t->still_ns && now - t->still_ns > 150000000ull) { thr_end(t, COOP_THROW_STOP_LANDED, now); continue; }
        // where the others reckon it is now
        float dt = (float)((now - t->sent_ns) / 1e9), p[3], q[4];
        if (dt < 0.045f || t->moves > 200) continue;
        for (int k = 0; k < 3; k++) p[k] = t->sent_pos[k] + t->sent_vel[k] * dt + (k == 1 ? 0.5f * t->sent_g * dt * dt : 0);
        memcpy(q, t->sent_q, 16);
        thr_q_spin(q, t->sent_spin, dt);
        if (proj_dist3(p, s->pos) > THROW_ERR_M * (beam ? 2 : 1) || (dt > 0.1f && thr_q_angle(q, s->q) > THROW_ERR_RAD))
            thr_send(t, COOP_THROW_MOVE, 0, now);
    }
}

// ---- the others' (receiver)
enum { TF_IDLE, TF_FLY, TF_LAND, TF_VANISH };
static struct ThrowFly {
    ProjPup p;
    uint8_t st, what;
    bool shown, body_on, end_due;
    int origin;
    uint32_t id, area;
    float pos[3], vel[3], spin[3], q[4], gravity, off[3];  // (off: the last correction, blended out)
    uint64_t born_ns, last_ns, ev_ns, used_ns, end_ns;
    char pup[48];
} tfly[THROW_FLIES];
static uint64_t thr_fx_mem;  // guest memory: 2 effect handles per slot
static uint64_t thr_fx_handle(int slot, int k) {
    if (!thr_fx_mem) thr_fx_mem = (uint64_t)(uintptr_t)hle_alloc(0x20 * 2 * THROW_FLIES);
    return thr_fx_mem ? thr_fx_mem + (uint64_t)(slot * 2 + k) * 0x20 : 0;
}
static bool thr_beam_have(void) {
    static int have;
    if (!have) {
        have = proj_pup_exists(THROW_BEAM_PUP) ? 1 : -1;
        LOG("[coop] thrown: the other players' sword beams %s\n", have > 0 ? "shown (" THROW_BEAM_PUP ")" : "not shown (no " THROW_BEAM_PUP " in the overlay)");
    }
    return have > 0;
}

// COOP_EV_THROW_FLY from another player (game thread, from share_frame's event loop)
static void thrown_event(uint16_t type, const uint8_t *data, int len, int origin) {
    if (type != COOP_EV_THROW_FLY || len != (int)sizeof(CoopThrowFly) || !proj_ready || origin < 0 || origin >= COOP_MAX_PLAYERS) return;
    CoopThrowFly e;
    memcpy(&e, data, sizeof e);
    if (!coop_throw_fly_ok(&e) || e.area != local_area()) return;
    bool beam = e.what == COOP_THROW_BEAM;
    if (!(beam ? swordbeam_on() && thr_beam_have() : thrown_on())) return;
    uint64_t now = plat_now_ns(), pinfo = proj_pinfo();
    struct ThrowFly *s = NULL;
    for (int i = 0; i < THROW_FLIES && !s; i++)
        if (tfly[i].st != TF_IDLE && tfly[i].origin == origin && tfly[i].id == e.id && tfly[i].what == e.what) s = &tfly[i];
    float q[4];
    for (int k = 0; k < 4; k++) q[k] = e.q[k] / 32767.0f;
    thr_q_norm(q);
    if (e.op == COOP_THROW_SHOT) {
        char pup[48] = THROW_BEAM_PUP;
        if (!pinfo || proj_dist3(e.pos, (const float *)(uintptr_t)(pinfo + PINFO_POS)) > THROW_RANGE_M) return;
        if (!beam) {
            gear_puppet(COOP_GEAR_SHIELD, e.name, pup);  // (as a shield: no stand-in sword for an unknown name)
            if (!pup[0]) {
                static unsigned said;
                if (said++ < 20) LOG("[coop] thrown: player %d threw %.31s: no puppet of it in the overlay\n", origin, e.name);
                return;
            }
        }
        for (int i = 0; i < THROW_FLIES && !s; i++)  // (a free slot that has that puppet, an empty one, any free one, the oldest)
            if (tfly[i].st == TF_IDLE && tfly[i].p.actor && !strcmp(tfly[i].p.name, pup)) s = &tfly[i];
        for (int i = 0; i < THROW_FLIES && !s; i++)
            if (tfly[i].st == TF_IDLE && !tfly[i].p.actor) s = &tfly[i];
        for (int i = 0; i < THROW_FLIES && !s; i++)
            if (tfly[i].st == TF_IDLE) s = &tfly[i];
        if (!s) {
            s = &tfly[0];
            for (int i = 1; i < THROW_FLIES; i++)
                if (tfly[i].born_ns < s->born_ns) s = &tfly[i];
        }
        s->st = TF_FLY, s->what = e.what, s->shown = s->end_due = false;
        s->origin = origin, s->id = e.id, s->area = e.area;
        memcpy(s->pos, e.pos, 12), memcpy(s->q, q, 16), memset(s->off, 0, 12);
        snprintf(s->pup, sizeof s->pup, "%s", pup);
        s->born_ns = s->used_ns = now;
    } else if (!s || s->st != TF_FLY) {
        return;
    } else {
        float jump = proj_dist3(s->pos, e.pos);
        for (int k = 0; k < 3; k++) s->off[k] = jump < 4.0f ? s->pos[k] + s->off[k] - e.pos[k] : 0;
        memcpy(s->pos, e.pos, 12), memcpy(s->q, q, 16);
    }
    memcpy(s->vel, e.vel, 12), memcpy(s->spin, e.spin, 12);
    s->gravity = e.gravity, s->last_ns = s->ev_ns = now;
    if (e.op != COOP_THROW_STOP) return;
    if (beam) s->st = TF_VANISH, s->end_ns = now + THROW_VANISH_NS, s->end_due = true;
    else if (e.stop == COOP_THROW_STOP_LANDED) s->st = TF_LAND, s->end_ns = now + THROW_LAND_NS;
    else s->st = TF_IDLE;
    static unsigned said;
    if (said++ < 80)
        LOG("[coop] thrown: player %d's %s (id %08x) %s\n", origin, s->pup, e.id,
            beam ? "ends" : e.stop == COOP_THROW_STOP_LANDED ? "landed" : e.stop == COOP_THROW_STOP_CAUGHT ? "was caught" : "is gone");
}

// The weapon puppet in the thrower's hand becomes the flying one (no creation); while the state still shows one there, it is
// put out of sight
static void thr_hand(struct ThrowFly *s, uint64_t pinfo, uint64_t now) {
    if (now - s->born_ns > 500000000ull) return;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid != s->origin || !fig[f].avatar) continue;
        Pup *g = &fig[f].gear[COOP_GEAR_WEAPON];
        if (!owned_alive(&g->o, pinfo) || strcmp(g->name, s->pup)) return;
        if (!s->p.actor) {
            s->p.actor = g->o.actor, s->p.unit = LD64(g->o.actor + PROC_UNIT), s->p.id = LD32(g->o.actor + PROC_ID);
            s->p.made = net_frames;
            snprintf(s->p.name, sizeof s->p.name, "%s", g->name);
            memset(&g->o, 0, sizeof g->o), g->name[0] = 0, g->frames = 0;
            g->retry_frame = net_frames + 15;
            if (!proj_pup_alive(&s->p)) proj_pup_forget(&s->p);
        } else {
            ((float *)(uintptr_t)(g->o.actor + ACTOR_MTX))[7] -= 60.0f;
            ((float *)(uintptr_t)(g->o.actor + ACTOR_MTX2))[7] -= 60.0f;
        }
        return;
    }
}
static void thr_body_end(Cpu *c, struct ThrowFly *s, int i) {
    if (!s->body_on) return;
    s->body_on = false;
    avx_kill(c, thr_fx_handle(i, 0));  // (checks the generation itself)
}
static void thr_beam_fx(Cpu *c, struct ThrowFly *s, int i, const float m[12]) {
    static unsigned said;
    if (net_frames - s->p.made < ARROW_WARM_FRAMES) return;
    if (s->st == TF_FLY && !s->body_on) {
        s->body_on = true;
        bool ok = proj_fx(c, s->p.actor, "Body", thr_fx_handle(i, 0), NULL), snd = avx_event(c, s->p.actor, "Body", 1);
        if (said++ < 40)
            LOG("[coop] thrown: player %d's sword beam: %s, %s\n", s->origin, ok ? avx_live(thr_fx_handle(i, 0)) ? "fired" : "fired, no live effect" : "no effect set",
                snd ? "with sound" : "no sound set");
    }
    if (s->st == TF_VANISH && s->end_due) {
        s->end_due = false;
        bool was = s->body_on;
        thr_body_end(c, s, i);
        if (was) {
            proj_fx(c, s->p.actor, "MasterBeamDisappear", thr_fx_handle(i, 1), m);
            avx_event(c, s->p.actor, "MasterBeamDisappear", 1);
        }
    }
}
// The emitter made ahead while a figure holds the Master Sword (twice a second)
static void thr_beam_ahead(Cpu *c, const float me[3], uint64_t now) {
    if (net_frames % 30 != 7 || !swordbeam_on() || proj_hold()) return;
    bool want = false;
    for (int f = 0; f < FIGURES && !want; f++) {
        if (fig[f].pid < 0 || !fig[f].o.actor || proj_dist3(fig[f].pos, me) > THROW_RANGE_M) continue;
        CoopState r;
        double age = 99;
        coop_net_view(fig[f].pid);
        want = coop_net_get_remote(&r, &age) && age < 2.0 && drop_stays_in_hand(r.gear[COOP_GEAR_WEAPON].name);
        coop_net_view(-1);
    }
    if (!want || !thr_beam_have()) return;
    for (int i = 0; i < THROW_FLIES; i++)
        if (tfly[i].st == TF_IDLE && tfly[i].p.actor && !strcmp(tfly[i].p.name, THROW_BEAM_PUP)) { tfly[i].used_ns = now; return; }
    struct ThrowFly *s = &tfly[THROW_SPARE];
    float at[3] = {me[0], me[1] - PROJ_PARK_DROP, me[2]};
    if (s->st == TF_IDLE && !s->p.actor && proj_pup_make(c, &s->p, THROW_BEAM_PUP, at, "thrown")) s->used_ns = now, s->what = COOP_THROW_WEAPON;
}
static void thr_others_frame(Cpu *c, uint64_t pinfo, const float me[3], uint64_t now) {
    uint32_t here = local_area();
    thr_beam_ahead(c, me, now);
    for (int i = 0; i < THROW_FLIES; i++) {
        struct ThrowFly *s = &tfly[i];
        bool beam = s->what == COOP_THROW_BEAM;
        if (s->p.actor && !proj_pup_alive(&s->p)) proj_pup_forget(&s->p), s->shown = s->body_on = false;
        if (s->st != TF_IDLE && (!(beam ? swordbeam_on() : thrown_on()) || s->area != here || now - s->born_ns > THROW_MAX_NS + THROW_LAND_NS ||
                                 proj_dist3(s->pos, me) > THROW_RANGE_M * 1.5f || (s->st == TF_FLY && now - s->ev_ns > 3000000000ull) ||
                                 (s->st != TF_FLY && now > s->end_ns)))
            s->st = TF_IDLE;
        if (s->st == TF_LAND) {  // (until the copy of the drop it became is here)
            struct Drop *d = drop_by_id(s->id);
            if (d && drop_alive(d)) {
                static unsigned said;
                if (said++ < 40) LOG("[coop] thrown: the copy of %s (id %08x) is here: puppet away\n", s->pup, s->id);
                s->st = TF_IDLE;
            }
        }
        if (s->st == TF_IDLE) {
            thr_body_end(c, s, i);
            if (!s->p.actor) continue;
            s->shown = false;
            // (a beam's emitter goes at once, its sounds with it)
            if (!proj_hold() && (beam || now - s->used_ns > THROW_KEEP_NS)) { proj_pup_drop(c, &s->p); continue; }
            proj_park(&s->p, me);
            continue;
        }
        float dt = now > s->last_ns && s->st == TF_FLY ? (float)((now - s->last_ns) / 1e9) : 0;
        if (dt > 0.1f) dt = 0.1f;
        if (s->st == TF_FLY) {
            for (int k = 0; k < 3; k++) s->pos[k] += s->vel[k] * dt + (k == 1 ? 0.5f * s->gravity * dt * dt : 0);
            s->vel[1] += s->gravity * dt;
            thr_q_spin(s->q, s->spin, dt);
            s->last_ns = now;
        }
        for (int k = 0; k < 3; k++) s->off[k] *= dt > 0 ? expf(-dt * 14) : 0.8f;
        if (!beam) thr_hand(s, pinfo, now);
        if (s->p.actor && strcmp(s->p.name, s->pup)) {
            thr_body_end(c, s, i);  // (another puppet is made)
        }
        float at[3] = {s->pos[0] + s->off[0], s->pos[1] + s->off[1], s->pos[2] + s->off[2]}, m[12];
        if (s->st == TF_VANISH && !s->p.actor) { s->st = TF_IDLE; continue; }  // (nothing was shown)
        if (!proj_pup_make(c, &s->p, s->pup, at, "thrown")) continue;
        thr_q_mtx(s->q, at, m);
        proj_put(s->p.actor, m);
        s->used_ns = now;
        if (!s->shown) {
            s->shown = true;
            static unsigned said;
            if (said++ < 60)
                LOG("[coop] thrown: showing player %d's %s (id %08x) at %.1f %.1f %.1f, %.1f m/s\n", s->origin, s->pup, s->id, at[0], at[1],
                    at[2], thr_len(s->vel));
        }
        if (beam) thr_beam_fx(c, s, i, m);
    }
}

static void thr_forget(void) {
    memset(thr, 0, sizeof thr);
    memset(&thr_watch, 0, sizeof thr_watch), thr_watch_actor = 0;
    for (int i = 0; i < THROW_FLIES; i++)
        tfly[i].st = TF_IDLE, tfly[i].shown = tfly[i].body_on = false, proj_pup_forget(&tfly[i].p);
}
// Every frame with a world up, after the figures and their gear (proj_tick's epoch: a load / an area change)
static void thrown_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    static uint32_t epoch_seen;
    bool ready = proj_tick();
    if (epoch_seen != proj_epoch) epoch_seen = proj_epoch, thr_forget();
    if (!ready) return;
    uint64_t now = plat_now_ns(), pa = LD64(pinfo + PINFO_PLAYER);
    thr_others_frame(c, pinfo, me, now);
    if (in_window(pa)) thr_ours_frame(pa, me, now);
}
// (no world: coop_arrows.inc's arrows_not_in_world bumps the epoch)
// (coop_reset: the game rebooted: only host state)
static void thrown_reset(void) {
    thr_forget();
    memset(tfly, 0, sizeof tfly);
    thr_fx_mem = 0, thr_beam_n = 0;
}
