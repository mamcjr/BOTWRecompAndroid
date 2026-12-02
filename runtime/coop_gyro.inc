// Part of runtime/coop.c (included there, same translation unit): the motion-control (tilt) shrines.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/gyro.inc (COOP_EV_GYRO, protocol 41).
//
// A motion-control platform is a DungeonRotateTagGyro* actor (also ...GyroPutter, ...GyroHammer: same AI program). Its AI
// action DungeonRotateGyro (vtable GYRO_ACTION_VT, AI +0x190) runs only while a player stands at its pedestal: its calc
// turns its rotation (action +0x74, 3x3 rows; rebuilt each frame from the cached columns +0x50..) toward the controller's
// pose and gives the shrine's merged parts the matrix [R | T - R T] (T = the tag's position, actor +0x3dc/+0x3ec/+0x3fc)
// through the scenery manager (A_SCENERY_SET with the actor's scenery key +0x5a8 and the action's index **(action +0x30)).
// The physics on the platform (the ball) follows from that.
//
// Sharing: one owner per platform, the last player who tilted it. The owner's game sends the rotation the scenery manager
// holds (while it changes: up to 20 a second with the DRIVING flag, then once more without it and every few seconds); every
// other game applies the same matrix through the same call (smoothed between packets) and writes it into the action's own
// rotation fields first, so that if its player stands at their own pedestal the game's calc goes on from the shared pose.
// With more than two players every world player of the shrine counts (the claim generations pick one owner).
//
// DIFFERENCE FROM THE REFERENCE (no function hook): the reference hooked the controller read (pc_gyro_scene.c) to know when
// OUR player is at the pedestal and to withhold his input while the other player held the platform. Here "our player tilts
// it" is told from the scenery rotation itself: while we follow, it differs from the pose we applied last frame by more than
// GYRO_MOVE; while nobody follows, it changed since the last frame. That claims the platform (a newer generation wins at the
// other game, a tie goes to the host). A player standing at a pedestal with the controller at a pose other than the
// platform's therefore takes it over: last mover wins (as the Divine Beasts' parts, coop_beast.inc).
//
// Only polling and guest calls. SAVAGEWIND_COOP_GYRO=0 turns it off; SAVAGEWIND_COOP_MULTIGYRO is not needed (all players).
//
// Not ported: the hook, `coop gyro` / `coop gyroset` (dev commands). The reference's objects.inc also made the maze's ball
// follow the tilter; see gyro_partner_tilting / gyro_maze_ball here for the two optional calls in coop_objects.inc (report).
//
// Integration (see the report): gyro_frame(c) once per frame in net_frame before objects_frame; gyro_ev(data, len) from
// share_event's loop for COOP_EV_GYRO; gyro_not_in_world(); gyro_reset().
#define GYRO_ACTION_VT 0x7001be50a8ull  // DungeonRotateGyro (Ghidra FUN_7100634144 ctor; calc FUN_7100634490)
#define GYRO_A_SCENERY_GOT 0x7001d66ab0ull   // **this + 0x158: the scenery (merged parts) manager
#define GYRO_A_SCENERY_FIND 0x700130bbf0ull  // entry *f(mgr, u64 *key): count +0x28, matrices +0x30 (0x30 bytes each)
#define GYRO_A_SCENERY_SET 0x700130bd60ull   // f(mgr, u64 *key, Matrix34f *, u32 index): what the action's calc calls
#define GYRO_SCENERY_KEY 0x5a8
#define GYRO_MAX 6
#define GYRO_MOVE 2e-3f                      // (the largest change of a matrix entry that is not our player's tilt)
static bool gyro_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_GYRO", &on); }

static struct Gyro {
    uint32_t hash, id;
    uint64_t actor, unit, action;
    int owner;                        // 0 nobody, 1 us (our player tilted it last), 2 another player
    uint16_t gen, top;                // the owner's claim; the newest generation seen
    bool driving;                     // (owner 1) it changed within the last 0.25 s: our player is tilting it
    bool have_remote, remote_driving, have_cur, have_applied, have_seen;
    uint64_t remote_ns, sent_ns, moved_ns;
    float remote[9], cur[9], applied[9], sent[9], seen[9];  // their pose; ours on the way to it; what we applied / sent / read last
} gyro[GYRO_MAX];
static int gyro_n;
static uint32_t gyro_area, gyro_gen;
static uint64_t gyro_mtx;                    // guest scratch: a Matrix34f (reset on reboot)
static uint64_t gyro_scan_ns;

