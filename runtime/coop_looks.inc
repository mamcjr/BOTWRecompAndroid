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
// (2026-11-28, names flickering on the POCO: every camera passes the hook - shadows, reflections, others - from
// several threads, and "the last one seen" was often not the player's view; a seq lock with several writers also made
// reads fail. Now each frame keeps the camera nearest our Link (eye and look point), under a mutex, and the names use
// the last finished frame's.)
typedef struct {
    float eye[3], at[3];
    uint64_t frame;  // net_frames when seen (0: none)
    float score;     // distance of the eye + of the look point from our Link (smaller: more likely the player's view)
} CamPick;
static pthread_mutex_t cam_lock = PTHREAD_MUTEX_INITIALIZER;
static CamPick cam_cur, cam_done;  // (being collected this frame; the last finished frame's)
static float cam_me[3];
static bool cam_me_ok;
static volatile uint64_t world_proj;  // the world camera's projection object (far plane > 10001)

// sead::LookAtCamera::doUpdateMatrix (1.9.0 0x7000eb2d5c, first instruction ldp s1, s2, [x0, #0x38]): x0 = the camera;
// eye at +0x38, look point at +0x44, up at +0x50. Every camera passes here; of the view cameras (eye off the origin,
// up near +y) the one nearest our Link is kept each frame.
void rt_coop_lookat(uint64_t cam) {
    if (!in_window(cam)) return;
    float f[9];
    memcpy(f, (const void *)(uintptr_t)(cam + 0x38), sizeof f);
    for (int i = 0; i < 9; i++)
        if (!isfinite(f[i])) return;
    if (!((fabsf(f[0]) + fabsf(f[1]) + fabsf(f[2])) > 1.0f && f[7] > 0.5f)) return;
    pthread_mutex_lock(&cam_lock);
    uint64_t fr = net_frames;
    if (cam_cur.frame != fr) {
        if (cam_cur.frame) cam_done = cam_cur;
        memset(&cam_cur, 0, sizeof cam_cur);
    }
    float score = 0;
    if (cam_me_ok) {
        float de[3] = {f[0] - cam_me[0], f[1] - cam_me[1], f[2] - cam_me[2]};
        float da[3] = {f[3] - cam_me[0], f[4] - cam_me[1], f[5] - cam_me[2]};
        score = sqrtf(de[0] * de[0] + de[1] * de[1] + de[2] * de[2]) + sqrtf(da[0] * da[0] + da[1] * da[1] + da[2] * da[2]);
    }
    if (!cam_cur.frame || score < cam_cur.score) {
        memcpy(cam_cur.eye, f, 12), memcpy(cam_cur.at, f + 3, 12);
        cam_cur.frame = fr, cam_cur.score = score;
    }
    pthread_mutex_unlock(&cam_lock);
}

// sead::PerspectiveProjection's matrix rebuild (1.9.0 0x7000eb4a44; hle/widescreen.c rt_persp_update): x0 = the
// projection: near +0x98, far +0x9c, tan(fovy / 2) +0xac, aspect +0xb0. The world camera's is the one with a far plane
// past 10001 m. Only the object is remembered: its values are read each frame (as the renderer made them).
// (2026-11-28, names jumping toward the middle of the screen for a frame or two on the POCO: other far projections
// pass here too - tan(fovy / 2) 0.747, aspect 0.889, against the view's 0.466 and 16:9 - and "the last one seen" was
// sometimes one of them. The view's is the widest: a projection replaces the remembered one only when it is wider, or
// when the remembered one has not passed for a second.)
static volatile uint64_t world_proj_frame;
// (LARECOMP_COOP_TAGLOG: every projection object with a far plane past 10001 m, how often it passed and its fovy)
static struct { uint64_t obj; float tan, aspect; unsigned seen; } projseen[6];
static pthread_mutex_t projseen_lock = PTHREAD_MUTEX_INITIALIZER;
void rt_coop_persp(uint64_t proj) {
    if (!in_window(proj)) return;
    float nf[2];
    memcpy(nf, (const void *)(uintptr_t)(proj + 0x98), 8);
    if (nf[1] > 10001.0f) {
        uint64_t cur = world_proj;
        float a, ca = 0;
        memcpy(&a, (const void *)(uintptr_t)(proj + 0xb0), 4);
        if (cur && cur != proj && in_window(cur)) memcpy(&ca, (const void *)(uintptr_t)(cur + 0xb0), 4);
        if (!cur || cur == proj || !(ca > 0) || a > ca + 0.05f || net_frames - world_proj_frame > 30)
            world_proj = proj, world_proj_frame = net_frames;
        pthread_mutex_lock(&projseen_lock);
        for (int i = 0; i < 6; i++) {
            if (projseen[i].obj && projseen[i].obj != proj) continue;
            projseen[i].obj = proj, projseen[i].seen++;
            memcpy(&projseen[i].tan, (const void *)(uintptr_t)(proj + 0xac), 8);
            break;
        }
        pthread_mutex_unlock(&projseen_lock);
    }
}

