// Part of runtime/coop.c (included there, same translation unit): how the other players look to us on screen.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/looks.inc (name tags) and runtime/coop/avatar.inc (the death rule).
//
// 1. The marker colour of each player: the one they chose (coop_net_player_tint) or a fixed one by player id.
// 2. Names above the other players' heads. Once a frame (game thread) each figure's head is projected with the game's
//    view camera (rt_coop_lookat: eye and look point) and the world projection (rt_coop_persp: tan(fovy / 2),
//    aspect, read from the projection object); ui/coop_draw.mm draws them. LARECOMP_COOP_NO_TAGS: off.
// 3. The death rule: after our Link dies and the game reloads, if another player in our area is standing more than
//    REVIVE_MIN_M away, our Link is put next to them (dying sends you back to your friend, not to a far save point).
//    LARECOMP_COOP_NO_REVIVE: off.
//
// The camera and the projection come from two hooks in the game code (see rt_coop_lookat / rt_coop_persp below).

extern bool framepace_in_event(void);  // hle/framepace.c
extern bool framepace_in_menu(void);

static bool env_off(const char *name) {  // (LARECOMP_COOP_NO_x set, and not "0")
    const char *e = getenv(name);
    return e && *e && strcmp(e, "0");
}

// ---- 1. marker colours: the player's own choice, else red (host), blue, green, yellow, purple by player id
static int marker_tint(int pid) {
    int t = coop_net_player_tint(pid);
    if (t > COOP_TINT_NONE && t < COOP_TINT_COUNT) return t;
    return COOP_TINT_RED + (pid < 0 ? 0 : pid) % 5;
}

// ---- the game's view camera and projection (hooks: rt_coop_lookat, rt_coop_persp)
static struct {
    volatile uint32_t seq;  // odd while written
    float eye[3], at[3];
    volatile uint64_t frame;  // net_frames when last seen
} cam_seen;
static volatile uint64_t world_proj;  // the world camera's projection object (far plane > 10001)

// sead::LookAtCamera::doUpdateMatrix (1.9.0 0x7000eb2d5c, first instruction ldp s1, s2, [x0, #0x38]): x0 = the camera;
// eye at +0x38, look point at +0x44, up at +0x50. Every camera passes here; the view cameras (eye off the origin, up
// near +y) are the ones kept, the last seen each frame.
void rt_coop_lookat(uint64_t cam) {
    if (!in_window(cam)) return;
    float f[9];
    memcpy(f, (const void *)(uintptr_t)(cam + 0x38), sizeof f);
    for (int i = 0; i < 9; i++)
        if (!isfinite(f[i])) return;
    if (!((fabsf(f[0]) + fabsf(f[1]) + fabsf(f[2])) > 1.0f && f[7] > 0.5f)) return;
    __atomic_add_fetch(&cam_seen.seq, 1, __ATOMIC_SEQ_CST);
    memcpy(cam_seen.eye, f, 12), memcpy(cam_seen.at, f + 3, 12);
    cam_seen.frame = net_frames;
    __atomic_add_fetch(&cam_seen.seq, 1, __ATOMIC_SEQ_CST);
}

// sead::PerspectiveProjection's matrix rebuild (1.9.0 0x7000eb4a44; hle/widescreen.c rt_persp_update): x0 = the
// projection: near +0x98, far +0x9c, tan(fovy / 2) +0xac, aspect +0xb0. The world camera's is the one with a far plane
// past 10001 m. Only the object is remembered: its values are read each frame (as the renderer made them).
void rt_coop_persp(uint64_t proj) {
    if (!in_window(proj)) return;
    float nf[2];
    memcpy(nf, (const void *)(uintptr_t)(proj + 0x98), 8);
    if (nf[1] > 10001.0f) world_proj = proj;
}