static bool gyro_code_ok(void) {  // (first instructions as the lifted 1.9.0 code has them)
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(GYRO_A_SCENERY_FIND)) == 0xa9bc7bfdu && LD32(G(GYRO_A_SCENERY_SET)) == 0xd100c3ffu;
        if (!ok) LOG("[coop] gyro: 1.9.0's code differs at the scenery functions: tilt sharing off\n");
    }
    return ok > 0;
}
static int gyro_name(const char *n) { return !strncmp(n, "DungeonRotateTagGyro", 20) ? 0 : -1; }
static float gyro_diff(const float a[9], const float b[9]) {
    float d = 0;
    for (int i = 0; i < 9; i++) d = fmaxf(d, fabsf(a[i] - b[i]));
    return d;
}
static void gyro_ortho(float r[9]) {  // rows orthonormal, right-handed
    static const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float *x = r, *y = r + 3, *z = r + 6;
    float l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    if (!(l > 1e-6f)) { memcpy(r, id, sizeof id); return; }
    for (int k = 0; k < 3; k++) x[k] /= l;
    float d = y[0] * x[0] + y[1] * x[1] + y[2] * x[2];
    for (int k = 0; k < 3; k++) y[k] -= d * x[k];
    l = sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
    if (!(l > 1e-6f)) { memcpy(r, id, sizeof id); return; }
    for (int k = 0; k < 3; k++) y[k] /= l;
    z[0] = x[1] * y[2] - x[2] * y[1], z[1] = x[2] * y[0] - x[0] * y[2], z[2] = x[0] * y[1] - x[1] * y[0];
}
static uint64_t gyro_mgr(void) {
    uint64_t got = LD64(G(GYRO_A_SCENERY_GOT)), inst = in_window(got) ? LD64(got) : 0;
    uint64_t mgr = in_window(inst) ? LD64(inst + 0x158) : 0;
    return in_window(mgr) ? mgr : 0;
}
static uint32_t gyro_index(uint64_t action) {
    uint64_t p = LD64(action + 0x30);
    uint32_t i = in_window(p) ? LD32(p) : 0;
    return i < 64 ? i : 0;
}
static bool gyro_alive(const struct Gyro *g) {
    return g->actor && cop_alive(g->actor, g->unit, g->id) && in_window(g->action) && in_window(g->action + 0x130) &&
           LD64(g->action) == G(GYRO_ACTION_VT) && LD64(g->action + 8) == g->actor && in_window(g->actor + 0x600) &&
           LD64(g->actor + GYRO_SCENERY_KEY);
}
// The rotation the scenery manager gives the platform now (rows of the 3x3).
static bool gyro_read(Cpu *c, const struct Gyro *g, float r[9]) {
    uint64_t mgr = gyro_mgr(), e = 0;
    if (!mgr) return false;
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = g->actor + GYRO_SCENERY_KEY;
    guest_call(c, G(GYRO_A_SCENERY_FIND));
    e = c->x[0];
    *c = saved;
    if (!in_window(e) || !in_window(e + 0x40)) return false;
    uint32_t n = LD32(e + 0x28), i = gyro_index(g->action);
    uint64_t mats = LD64(e + 0x30);
    if (i >= n) i = 0;
    uint64_t mat = mats + 0x30ull * i;
    if (!n || n >= 1024 || !in_window(mats) || !in_window(mat + 0x2f)) return false;
    float m[12];
    memcpy(m, (const void *)(uintptr_t)mat, sizeof m);
    float t[9] = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
    for (int k = 0; k < 9; k++)
        if (!isfinite(t[k]) || fabsf(t[k]) > 1.01f) return false;
    memcpy(r, t, sizeof t);
    return true;
}
// Give the platform rotation r the way the action's calc does: [r | T - r T] through the scenery manager. The action's own
// rotation fields get it too (its calc, if our player stands at this pedestal, then goes on from it): the rotation at
// +0x74, the cached columns it is rebuilt from at +0x50, its turn speeds (+0x110..) to 0.
static bool gyro_apply(Cpu *c, const struct Gyro *g, const float r[9]) {
    uint64_t mgr = gyro_mgr(), a = g->actor;
    if (!mgr) return false;
    if (!gyro_mtx) gyro_mtx = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!gyro_mtx) return false;
    float t[3] = {cop_f(a + 0x3dc), cop_f(a + 0x3ec), cop_f(a + 0x3fc)}, m[12];
    for (int i = 0; i < 3; i++)
        if (!isfinite(t[i])) return false;
    for (int row = 0; row < 3; row++) {
        const float *q = r + 3 * row;
        m[4 * row + 0] = q[0], m[4 * row + 1] = q[1], m[4 * row + 2] = q[2];
        m[4 * row + 3] = t[row] - (q[0] * t[0] + q[1] * t[1] + q[2] * t[2]);
    }
    for (int i = 0; i < 9; i++) cop_stf(g->action + 0x74 + 4u * i, r[i]);
    for (int col = 0; col < 3; col++)
        for (int row = 0; row < 3; row++) cop_stf(g->action + 0x50 + 12u * col + 4u * row, r[3 * row + col]);
    for (int i = 0; i < 6; i++) cop_stf(g->action + 0x110 + 4u * i, 0.0f);
    memcpy((void *)(uintptr_t)gyro_mtx, m, sizeof m);
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = a + GYRO_SCENERY_KEY, c->x[2] = gyro_mtx, c->x[3] = gyro_index(g->action);
    guest_call(c, G(GYRO_A_SCENERY_SET));
    *c = saved;
    return true;
}
static struct Gyro *gyro_find(uint32_t hash, bool create) {
    for (int i = 0; i < gyro_n; i++)
        if (gyro[i].hash == hash) return &gyro[i];
    if (!create || gyro_n == GYRO_MAX) return NULL;
    struct Gyro *g = &gyro[gyro_n++];
    memset(g, 0, sizeof *g);
    g->hash = hash;
    return g;
}
// Dungeon039 has one maze and a dedicated ball. These HashIds belong to the 1.9.0 shrine. (An optional call of
// coop_objects.inc: the ball is ours at once while our player tilts the maze.)
static bool gyro_maze_ball(uint32_t hash, bool *driving) {
    if (hash != 1068887642u || !gyro_on()) return false;
    const struct Gyro *g = gyro_find(3281110075u, false);
    if (!g || !gyro_alive(g)) return false;
    *driving = g->owner == 1 && g->driving;
    return true;
}
static Cpu *gyro_cur_c;  // for the scan's callback
static void gyro_seen(uint64_t a, const char *name) {
    if (!in_window(a) || !in_window(a + 0x600)) return;
    uint64_t ai = LD64(a + 0x558), act = in_window(ai) && in_window(ai + 0x400) ? LD64(ai + 0x190) : 0;
    if (!in_window(act) || LD64(act) != G(GYRO_ACTION_VT) || LD64(act + 8) != a) {  // (not at +0x190: look around the AI)
        act = 0;
        for (uint32_t off = 0; in_window(ai) && in_window(ai + 0x400) && off < 0x400 && !act; off += 8) {
            uint64_t p = LD64(ai + off);
            if (in_window(p) && !(p & 7) && in_window(p + 0x200) && LD64(p) == G(GYRO_ACTION_VT) && LD64(p + 8) == a) act = p;
        }
    }
    uint32_t h = act ? actor_hash(gyro_cur_c, a) : 0;
    if (!h) return;
    struct Gyro *g = gyro_find(h, true);
    if (!g) return;
    bool fresh = g->actor != a;
    g->actor = a, g->action = act, g->unit = LD64(a + PROC_UNIT);
    g->id = in_window(g->unit) ? LD32(g->unit + UNIT_ID) : 0;
    if (fresh) {
        g->have_seen = g->have_cur = g->have_applied = false;
        LOG("[coop] gyro: platform %s (hash %u) action %llx scenery key %llx index %u\n", name, h, (unsigned long long)act,
            (unsigned long long)LD64(a + GYRO_SCENERY_KEY), gyro_index(act));
    }
}
static void gyro_send(struct Gyro *g, const float r[9], uint8_t flags, uint64_t now) {
    CoopGyro e;
    memset(&e, 0, sizeof e);
    e.hash = g->hash, e.area = gyro_area, e.gen = g->gen, e.flags = flags;
    memcpy(e.rot, r, sizeof e.rot);
    if (!coop_gyro_ok(&e)) return;
    if (coop_net_send_event(COOP_EV_GYRO, &e, sizeof e)) memcpy(g->sent, r, sizeof g->sent), g->sent_ns = now;
}
// While another player tilts a platform here (or ours still swings to their pose): the ball and the like are theirs
// (an optional call of coop_objects.inc: no claims of ours then).
static bool gyro_partner_tilting(void) {
    if (!gyro_on()) return false;
    uint64_t now = plat_now_ns();
    for (int i = 0; i < gyro_n; i++) {
        const struct Gyro *g = &gyro[i];
        if (g->owner == 2 && g->have_remote && now - g->remote_ns < 2000000000ull &&
            (g->remote_driving || !g->have_cur || gyro_diff(g->cur, g->remote) > 1e-4f))
            return true;
    }
    return false;
}