// (game thread) The player's view: the camera picked in the last finished frame (this frame's may still be coming).
// me: our Link's position, for the next frames' pick (NULL: keep the last one).
static bool cam_view(const float *me, float eye[3], float at[3]) {
    pthread_mutex_lock(&cam_lock);
    if (me) memcpy(cam_me, me, sizeof cam_me), cam_me_ok = isfinite(me[0]) && isfinite(me[1]) && isfinite(me[2]);
    uint64_t fr = net_frames;
    CamPick c = cam_cur.frame && cam_cur.frame < fr ? cam_cur : cam_done;
    pthread_mutex_unlock(&cam_lock);
    memcpy(eye, c.eye, 12), memcpy(at, c.at, 12);
    return c.frame && fr - c.frame <= 4;
}
static bool world_projection(float out[2]) {  // tan(fovy / 2), aspect
    uint64_t p = world_proj;
    if (!in_window(p)) return false;
    float nf[2], ta[2];
    memcpy(nf, (const void *)(uintptr_t)(p + 0x98), 8);
    memcpy(ta, (const void *)(uintptr_t)(p + 0xac), 8);
    // (2026-11-28, names blinking: 1-2 frames in 150 read values that fail the checks - the object mid-update; the
    // last good ones are kept for 15 frames)
    static float good[2];
    static uint64_t good_frame;
    if (!(nf[1] > 10001.0f) || !(ta[0] > 0.05f && ta[0] < 10) || !(ta[1] > 0.5f && ta[1] < 6)) {
        if (!good_frame || net_frames - good_frame > 15) return false;
        out[0] = good[0], out[1] = good[1];
        return true;
    }
    out[0] = good[0] = ta[0], out[1] = good[1] = ta[1], good_frame = net_frames;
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
// LARECOMP_COOP_TAGLOG=1 (diagnosis, 2026-11-28 names flickering): every 150 frames, how many frames had names and
// why the others did not (no camera, no projection, a cutscene or menu; per figure: gone, far / behind, off screen).
static struct { unsigned frames, shown, nocam, noproj, event, gone, far, offscr, fovjump, camjump; float camscore; } tagst;
static void tags_stat(int n) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_TAGLOG") && atoi(getenv("LARECOMP_COOP_TAGLOG")) != 0;
    if (!on) return;
    tagst.frames++, tagst.shown += n > 0;
    if (tagst.frames < 150) return;
    LOG("[coop] tags: %u frames, names in %u; none: no camera %u, no projection %u, cutscene/menu %u; figures gone %u, "
        "far/behind %u, off screen %u; camera pick score %.1f m; jumps: fovy %u, camera %u\n", tagst.frames, tagst.shown,
        tagst.nocam, tagst.noproj, tagst.event, tagst.gone, tagst.far, tagst.offscr, tagst.camscore, tagst.fovjump,
        tagst.camjump);
    pthread_mutex_lock(&projseen_lock);
    for (int i = 0; i < 6 && projseen[i].obj; i++)
        LOG("[coop] tags: far projection %d: %#llx tan(fovy/2) %.3f aspect %.3f, %u updates\n", i,
            (unsigned long long)projseen[i].obj, projseen[i].tan, projseen[i].aspect, projseen[i].seen);
    memset(projseen, 0, sizeof projseen);
    pthread_mutex_unlock(&projseen_lock);
    memset(&tagst, 0, sizeof tagst);
}