static bool cam_view(float eye[3], float at[3]) {  // (the camera seen within the last few frames)
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s0 = __atomic_load_n(&cam_seen.seq, __ATOMIC_SEQ_CST);
        if (s0 & 1) continue;
        memcpy(eye, cam_seen.eye, 12), memcpy(at, cam_seen.at, 12);
        uint64_t fr = cam_seen.frame;
        if (__atomic_load_n(&cam_seen.seq, __ATOMIC_SEQ_CST) != s0) continue;
        return fr && net_frames - fr <= 4;
    }
    return false;
}
static bool world_projection(float out[2]) {  // tan(fovy / 2), aspect
    uint64_t p = world_proj;
    if (!in_window(p)) return false;
    float nf[2], ta[2];
    memcpy(nf, (const void *)(uintptr_t)(p + 0x98), 8);
    memcpy(ta, (const void *)(uintptr_t)(p + 0xac), 8);
    if (!(nf[1] > 10001.0f) || !(ta[0] > 0.05f && ta[0] < 10) || !(ta[1] > 0.5f && ta[1] < 6)) return false;
    out[0] = ta[0], out[1] = ta[1];
    return true;
}

// ---- 2. name tags
#define TAG_FAR 60.0f
#define TAG_FADE 45.0f
#define TAG_HEAD 2.05f  // metres above the avatar's feet
static struct {
    volatile int seq;  // odd while written (game thread); the overlay reads between two equal even values
    int n;
    CoopNameTag t[COOP_MAX_PLAYERS];
} tags_pub;
static unsigned tag_logs;

static void tags_store(const CoopNameTag *t, int n) {
    if (!n && !tags_pub.n) return;
    __atomic_add_fetch(&tags_pub.seq, 1, __ATOMIC_SEQ_CST);
    if (n > 0) memcpy(tags_pub.t, t, sizeof(CoopNameTag) * (size_t)n);
    tags_pub.n = n;
    __atomic_add_fetch(&tags_pub.seq, 1, __ATOMIC_SEQ_CST);
}

// (any thread: the overlay) out NULL: only how many
int coop_name_tags(CoopNameTag *out, int max) {
    for (int tries = 0; tries < 4; tries++) {
        int s0 = __atomic_load_n(&tags_pub.seq, __ATOMIC_SEQ_CST);
        if (s0 & 1) continue;
        int n = tags_pub.n;
        if (n > max && out) n = max;
        if (out && n > 0) memcpy(out, tags_pub.t, sizeof(CoopNameTag) * (size_t)n);
        if (__atomic_load_n(&tags_pub.seq, __ATOMIC_SEQ_CST) == s0) return n;
    }
    return 0;
}