static void gyro_frame(Cpu *c) {
    if (!gyro_on() || !story_world()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here)) return;
    if (strncmp(cop_g.text, "CDungeon", 8)) {  // (only the shrines have these platforms)
        gyro_n = 0, gyro_area = 0;
        return;
    }
    if (here != gyro_area || cop_g.gen != gyro_gen) {
        if (gyro_n) LOG("[coop] gyro: %d platforms forgotten (area change or load)\n", gyro_n);
        gyro_n = 0, gyro_area = here, gyro_gen = cop_g.gen, gyro_scan_ns = 0;
    }
    if (!gyro_code_ok()) return;
    bool together = cop_others(here) > 0;  // (every other world player of this shrine, up to 3)
    if (now >= gyro_scan_ns) {
        gyro_scan_ns = now + 2000000000ull;
        gyro_cur_c = c;
        uint64_t pi = LD64(G(A_PLAYER_INFO)), pa = in_window(pi) ? LD64(pi + PINFO_PLAYER) : 0;
        walk_actors(c, pa, gyro_name, gyro_seen);
    }
    for (int i = 0; i < gyro_n; i++) {
        struct Gyro *g = &gyro[i];
        float r[9];
        if (!gyro_alive(g) || !gyro_read(c, g, r)) continue;
        if (!together) {  // (nothing is shared while apart; their pose comes again with their next packet)
            if (g->owner) LOG("[coop] gyro: platform %u nobody's (not together)\n", g->hash);
            g->owner = 0, g->driving = false, g->have_remote = g->have_cur = g->have_applied = false;
            memcpy(g->seen, r, sizeof r), g->have_seen = true;
            continue;
        }
        // Did our player move it since last frame? Following: it should be what we applied; otherwise what we last saw.
        const float *ref = g->owner == 2 && g->have_applied ? g->applied : g->have_seen ? g->seen : NULL;
        // (while the other player drives it, what our own game makes of it is not our player's tilt: else both claim for ever)
        bool theirs = g->owner == 2 && g->remote_driving && now - g->remote_ns < 500000000ull;
        bool moved_here = ref && !theirs && gyro_diff(r, ref) > (g->owner == 2 ? GYRO_MOVE : 1e-3f);
        if (moved_here) {
            g->moved_ns = now;
            if (g->owner != 1) {
                g->gen = g->top = (uint16_t)((g->top > g->gen ? g->top : g->gen) + 1);
                LOG("[coop] gyro: platform %u tilted here: ours (claim %u%s)\n", g->hash, g->gen,
                    g->owner == 2 ? ", the other player had it" : "");
                g->owner = 1, g->sent_ns = 0, g->have_remote = g->have_cur = g->have_applied = false;
            }
        }
        if (g->owner == 1) {
            bool was = g->driving;
            g->driving = now - g->moved_ns < 250000000ull;
            uint64_t since = now - g->sent_ns;
            float d = gyro_diff(r, g->sent);
            if (g->driving) {
                if (!g->sent_ns || (d > 1e-4f && since >= 50000000ull) || since >= 500000000ull)
                    gyro_send(g, r, COOP_GYRO_DRIVING, now);
            } else if (was) {
                gyro_send(g, r, 0, now);
                LOG("[coop] gyro: platform %u let go here (still ours until another player tilts it)\n", g->hash);
            } else if (!g->sent_ns || (d > 1e-4f && since >= 200000000ull) || since >= 3000000000ull) {
                gyro_send(g, r, 0, now);  // (a pose the game still changes, and a reminder)
            }
            memcpy(g->seen, r, sizeof r), g->have_seen = true;
        } else if (g->owner == 2 && g->have_remote) {
            if (!g->have_cur) {  // (start from where ours is: a matching platform is left alone)
                memcpy(g->cur, r, sizeof r);
                memcpy(g->applied, r, sizeof r);
                g->have_cur = g->have_applied = true;
            }
            if (gyro_diff(g->cur, g->remote) <= 2e-4f) {
                memcpy(g->cur, g->remote, sizeof g->cur);
            } else {  // (packets come 20 times a second at most: half the way each frame)
                for (int k = 0; k < 9; k++) g->cur[k] += 0.5f * (g->remote[k] - g->cur[k]);
                gyro_ortho(g->cur);
            }
            if (!g->have_applied || gyro_diff(g->cur, r) > 1e-6f) {
                if (gyro_apply(c, g, g->cur)) memcpy(g->applied, g->cur, sizeof g->applied), g->have_applied = true;
            }
            memcpy(g->seen, g->cur, sizeof g->seen), g->have_seen = true;
        } else {
            memcpy(g->seen, r, sizeof r), g->have_seen = true;
        }
    }
}
// COOP_EV_GYRO: another player's platform pose (game thread).
static void gyro_ev(const uint8_t *data, int len, int origin) {
    if (len != (int)sizeof(CoopGyro) || !gyro_on()) return;
    CoopGyro e;
    memcpy(&e, data, sizeof e);
    if (!coop_gyro_ok(&e) || !gyro_area || e.area != gyro_area) return;
    struct Gyro *g = gyro_find(e.hash, false);  // (a platform we know: any hash would fill the table)
    if (!g) return;
    int16_t dg = (int16_t)(e.gen - g->gen);
    if ((int16_t)(e.gen - g->top) > 0) g->top = e.gen;
    bool take = g->owner == 1 ? (dg > 0 || (dg == 0 && origin < coop_net_my_id())) : (g->owner == 0 || dg >= 0);
    if (!take) return;
    if (g->owner != 2 || g->gen != e.gen)
        LOG("[coop] gyro: platform %u is another player's (claim %u, %s)%s\n", e.hash, e.gen,
            (e.flags & COOP_GYRO_DRIVING) ? "tilting" : "let go", g->driving ? " - our player's tilt stops" : "");
    else if (g->remote_driving && !(e.flags & COOP_GYRO_DRIVING))
        LOG("[coop] gyro: platform %u let go by the other player\n", e.hash);
    if (g->owner != 2) g->have_cur = g->have_applied = false;
    g->owner = 2, g->gen = e.gen, g->driving = false;
    memcpy(g->remote, e.rot, sizeof g->remote);
    gyro_ortho(g->remote);
    g->have_remote = true, g->remote_driving = (e.flags & COOP_GYRO_DRIVING) != 0, g->remote_ns = plat_now_ns();
}
static void gyro_not_in_world(void) { gyro_n = 0, gyro_area = 0, gyro_scan_ns = 0; }
static void gyro_reset(void) {
    gyro_not_in_world();
    gyro_mtx = 0, gyro_gen = 0;
}