static void tags_frame(uint64_t pinfo) {
    CoopNameTag t[COOP_MAX_PLAYERS];
    int n = 0;
    static int off = -1;
    if (off < 0) off = env_off("LARECOMP_COOP_NO_TAGS");
    float eye[3], at[3], proj[2], f[3], r[3], u[3], me[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), sizeof me);
    bool cam_ok = cam_view(me, eye, at), proj_ok = world_projection(proj);
    bool ev = framepace_in_event() || framepace_in_menu();
    tagst.nocam += !cam_ok, tagst.noproj += !proj_ok, tagst.event += ev;
    if (cam_ok) {
        pthread_mutex_lock(&cam_lock);
        tagst.camscore = cam_done.score;
        pthread_mutex_unlock(&cam_lock);
    }
    bool show = !off && cam_ok && proj_ok && !ev;
    {  // (TAGLOG: a sudden change of the fovy or of the camera from one frame to the next - the names jump)
        static float last_tan, last_eye[3];
        static uint64_t last_obj;
        static unsigned jlogs;
        if (cam_ok && proj_ok && last_tan > 0) {
            float dt = fabsf(proj[0] - last_tan) / last_tan;
            float de = sqrtf((eye[0] - last_eye[0]) * (eye[0] - last_eye[0]) + (eye[1] - last_eye[1]) * (eye[1] - last_eye[1]) +
                             (eye[2] - last_eye[2]) * (eye[2] - last_eye[2]));
            if (dt > 0.05f) tagst.fovjump++;
            if (de > 1.0f) tagst.camjump++;
            if ((dt > 0.05f || de > 1.0f) && jlogs < 40 && getenv("LARECOMP_COOP_TAGLOG")) {
                jlogs++;
                LOG("[coop] tags jump: tan(fovy/2) %.3f -> %.3f (object %#llx -> %#llx), eye moved %.2f m (pick score %.1f)\n",
                    last_tan, proj[0], (unsigned long long)last_obj, (unsigned long long)world_proj, de, tagst.camscore);
            }
        }
        if (cam_ok && proj_ok) last_tan = proj[0], memcpy(last_eye, eye, sizeof last_eye), last_obj = world_proj;
    }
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
        if (fig[i].pid < 0) continue;
        if (!owned_alive(&fig[i].o, pinfo)) { tagst.gone++; continue; }
        float m[12];
        memcpy(m, (const void *)(uintptr_t)(fig[i].o.actor + ACTOR_MTX), sizeof m);
        float p[3] = {m[3], m[7] + TAG_HEAD, m[11]};
        if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) continue;
        float d[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
        float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
        if (dist > TAG_FAR || z < 0.3f) { tagst.far++; continue; }  // (too far, or behind the camera)
        float x = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / (z * proj[0] * proj[1]);
        float y = (d[0] * u[0] + d[1] * u[1] + d[2] * u[2]) / (z * proj[0]);
        if (fabsf(x) > 1.2f || fabsf(y) > 1.2f) { tagst.offscr++; continue; }  // (off the screen)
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
    tags_stat(n);
    tags_store(t, n);
}