// Game thread, after the figures are placed
static void tags_frame(uint64_t pinfo) {
    CoopNameTag t[COOP_MAX_PLAYERS];
    int n = 0;
    static int off = -1;
    if (off < 0) off = env_off("LARECOMP_COOP_NO_TAGS");
    float eye[3], at[3], proj[2], f[3], r[3], u[3];
    bool show = !off && cam_view(eye, at) && world_projection(proj) && !framepace_in_event() && !framepace_in_menu();
    if (show) {
        f[0] = at[0] - eye[0], f[1] = at[1] - eye[1], f[2] = at[2] - eye[2];
        float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (fl < 1e-4f) show = false;
        else f[0] /= fl, f[1] /= fl, f[2] /= fl;
        r[0] = -f[2], r[1] = 0, r[2] = f[0];  // (forward x up(0,1,0))
        float rl = sqrtf(r[0] * r[0] + r[2] * r[2]);
        if (rl < 1e-4f) show = false;
        else r[0] /= rl, r[2] /= rl;
        u[0] = r[1] * f[2] - r[2] * f[1], u[1] = r[2] * f[0] - r[0] * f[2], u[2] = r[0] * f[1] - r[1] * f[0];
    }
    for (int i = 0; show && i < FIGURES && n < COOP_MAX_PLAYERS; i++) {
        if (fig[i].pid < 0 || !owned_alive(&fig[i].o, pinfo)) continue;
        float m[12];
        memcpy(m, (const void *)(uintptr_t)(fig[i].o.actor + ACTOR_MTX), sizeof m);
        float p[3] = {m[3], m[7] + TAG_HEAD, m[11]};
        if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) continue;
        float d[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
        float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
        if (dist > TAG_FAR || z < 0.3f) continue;  // (too far, or behind the camera)
        float x = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / (z * proj[0] * proj[1]);
        float y = (d[0] * u[0] + d[1] * u[1] + d[2] * u[2]) / (z * proj[0]);
        if (fabsf(x) > 1.2f || fabsf(y) > 1.2f) continue;  // (off the screen)
        CoopNameTag *g = &t[n];
        memset(g, 0, sizeof *g);
        if (!coop_net_player_name(fig[i].pid, g->name, sizeof g->name) || !g->name[0])
            snprintf(g->name, sizeof g->name, "Player %d", fig[i].pid + 1);
        g->x = x * 0.5f + 0.5f, g->y = 0.5f - y * 0.5f;
        g->alpha = dist <= TAG_FADE ? 1.0f : 1.0f - (dist - TAG_FADE) / (TAG_FAR - TAG_FADE);
        g->size = dist <= 8 ? 1.0f : dist >= TAG_FAR ? 0.7f : 1.0f - 0.3f * (dist - 8) / (TAG_FAR - 8);
        g->aspect = proj[1];
        g->tint = marker_tint(fig[i].pid);
        if (tag_logs < 6) {
            tag_logs++;
            LOG("[coop] name tag \"%s\" (player %d, colour %d) at %.3f %.3f, %.1f m\n", g->name, fig[i].pid, g->tint, g->x, g->y, dist);
        }
        n++;
    }
    tags_store(t, n);
}

// ---- 3. the death rule
#define REVIVE_MIN_M 25.0f
static struct {
    bool pending, gone, dead;
    uint64_t pinfo, pa, since_ns, died_ns;  // (pinfo / player actor / time at the death; when the world came back)
    uint64_t y_since[COOP_MAX_PLAYERS];  // (frame since each other player's height held still)
    float y_last[COOP_MAX_PLAYERS];
} rev;

// Link's real position (x y z): the copy at PlayerInfo +0x88 is rewritten by the game every frame, so a chain is
// accepted only when it ends on a vec3 within a metre (x and z) of that copy (upstream's control_cell_player_pos,
// found with `mem path`, 1.9.0). 0: not found (Link is loading).
static uint64_t player_pos_cell(uint64_t pinfo) {
    static const struct { uint32_t off[5]; } chain[3] = {{{0x60, 0x578, 0x80, 0x410, 0x1c0}},
                                                          {{0x10, 0xe8, 0x750, 0x78, 0x1c0}},
                                                          {{0x10, 0xe8, 0x758, 0x78, 0x1c0}}};
    float pp[3];
    memcpy(pp, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    for (int k = 0; k < 3; k++) {
        uint64_t p = pinfo;
        for (int i = 0; i < 4 && in_window(p); i++) p = LD64(p + chain[k].off[i]);
        if (!in_window(p)) continue;
        uint64_t a = p + chain[k].off[4];
        if (!in_window(a) || !in_window(a + 12)) continue;
        float v[3];
        memcpy(v, (const void *)(uintptr_t)a, 12);
        if (isfinite(v[0]) && isfinite(v[2]) && fabsf(v[0] - pp[0]) <= 1.0f && fabsf(v[2] - pp[2]) <= 1.0f) return a;
    }
    return 0;
}

static void revive_reset(void) { memset(&rev, 0, sizeof rev); }

// (no player: a load is running) the reload after a death has begun
static void revive_world_gone(void) { if (rev.pending) rev.gone = true; }

// Every frame in the world (game thread)
static void revive_frame(uint64_t pinfo, const float me[3], uint32_t area) {
    static int off = -1;
    if (off < 0) off = env_off("LARECOMP_COOP_NO_REVIVE");
    if (off) { rev.pending = false; return; }
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    bool dead = strstr(as, "Dead") || !strncmp(as, "Die", 3);
    uint64_t now = plat_now_ns();
    if (dead && !rev.dead) {
        if (!rev.pending) LOG("[coop] revive: our player died; back next to the other player after the reload\n");
        rev.pending = true, rev.gone = false, rev.since_ns = 0, rev.pinfo = pinfo, rev.pa = pa, rev.died_ns = now;
    }
    rev.dead = dead;
    if (!rev.pending) return;
    if (now - rev.died_ns > 180000000000ull) { rev.pending = false; return; }  // (never reloaded: forget it)
    // (the heights of the others, to know who stands on the ground: a Link gliding or falling is no place to land)
    uint32_t players = coop_net_players(2.0);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        CoopState r;
        double age = 0;
        if (!(players >> pid & 1)) continue;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&r, &age);
        coop_net_view(-1);
        if (!ok) continue;
        if (fabsf(r.pos[1] - rev.y_last[pid]) > 0.25f || !rev.y_since[pid]) rev.y_since[pid] = net_frames;
        rev.y_last[pid] = r.pos[1];
    }
    // (back in the world: the player was gone or replaced, and now it plays something that is not the death)
    if (pinfo != rev.pinfo || pa != rev.pa || !as[0]) rev.gone = true;
    if (dead || !rev.gone || !as[0] || framepace_in_event()) { rev.since_ns = 0; return; }
    if (!rev.since_ns) rev.since_ns = now;
    if (now - rev.since_ns < 3000000000ull) return;  // (3 s for the reload to settle: the position is the save point's)
    int pick = -1;
    float bd = 1e30f, to[3] = {0, 0, 0};
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        CoopState r;
        double age = 99;
        if (!(players >> pid & 1)) continue;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&r, &age);
        coop_net_view(-1);
        if (!ok || age > 2.0 || r.area != area || !isfinite(r.pos[0]) || !isfinite(r.pos[1]) || !isfinite(r.pos[2])) continue;
        if (net_frames - rev.y_since[pid] < 15) continue;  // (not on the ground: height still changing)
        float dx = r.pos[0] - me[0], dy = r.pos[1] - me[1], dz = r.pos[2] - me[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= bd) continue;
        bd = d2, pick = pid;
        // 1.5 m beside them (behind, from their facing) and 1 m up: Link drops onto the ground they stand on
        float yaw = r.yaw * 3.14159265f / 180.0f;
        to[0] = r.pos[0] - 1.5f * sinf(yaw), to[1] = r.pos[1] + 1.0f, to[2] = r.pos[2] - 1.5f * cosf(yaw);
    }
    if (pick < 0) {
        if (now - rev.since_ns > 30000000000ull) {
            rev.pending = false;
            LOG("[coop] revive: staying here (no other player on the ground in our area)\n");
        }
        return;
    }
    rev.pending = false;
    float d = sqrtf(bd);
    if (d <= REVIVE_MIN_M) {
        LOG("[coop] revive: player %d is %.0f m away; staying here\n", pick, d);
        return;
    }
    uint64_t a = player_pos_cell(pinfo);
    if (a) memcpy((void *)(uintptr_t)a, to, 12);
    LOG("[coop] revive: back next to player %d (%.0f m from the save point) at %.1f %.1f %.1f%s (we were at %.0f %.0f %.0f)\n",
        pick, d, to[0], to[1], to[2], a ? "" : " (could not move Link)", me[0], me[1], me[2]);
}

static void looks_reset(void) {
    memset(&cam_seen, 0, sizeof cam_seen);
    world_proj = 0;
    tags_store(NULL, 0);
    revive_reset();
}