// ---- 3. the death rule
#define REVIVE_MIN_M 25.0f
static struct {
    bool pending, gone, dead;
    uint64_t pinfo, pa, since_ns, died_ns;  // (pinfo / player actor / time at the death; when the world came back)
    float died_at[3];  // (where we died)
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

// (coop_enemies.inc) The save being loaded is the one after our player's death
static bool revive_reloading(void) { return rev.pending; }

// A guest that comes into the world inside the host's Link (the host stood where it had saved) goes beside it, 1.5 m away:
// behind, each player at another side. LARECOMP_COOP_NO_ARRIVE=1: off.
#define ARRIVE_IN_M 1.0f
static struct { bool armed, fx; uint64_t since_ns, armed_ns, still_ns; float host[3]; } arrive;
static bool load_on;  // (coop_world.inc)
static void arrive_frame(uint64_t pinfo, const float me[3], uint32_t area) {
    static int off = -1;
    if (off < 0) off = env_off("LARECOMP_COOP_NO_ARRIVE");
    if (!arrive.armed || off) return;
    uint64_t now = plat_now_ns();
    if (!arrive.armed_ns) arrive.armed_ns = now;
    int id = coop_net_my_id();
    if (coop_net_is_host() || rev.pending || now - arrive.armed_ns > 45000000000ull) { arrive.armed = false; return; }
    CoopState r;
    double age = 0;
    coop_net_view(0);
    bool ok = id > 0 && coop_net_get_remote(&r, &age) && age < 1.0 && (r.flags & COOP_FLAG_IN_WORLD) && r.area == area &&
              isfinite(r.pos[0]) && isfinite(r.pos[1]) && isfinite(r.pos[2]) && isfinite(r.yaw);
    coop_net_view(-1);
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    if (!ok || !as[0] || load_on || framepace_in_event()) { arrive.since_ns = 0; return; }
    if (!arrive.since_ns) arrive.since_ns = now;
    if (now - arrive.since_ns < 500000000ull) return;
    if (!arrive.fx) arrive.fx = true, entry_mine();
    // (into a shrine together: the host may still ride down to the very place we stand on: once it has stood for a second)
    float hx = r.pos[0] - arrive.host[0], hy = r.pos[1] - arrive.host[1], hz = r.pos[2] - arrive.host[2];
    if (hx * hx + hy * hy + hz * hz > 0.0025f || !arrive.still_ns) arrive.still_ns = now;
    memcpy(arrive.host, r.pos, 12);
    if (now - arrive.still_ns < 1000000000ull) return;
    arrive.armed = false;
    float dx = me[0] - r.pos[0], dy = me[1] - r.pos[1], dz = me[2] - r.pos[2];
    if (dx * dx + dy * dy + dz * dz > ARRIVE_IN_M * ARRIVE_IN_M) return;
    static const float side[3] = {180, 120, -120};  // (degrees from the host's facing, by player)
    float a = (r.yaw + side[(id - 1) % 3]) * 3.14159265f / 180.0f;
    float to[3] = {r.pos[0] + 1.5f * sinf(a), r.pos[1] + 0.15f, r.pos[2] + 1.5f * cosf(a)};
    uint64_t cell = player_pos_cell(pinfo);
    if (cell) memcpy((void *)(uintptr_t)cell, to, 12);
    LOG("[coop] arrive: beside the host at %.1f %.1f %.1f%s\n", to[0], to[1], to[2], cell ? "" : " (could not move Link)");
}

static void revive_reset(void) { memset(&rev, 0, sizeof rev), memset(&arrive, 0, sizeof arrive), arrive.armed = true; }

// (no player: a load is running) the reload after a death has begun
static void revive_world_gone(void) {
    if (rev.pending) rev.gone = true;
    memset(&arrive, 0, sizeof arrive), arrive.armed = true;
}

// (net_frame) Our Link is dead (from the death to the reload after Continue): no figures then.
static bool revive_holding(void) { return rev.dead; }

// Every frame in the world (game thread)
static void revive_frame(uint64_t pinfo, const float me[3], uint32_t area) {
    static int off = -1;
    if (off < 0) off = env_off("LARECOMP_COOP_NO_REVIVE");
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    bool dead = strstr(as, "Dead") || !strncmp(as, "Die", 3);
    if (off) { rev.pending = false, rev.dead = dead; return; }  // (rev.dead still: revive_holding)
    uint64_t now = plat_now_ns();
    if (dead && !rev.dead) {
        if (!rev.pending) LOG("[coop] revive: our player died; back next to the other player after the reload\n");
        rev.pending = true, rev.gone = false, rev.since_ns = 0, rev.pinfo = pinfo, rev.pa = pa, rev.died_ns = now;
        memcpy(rev.died_at, me, sizeof rev.died_at);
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
    // (2026-11-28 on the POCO: Continue reloads with the same PlayerInfo and player actor, so the above never fired;
    // the reload puts Link at the save point - more than 5 m from where he died. A fairy revives in place: no.)
    float jx = me[0] - rev.died_at[0], jy = me[1] - rev.died_at[1], jz = me[2] - rev.died_at[2];
    if (!dead && jx * jx + jy * jy + jz * jz > 25.0f) rev.gone = true;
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
    entry_mine();
    LOG("[coop] revive: back next to player %d (%.0f m from the save point) at %.1f %.1f %.1f%s (we were at %.0f %.0f %.0f)\n",
        pick, d, to[0], to[1], to[2], a ? "" : " (could not move Link)", me[0], me[1], me[2]);
}

static void looks_reset(void) {
    pthread_mutex_lock(&cam_lock);
    memset(&cam_cur, 0, sizeof cam_cur), memset(&cam_done, 0, sizeof cam_done), cam_me_ok = false;
    pthread_mutex_unlock(&cam_lock);
    world_proj = 0;
    tags_store(NULL, 0);
    revive_reset();
}
