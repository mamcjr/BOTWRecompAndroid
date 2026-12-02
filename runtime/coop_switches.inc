// Part of runtime/coop.c (included there, same translation unit): the things the players operate in the world, part 1:
// house doors, floor switches, crystals, torches, pinwheels, electric switches. Shared helpers for coop_water.inc too.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/doors.inc and runtime/coop/switches.inc (and, for the shared helpers, the
// physics wrapper of objects.inc: actor_rb's fast path, rb_set_transform, rb_set_linvel). Not ported: the `coop ...`
// dev commands and probes, the deep body walk of actor_rb (a switch's plate is found by csw_walk as upstream does).
//
// Doors (SAVAGEWIND_COOP_DOORS=0: off): village doors are TwnObj_*Door* actors (AI SlideDoor / Door / GatefoldDoor).
// When another player's avatar starts a Door* AS, the nearest such door within 3 m plays its open AS in our game, and
// its close AS 3.5 s later. Only the look: its AI and collision stay as they are. One avatar each, every other player.
//
// Floor switches (SwitchStep*, DgnObj_SwitchStep*: SAVAGEWIND_COOP_SWITCH=0 turns all of this off): a plate (a dynamic
// body on a slider constraint) that something heavy pushes down. The other player's avatar has no body in our game, so
// a switch they stand on is pressed only in theirs. Each game tells the others which of its switches are pressed by
// something other than our own hold (COP_EV_SWITCH, resent every 2 s while pressed); the others hold their plate down
// (a downward velocity every frame; the slider constraint stops it) until told it is released, 5 s pass without a
// refresh or the area changes. Holds are kept per player (the event's origin), so one player letting go does not
// release a plate another one still presses. After a hold ends no report of ours for 1.5 s (the plate comes back up).
// Hit switches (crystals SwitchHit*, arrow targets, torches, SwitchTilt, pinwheels SwitchWind*, electric switches): no
// plate; their state is their output signal (actor+0x71c bit 0). When ours changes by itself the new state goes out
// (COP_EV_SWITCH_HIT); the others set their copy's output signal (the game's setEmittingOutputSignal: the doors and
// fences wired to it follow) and its look (torch ignite / extinguish, "On" / "Off" AS). A pinwheel copy SPINS: its
// SwitchWindmill action's blade speed is kept at the maximum, its own AI then plays On and holds the signal.
// SAVAGEWIND_COOP_PINSPIN=0: the old way (AI frozen, signal set). Known limits (upstream's): the copy of a crystal
// keeps its own colour; electric switches and SwitchTilt never tested for real.
//
// Events (reliable, the same numbers and 12-byte layout as the reference's EV_SWITCH 5 / EV_SWITCH_HIT 6): taken by
// share_event (coop_share.inc's dispatch), which calls switches_event(). Only polling and guest calls, no function
// hooks: the same in Recompiled and Native mode.
//
// Game side (1.9.0): actor +0x71c output signals (setEmittingOutputSignal 0x70015335d8(actor, bit, on)); torches:
// actor vfunc +0x308 -> chemical component, ignite 0x70010f1ab4 / extinguish 0x70010f1f44; the plate's wrapper at
// body +0x18 (back pointer +0x78, flags +0x68 bit 0 sensor, 0x80000 fixed), body pose at +0x1a0 (+0x1a4 its height);
// SwitchWindmill calc 0x700076825c: speed at action+0x134, max speed *(action+0x118).

#define COP_EV_SWITCH 5      // (the reference's EV_SWITCH: a floor switch pressed / released in the sender's game)
#define COP_EV_SWITCH_HIT 6  // (EV_SWITCH_HIT: a hit switch changed state in the sender's game)
#define COP_A_RB_SET_TRANSFORM 0x70012d3d24ull  // (rb, Matrix34f *, bool propagate)
#define COP_A_RB_SET_LINVEL 0x70012d3210ull     // (s0 epsilon, rb, Vec3 *)
#define COP_A_RB_SET_FIXED 0x70012d316cull      // (rb, bool fixed, bool keep): flags +0x68 0x80000 is fixed
#define COP_SETTLE_NS 2000000000ull             // the area must have been up this long before actors are touched
#define COP_OUT_SIGNALS 0x71c
#define COP_A_SET_OUT_SIGNAL 0x70015335d8ull  // (actor, bit, bool on)
#define COP_A_CHM_IGNITE 0x70010f1ab4ull      // SwitchTorch: ignite the chemical component
#define COP_A_CHM_EXTINGUISH 0x70010f1f44ull
#define COP_A_WINDMILL_CALC 0x700076825cull
#define COP_WINDMILL_SPEED 0x134
#define COP_WINDMILL_MAXSPEED 0x118
#define CSW_MAX 32
#define CSW_PRESSED_M 0.08f           // the plate this far below its rest height: pressed
#define CSW_REFRESH_NS 2000000000ull  // "still pressed" again this often
#define CSW_HOLD_NS 5000000000ull     // a press not refreshed for this long: let go
#define CSW_GRACE_NS 1500000000ull    // after our hold ends: no report (the plate is still coming up)
#define CSW_REMOTE_MAX 32
static bool cwp_on(void);  // (coop_water.inc: the shrine puzzles are on)
static void obj_quat_mtx(const float q[4], const float p[3], float m[12]);  // (coop_objects.inc)

// ---- helpers shared with coop_water.inc (cop_: co-op operated things)
static float cop_f(uint64_t a) {
    float v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static void cop_stf(uint64_t a, float v) { memcpy((void *)(uintptr_t)a, &v, 4); }
static float cop_dist3(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
static bool cop_on(const char *env, int *cache) {  // (on unless "=0", read once)
    if (*cache < 0) {
        const char *e = getenv(env);
        *cache = !(e && !strcmp(e, "0"));
    }
    return *cache;
}
static bool cop_alive(uint64_t a, uint64_t unit, uint32_t id) {  // (the actor still the one that was found)
    return in_window(a) && in_window(unit) && LD32(unit + UNIT_ID) == id && LD64(unit + UNIT_ACTOR) == a &&
           LD8(a + PROC_STATE) != 3;
}
static void cop_pos(uint64_t a, float p[3]) {
    p[0] = cop_f(a + ACTOR_MTX + 12), p[1] = cop_f(a + ACTOR_MTX + 28), p[2] = cop_f(a + ACTOR_MTX + 44);
}
static void cop_quat_mtx(const float q[4], const float p[3], float m[12]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), p[0],
                   2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), p[1],
                   2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), p[2]};
    memcpy(m, r, sizeof r);
}

static Cpu *cop_c;           // for the scans' callbacks (walk_actors passes none)
static uint64_t cop_mem;     // guest scratch: a Matrix34f at +0 and a Vec3 at +0x40 (reset on reboot)
static bool cop_ensure_mem(void) {
    if (!cop_mem) cop_mem = (uint64_t)(uintptr_t)hle_alloc(0x80);
    return cop_mem != 0;
}
// Every live actor `want` keeps: fn(actor, name), with cop_c set
static void cop_walk(Cpu *c, int (*want)(const char *), void (*fn)(uint64_t, const char *)) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    if (!in_window(pinfo)) return;
    cop_c = c;
    walk_actors(c, LD64(pinfo + PINFO_PLAYER), want, fn);
}
// The wrapper of the actor's main body (a havok body at *(actor+0x190)+0x78, whose userData is the wrapper), or 0
static uint64_t cop_actor_rb(uint64_t actor) {
    if (!in_window(actor) || !in_window(actor + 0x1000)) return 0;
    uint64_t pi = LD64(actor + 0x190), body = in_window(pi) ? LD64(pi + 0x78) : 0;
    if (in_window(body) && LD64(body) == G(A_RIGID_BODY_VT)) {
        uint64_t rb = LD64(body + 0x18);
        if (in_window(rb) && LD64(rb + 0x78) == body && !(LD32(rb + 0x68) & 1)) return rb;
    }
    return 0;
}
static void cop_rb_set_transform(Cpu *c, uint64_t rb, const float m[12]) {
    if (!cop_ensure_mem()) return;
    memcpy((void *)(uintptr_t)cop_mem, m, 48);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = cop_mem, c->x[2] = 1;
    guest_call(c, G(COP_A_RB_SET_TRANSFORM));
    *c = saved;
}
static void cop_rb_set_linvel(Cpu *c, uint64_t rb, const float v[3]) {
    if (!cop_ensure_mem()) return;
    memcpy((void *)(uintptr_t)(cop_mem + 0x40), v, 12);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = cop_mem + 0x40;
    memset(&c->v[0], 0, 16);  // (s0: epsilon 0)
    guest_call(c, G(COP_A_RB_SET_LINVEL));
    *c = saved;
}
static void cop_rb_unfix(Cpu *c, uint64_t rb) {  // (a fixed body ignores velocities and transforms)
    if (!in_window(rb) || !(LD32(rb + 0x68) & 0x80000u)) return;
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = 0, c->x[2] = 0;
    guest_call(c, G(COP_A_RB_SET_FIXED));
    *c = saved;
}

// The area text ("MainField", else "<type>/<name>": what local_area() hashes)
static void cop_area_text(char *out, size_t cap) {
    uint64_t t = LD64(G(A_MAP_TYPE) + 8), n = LD64(G(A_MAP_NAME) + 8);
    const char *type = in_window(t) ? (const char *)(uintptr_t)t : "", *name = in_window(n) ? (const char *)(uintptr_t)n : "";
    if (!strcmp(type, "MainField")) snprintf(out, cap, "%s", type);
    else snprintf(out, cap, "%.40s/%.40s", type, name);
}

// The world's state for the pieces below, once per game frame: `gen` grows when the actors are gone (a save load, an
// area change) and each piece drops its pointers and baselines when its own copy of it differs; `ok` is false while a
// load goes on and for COP_SETTLE_NS after one (or an area change).
static struct { uint64_t frame, since; uint32_t gen, area, loads; bool ok; char text[96]; } cop_g;
static bool cop_gate(uint64_t now, uint32_t *here) {
    if (cop_g.frame != net_frames || !net_frames) {
        cop_g.frame = net_frames;
        if (load_count != cop_g.loads) cop_g.loads = load_count, cop_g.gen++, cop_g.since = 0;
        uint32_t a = local_area();
        if (a != cop_g.area || !cop_g.area) {
            cop_g.area = a, cop_g.gen++, cop_g.since = 0;
            cop_area_text(cop_g.text, sizeof cop_g.text);
        }
        if (load_on) cop_g.since = 0;
        else if (!cop_g.since) cop_g.since = now;
        cop_g.ok = cop_g.since && now - cop_g.since >= COP_SETTLE_NS;
    }
    *here = cop_g.area;
    return cop_g.ok;
}
// (rt_coop_frame: no world: loading, or the title screen)
static void cop_not_in_world(void) {
    cop_g.since = 0, cop_g.ok = false, cop_g.area = 0, cop_g.frame = 0;
    cop_g.gen++;
}

// The other players in our world and our area, fresh within 3 s (once per game frame): their positions
static struct { uint64_t frame; int n; float pos[COOP_MAX_PLAYERS][3]; } cop_t;
static int cop_others(uint32_t here) {
    if (cop_t.frame == net_frames && net_frames) return cop_t.n;
    cop_t.frame = net_frames, cop_t.n = 0;
    uint32_t mask = coop_net_world_players(3.0);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        if (!(mask >> pid & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        if (ok && age < 3.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here && isfinite(rs.pos[0]) &&
            isfinite(rs.pos[1]) && isfinite(rs.pos[2]))
            memcpy(cop_t.pos[cop_t.n++], rs.pos, 12);
    }
    return cop_t.n;
}

// ---- doors
#define CDR_NEAR_M 3.0f
#define CDR_OPEN_NS 3500000000ull
#define CDR_MAX 4
static struct { uint64_t actor, unit; uint32_t id; uint64_t close_ns; char close_as[16]; } cdr_open[CDR_MAX];
static struct { uint64_t avatar; char as[32]; } cdr_seen[8];  // (per avatar: what Door* AS it played last)
static int cdr_c = -1;
static bool cdoors_on(void) { return cop_on("SAVAGEWIND_COOP_DOORS", &cdr_c); }
static int cdr_want(const char *n) { return !strncmp(n, "TwnObj_", 7) && strstr(n, "Door") ? 0 : -1; }
static struct { float p[3], best; uint64_t a; char name[48]; } cdr_find;
static void cdr_seen_door(uint64_t a, const char *name) {
    float q[3];
    cop_pos(a, q);
    float d = (q[0] - cdr_find.p[0]) * (q[0] - cdr_find.p[0]) + (q[1] - cdr_find.p[1]) * (q[1] - cdr_find.p[1]) +
              (q[2] - cdr_find.p[2]) * (q[2] - cdr_find.p[2]);
    if (d < cdr_find.best) cdr_find.best = d, cdr_find.a = a, snprintf(cdr_find.name, sizeof cdr_find.name, "%s", name);
}
// Open the nearest door within CDR_NEAR_M of `at` the way a Link playing `as` opens it
static void cdr_do_open(Cpu *c, const float at[3], const char *as, uint64_t now) {
    memcpy(cdr_find.p, at, 12);
    cdr_find.best = CDR_NEAR_M * CDR_NEAR_M, cdr_find.a = 0, cdr_find.name[0] = 0;
    cop_walk(c, cdr_want, cdr_seen_door);
    if (!cdr_find.a) {
        LOG("[coop] doors: the other player plays %s, no door within %.0f m\n", as, CDR_NEAR_M);
        return;
    }
    for (int i = 0; i < CDR_MAX; i++)
        if (cdr_open[i].actor == cdr_find.a) return;  // (open already)
    const char *open, *close;
    bool right = as[strlen(as) - 1] == 'R';
    if (strstr(cdr_find.name, "Double") || strstr(as, "Double")) open = "In", close = "InClose";
    else if (strstr(as, "Slide") || strstr(cdr_find.name, "Sheiker")) open = "Slide", close = "Close_Slide";
    else if (strstr(as, "Pull")) open = right ? "Pull_R" : "Pull_L", close = right ? "Close_R" : "Close_L";
    else open = right ? "Push_R" : "Push_L", close = right ? "Close_R" : "Close_L";
    int k = 0;
    while (k < CDR_MAX && cdr_open[k].actor) k++;
    if (k == CDR_MAX) k = 0;
    play_as(c, cdr_find.a, open, 0, 0);
    cdr_open[k].actor = cdr_find.a, cdr_open[k].unit = LD64(cdr_find.a + PROC_UNIT);
    cdr_open[k].id = LD32(cdr_find.a + PROC_ID), cdr_open[k].close_ns = now + CDR_OPEN_NS;
    snprintf(cdr_open[k].close_as, sizeof cdr_open[k].close_as, "%s", close);
    LOG("[coop] doors: the other player plays %s: %s opens here (%s, %.1f m)\n", as, cdr_find.name, open, sqrtf(cdr_find.best));
}
// One avatar, every frame: open the door it opens
static void cdr_avatar(Cpu *c, uint64_t avatar, uint64_t now) {
    const char *as = as_layer_name(as_layer_rec(avatar, 0, 0));
    for (int l = 1; l < 3 && strncmp(as, "Door", 4); l++) {  // (the tree may cross-fade into another layer)
        const char *n = as_layer_name(as_layer_rec(avatar, 0, l));
        if (!strncmp(n, "Door", 4)) as = n;
    }
    int si = 0;
    while (si < 7 && cdr_seen[si].avatar && cdr_seen[si].avatar != avatar) si++;
    bool fresh = cdr_seen[si].avatar != avatar || strncmp(as, cdr_seen[si].as, sizeof cdr_seen[si].as - 1);
    cdr_seen[si].avatar = avatar;
    snprintf(cdr_seen[si].as, sizeof cdr_seen[si].as, "%s", as);
    if (!fresh || strncmp(as, "Door", 4)) return;
    float at[3];
    cop_pos(avatar, at);
    cdr_do_open(c, at, as, now);
}
static void cdoors_frame(Cpu *c, uint64_t pinfo, uint64_t now) {
    if (!cdoors_on()) return;
    for (int i = 0; i < CDR_MAX; i++) {  // (the doors whose time is up close again)
        if (!cdr_open[i].actor || now < cdr_open[i].close_ns) continue;
        if (cop_alive(cdr_open[i].actor, cdr_open[i].unit, cdr_open[i].id)) play_as(c, cdr_open[i].actor, cdr_open[i].close_as, 0, 0);
        LOG("[coop] doors: closed again (%s)\n", cdr_open[i].close_as);
        cdr_open[i].actor = 0;
    }
    for (int i = 0; i < FIGURES; i++) {  // (each other player's Link, which plays that player's own AS)
        uint64_t a = fig[i].o.actor;
        if (fig[i].pid < 0 || !fig[i].avatar || !a || fig[i].o.pinfo != pinfo || LD64(a) != fig[i].o.vtable) continue;
        cdr_avatar(c, a, now);
    }
}

// ---- floor switches and hit switches
typedef struct CopEvSwitch { uint32_t hash, area; uint8_t on, pad[3]; } CopEvSwitch;
_Static_assert(sizeof(CopEvSwitch) == 12 && sizeof(CopEvSwitch) <= COOP_EVENT_DATA, "wire format of EV_SWITCH (the reference's)");
static struct CswSw {
    uint64_t actor, unit, rb, body;
    uint32_t unit_id, hash;
    char name[40];
    float rest_y;          // the plate's highest height seen while not held (it rests at the top)
    bool pressed_sent;     // what we last told the others
    bool holding;
    bool hit;              // a hit switch (no plate: rb/body are 0)
    bool hit_on;           // its output signal was on at the last look
    uint64_t injected_ns;  // we gave it the other player's state then (its change that follows is not ours to send)
    bool ai_frozen;        // (a pinwheel held on for the other player: its AI is frozen)
    uint64_t windmill;     // a pinwheel's SwitchWindmill action (we set its blade speed)
    bool windmill_tried, spinning;
    bool remote_on;        // the other players' copy, as last told
    uint64_t frozen_ns;
    uint64_t sent_ns, found_ns, released_ns;
    uint64_t nudged_ns;    // the held plate, still up, was last pushed down a little
    float low_y;           // the lowest height seen while held (the log)
} csw_sws[CSW_MAX];
static int csw_n;
static uint32_t csw_gen;
// pressed in another player's game (by hash and who): one entry per player and switch
static struct { uint32_t hash; uint8_t origin; uint64_t until; } csw_remote[CSW_REMOTE_MAX];
static struct { uint32_t hash; bool on; uint64_t at; } csw_hits_in[8];  // hit switches' states from the others
static int csw_c = -1, csw_spin_c = -1;
static bool csw_on(void) { return cop_on("SAVAGEWIND_COOP_SWITCH", &csw_c); }

#define CSW_PINWHEEL_MAX_NS 20000000000ull
static bool csw_is_pinwheel(const char *n) {
    return !strncmp(n, "SwitchWind", 10) || !strncmp(n, "SwitchElectric", 14) || !strncmp(n, "DgnObj_SwitchElectric", 21);
}
static bool csw_is_torch(const char *n) {
    return !strncmp(n, "SwitchCandlestick", 17) || !strcmp(n, "Test_Candlestick") || !strcmp(n, "DgnObj_Candle");
}
static bool csw_hit_name(const char *n) {
    return !strncmp(n, "SwitchHit", 9) || !strncmp(n, "DgnObj_SwitchTarget", 19) || csw_is_torch(n) ||
           !strncmp(n, "SwitchTilt", 10) || csw_is_pinwheel(n);
}
static int csw_want(const char *n) {
    return !strncmp(n, "SwitchStep", 10) || !strncmp(n, "DgnObj_SwitchStep", 17) || csw_hit_name(n) ? 0 : -1;
}

// The plate: among the actor's non-sensor bodies (reachable through at most three pointers) right above or below the
// actor's own position, the highest one (a first guess upstream checked live: the plate sits on its base)
struct CswBodies { uint64_t actor; int n; uint64_t rb[6]; };
static void csw_body_walk(uint64_t obj, int depth, struct CswBodies *f) {
    const float *m = (const float *)(uintptr_t)(f->actor + ACTOR_MTX);
    for (uint32_t off = 0; off < 0x1000 && f->n < 6; off += 8) {
        uint64_t p = LD64(obj + off);
        if (!in_window(p) || (p & 7)) continue;
        if (LD64(p) == G(A_RIGID_BODY_VT)) {
            const float *bp = (const float *)(uintptr_t)(p + 0x1a0);
            float dx = bp[0] - m[3], dy = bp[1] - m[7], dz = bp[2] - m[11];
            uint64_t rb = LD64(p + 0x18);
            if (dx * dx + dz * dz < 0.5f && dy > -3 && dy < 3 && in_window(rb) && LD64(rb + 0x78) == p && !(LD32(rb + 0x68) & 1)) {
                bool dup = false;
                for (int i = 0; i < f->n; i++) dup |= f->rb[i] == rb;
                if (!dup) f->rb[f->n++] = rb;
            }
            continue;
        }
        if (depth < 2 && in_window(p + 0x1000)) csw_body_walk(p, depth + 1, f);
    }
}
static int csw_pick(const struct CswBodies *f) {
    int best = -1;
    float by = -1e9f;
    for (int i = 0; i < f->n; i++) {
        float y = cop_f(LD64(f->rb[i] + 0x78) + 0x1a4);
        if (y > by) by = y, best = i;
    }
    return best;
}
static int csw_budget;
static void csw_found(uint64_t a, const char *name) {
    Cpu *c = cop_c;
    for (int i = 0; i < csw_n; i++)
        if (csw_sws[i].actor == a) return;
    if (csw_budget <= 0 || csw_n == CSW_MAX) return;
    --csw_budget;
    uint32_t h = actor_hash(c, a);
    if (!h) return;
    if (csw_hit_name(name)) {
        struct CswSw *s = &csw_sws[csw_n++];
        memset(s, 0, sizeof *s);
        s->actor = a, s->unit = LD64(a + PROC_UNIT), s->unit_id = LD32(a + PROC_ID), s->hash = h, s->hit = true;
        snprintf(s->name, sizeof s->name, "%s", name);
        s->hit_on = LD32(a + COP_OUT_SIGNALS) & 1;
        s->found_ns = plat_now_ns();
        LOG("[coop] switch %s %u: a hit switch (%s)\n", name, h, s->hit_on ? "on" : "off");
        return;
    }
    struct CswBodies f = {a, 0, {0}};
    csw_body_walk(a, 0, &f);
    int k = csw_pick(&f);
    if (k < 0) return;
    struct CswSw *s = &csw_sws[csw_n++];
    memset(s, 0, sizeof *s);
    s->actor = a, s->unit = LD64(a + PROC_UNIT), s->unit_id = LD32(a + PROC_ID), s->hash = h, s->rb = f.rb[k];
    s->body = LD64(s->rb + 0x78);
    snprintf(s->name, sizeof s->name, "%s", name);
    s->rest_y = cop_f(s->body + 0x1a4);
    s->found_ns = plat_now_ns();
    LOG("[coop] switch %s %u: plate = body %d of %d (rest %.2f)\n", name, h, k, f.n, s->rest_y);
}
static bool csw_alive(const struct CswSw *s) {
    return cop_alive(s->actor, s->unit, s->unit_id) && (s->hit || (in_window(s->rb) && LD64(s->rb + 0x78) == s->body));
}
static bool csw_signal(uint64_t actor) { return LD32(actor + COP_OUT_SIGNALS) & 1; }
static void csw_set_signal(Cpu *c, uint64_t actor, bool on) {
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = 0, c->x[2] = on;
    guest_call(c, G(COP_A_SET_OUT_SIGNAL));
    *c = saved;
}
// The copy's look follows its signal: a torch's flame (its chemical component), else its "On" / "Off" AS
static void csw_set_visual(Cpu *c, struct CswSw *s, bool on) {
    if (csw_is_torch(s->name)) {
        uint64_t vt = LD64(s->actor), fn = in_window(vt) ? LD64(vt + 0x308) : 0;
        if (!in_window(fn)) return;
        Cpu saved = *c;
        c->x[0] = s->actor;
        guest_call(c, fn);
        uint64_t chm = c->x[0];
        *c = saved;
        if (!in_window(chm)) return;
        if (on) {
            uint64_t p = LD64(chm + 0x20);
            uint32_t flag = in_window(p) ? ((LD32(p + 0x1f0) >> 0x15) & 1) : 0;
            c->x[0] = chm, c->x[1] = flag, c->x[2] = 2, c->x[3] = 0, c->x[4] = 1, c->x[5] = 0;
            guest_call(c, G(COP_A_CHM_IGNITE));
        } else {
            c->x[0] = chm;
            guest_call(c, G(COP_A_CHM_EXTINGUISH));
        }
        *c = saved;
    } else {
        play_as(c, s->actor, on ? "On" : "Off", 0, 0);
    }
}

// (2026-11-14, upstream) The pinwheel copy SPINS: the SwitchWindmill AI action's calc (in its vtable) keeps the blade
// speed at action+0x134, toward MaxRotSpeed (**(action+0x118)) while wind touches it, else down; at >= SwRadTh it plays
// "On" and sets its own output signal. So while another player's pinwheel is on, the copy's speed is kept at the
// maximum: its own AI then spins it, plays On and holds the signal; when theirs stops it slows down and goes off.
static bool csw_windmill_is(uint64_t p, uint64_t actor) {
    if (!in_window(p) || (p & 7) || LD64(p + 8) != actor) return false;
    uint64_t vt = LD64(p);
    if (!in_window(vt)) return false;
    for (int k = 0; k < 0x60; k++)
        if (LD64(vt + (uint64_t)k * 8) == G(COP_A_WINDMILL_CALC)) return true;
    return false;
}
// The pinwheel's SwitchWindmill action: within two pointers of its AI (actor+0x558); 0 when none
static uint64_t csw_windmill_action(uint64_t actor) {
    uint64_t ai = LD64(actor + 0x558);
    if (!in_window(ai) || !in_window(ai + 0x300)) return 0;
    if (csw_windmill_is(ai, actor)) return ai;
    for (uint32_t o = 0; o < 0x300; o += 8) {
        uint64_t p = LD64(ai + o);
        if (!in_window(p) || (p & 7)) continue;
        if (csw_windmill_is(p, actor)) return p;
        for (uint32_t o2 = 0; o2 < 0x200 && in_window(p + 0x200); o2 += 8) {
            uint64_t q = LD64(p + o2);
            if (csw_windmill_is(q, actor)) return q;
        }
    }
    return 0;
}
// true: this switch is a pinwheel copy we spin (its action found, PINSPIN on)
static bool csw_spin_ready(struct CswSw *s) {
    if (!cop_on("SAVAGEWIND_COOP_PINSPIN", &csw_spin_c) || strncmp(s->name, "SwitchWind", 10)) return false;
    if (!s->windmill && !s->windmill_tried) {
        s->windmill_tried = true;
        s->windmill = csw_windmill_action(s->actor);
        LOG("[coop] switch %s %u: pinwheel action %llx%s\n", s->name, s->hash, (unsigned long long)s->windmill,
            s->windmill ? " (the copy will spin)" : " not found: AI freeze instead");
    }
    if (s->windmill && !csw_windmill_is(s->windmill, s->actor)) s->windmill = 0;
    return s->windmill != 0;
}
static void csw_spin(struct CswSw *s) {
    uint64_t mp = LD64(s->windmill + COP_WINDMILL_MAXSPEED);
    float mx = in_window(mp) ? cop_f(mp) : 0.5236f;
    if (!isfinite(mx) || mx <= 0 || mx > 3) mx = 0.5236f;
    if (!(cop_f(s->windmill + COP_WINDMILL_SPEED) >= mx)) cop_stf(s->windmill + COP_WINDMILL_SPEED, mx);
}

// One hit switch, each frame: while it differs from what the other player's made of theirs, set its signal (at most
// once per 0.5 s, for up to 3 s); tell the others when ours changes by itself (a hit here, or its own time-out).
static void csw_hit_frame(Cpu *c, struct CswSw *s, bool together, uint32_t here, uint64_t now) {
    bool on = csw_signal(s->actor);
    bool spin = csw_spin_ready(s);
    for (int i = 0; i < 8; i++) {
        if (csw_hits_in[i].hash != s->hash) continue;
        s->remote_on = csw_hits_in[i].on;  // (what theirs is now: a held switch stays held until they say "off")
        if (spin) {  // (its own AI follows the speed we give it: nothing to inject)
            if (on == csw_hits_in[i].on || now - csw_hits_in[i].at > 5000000000ull) {
                LOG("[coop] switch %s %u: %s here too (spinning copy)\n", s->name, s->hash, on ? "on" : "off");
                csw_hits_in[i].hash = 0;
            }
            continue;
        }
        if (now - csw_hits_in[i].at > 3000000000ull || on == csw_hits_in[i].on) {
            if (on == csw_hits_in[i].on) LOG("[coop] switch %s %u: %s here too\n", s->name, s->hash, on ? "on" : "off");
            else LOG("[coop] switch %s %u: still %s here after 3 s; giving up\n", s->name, s->hash, on ? "on" : "off");
            csw_hits_in[i].hash = 0;
            continue;
        }
        if (now - s->injected_ns > 500000000ull) {
            // (a faked hit does not toggle a crystal; the game's own setEmittingOutputSignal does drive everything wired
            // to it, verified live upstream; the crystal's own colour then stays as it was here.)
            // A pinwheel's AI sets its signal back every frame (it is on only while it spins): while the other
            // player's pinwheel is on, ours has its AI frozen (the actor freeze bit) so the signal we set stays; it is
            // unfrozen when theirs goes off.
            if (csw_is_pinwheel(s->name) && csw_hits_in[i].on && !s->ai_frozen) {
                ST8(s->actor + ENEMY_FLAGS, (uint8_t)(LD8(s->actor + ENEMY_FLAGS) | ENEMY_SKIP_AI));
                s->ai_frozen = true, s->frozen_ns = now;
            }
            csw_set_signal(c, s->actor, csw_hits_in[i].on);
            csw_set_visual(c, s, csw_hits_in[i].on);
            s->injected_ns = now;
            LOG("[coop] switch %s %u: the other player's switch state set here (%s)\n", s->name, s->hash,
                csw_hits_in[i].on ? "on" : "off");
        }
    }
    // (a held switch: let go once theirs is off - ours then matches - or when they are gone from here)
    if (s->ai_frozen && ((!s->remote_on && !on) || !together)) {
        if (on && !s->remote_on) {  // (they went off but ours did not follow yet)
            csw_set_signal(c, s->actor, false);
            s->injected_ns = now;
        }
        csw_set_visual(c, s, false);
        ST8(s->actor + ENEMY_FLAGS, (uint8_t)(LD8(s->actor + ENEMY_FLAGS) & ~ENEMY_SKIP_AI));
        s->ai_frozen = false;
        LOG("[coop] switch %s %u: our pinwheel runs again\n", s->name, s->hash);
    }
    if (spin && s->remote_on && together) {
        if (!s->spinning) LOG("[coop] switch %s %u: the copy spins for the other player\n", s->name, s->hash);
        s->spinning = true;
        csw_spin(s);
        s->injected_ns = now;  // (its On / Off that follow are not ours to send)
    } else if (s->spinning) {
        s->spinning = false;
        s->injected_ns = now;
        LOG("[coop] switch %s %u: the copy slows down by itself\n", s->name, s->hash);
    }
    if (on != s->hit_on) {
        bool ours = now - s->injected_ns > 1500000000ull && now - s->found_ns > 1000000000ull;
        LOG("[coop] switch %s %u: %s%s\n", s->name, s->hash, on ? "on" : "off", ours ? " (here)" : "");
        if (ours && together) {
            CopEvSwitch e = {s->hash, here, (uint8_t)on, {0}};
            bool sent = coop_net_send_event(COP_EV_SWITCH_HIT, &e, sizeof e);
            LOG("[coop] switch %s %u: told the other players%s\n", s->name, s->hash, sent ? "" : " (queue full)");
        }
    }
    s->hit_on = on;
}
static void csw_send(struct CswSw *s, bool on, uint32_t area, uint64_t now) {
    CopEvSwitch e = {s->hash, area, (uint8_t)on, {0}};
    if (coop_net_send_event(COP_EV_SWITCH, &e, sizeof e)) {
        if (on != s->pressed_sent) LOG("[coop] switch %s %u: pressed here: %s (told the others)\n", s->name, s->hash, on ? "on" : "off");
        s->pressed_sent = on, s->sent_ns = now;
    }
}

// Drops every pointer and baseline (the actors are gone: a save load, an area change)
static void csw_drop(void) {
    if (csw_n) LOG("[coop] switches: %d forgotten (area change or load)\n", csw_n);
    csw_n = 0;
    memset(csw_remote, 0, sizeof csw_remote);
    memset(csw_hits_in, 0, sizeof csw_hits_in);
    memset(cdr_open, 0, sizeof cdr_open);
    memset(cdr_seen, 0, sizeof cdr_seen);
}
// The generation (and the area) first: events that arrive before the frame look at the new area's tables
static bool csw_sync(uint64_t now, uint32_t *here) {
    bool ready = cop_gate(now, here);
    if (csw_gen != cop_g.gen) csw_gen = cop_g.gen, csw_drop();
    return ready;
}

// (share_event, game thread) COP_EV_SWITCH / COP_EV_SWITCH_HIT from player `origin`
static void switches_event(uint16_t type, const uint8_t *data, int len, int origin) {
    if (len != (int)sizeof(CopEvSwitch) || !csw_on() || load_on) return;
    CopEvSwitch e;
    memcpy(&e, data, sizeof e);
    uint64_t now = plat_now_ns();
    uint32_t here;
    csw_sync(now, &here);
    if (e.area != here || e.on > 1) return;
    if (type == COP_EV_SWITCH_HIT) {
        int k = -1;
        for (int i = 0; i < 8 && k < 0; i++)
            if (csw_hits_in[i].hash == e.hash) k = i;
        for (int i = 0; i < 8 && k < 0; i++)
            if (!csw_hits_in[i].hash || now - csw_hits_in[i].at > 3000000000ull) k = i;
        if (k < 0) return;
        csw_hits_in[k].hash = e.hash, csw_hits_in[k].on = e.on, csw_hits_in[k].at = now;
        LOG("[coop] switch %u: player %d hit it (now %s there)\n", e.hash, origin, e.on ? "on" : "off");
        return;
    }
    int k = -1;
    for (int i = 0; i < CSW_REMOTE_MAX; i++)
        if (csw_remote[i].hash == e.hash && csw_remote[i].origin == (uint8_t)origin) { k = i; break; }
    if (k < 0)
        for (int i = 0; i < CSW_REMOTE_MAX; i++)
            if (!csw_remote[i].hash || csw_remote[i].until < now) { k = i; break; }
    if (k < 0) return;
    if (!e.on) csw_remote[k].hash = 0, csw_remote[k].until = 0;
    else csw_remote[k].hash = e.hash, csw_remote[k].origin = (uint8_t)origin, csw_remote[k].until = now + CSW_HOLD_NS;
    LOG("[coop] switch %u: player %d's is %s\n", e.hash, origin, e.on ? "pressed" : "released");
}

static void csw_frame(Cpu *c, uint64_t now, uint32_t here) {
    bool together = cop_others(here) > 0;
    static bool was_together;
    bool joined_shrine = together && !was_together && !strncmp(cop_g.text, "CDungeon", 8) && coop_net_is_host() && cwp_on();
    was_together = together;
    if (!together) {
        for (int i = 0; i < csw_n; i++) {
            csw_sws[i].holding = false, csw_sws[i].pressed_sent = false, csw_sws[i].remote_on = false;
            if (csw_sws[i].ai_frozen && csw_alive(&csw_sws[i])) {  // (the others are gone: our held switch runs again)
                ST8(csw_sws[i].actor + ENEMY_FLAGS, (uint8_t)(LD8(csw_sws[i].actor + ENEMY_FLAGS) & ~ENEMY_SKIP_AI));
                csw_sws[i].ai_frozen = false;
                LOG("[coop] switch %s %u: the other players are gone; ours runs again\n", csw_sws[i].name, csw_sws[i].hash);
            }
        }
        memset(csw_remote, 0, sizeof csw_remote);
        return;
    }
    static uint64_t look_ns;
    if (now >= look_ns) {
        csw_budget = 4;
        cop_walk(c, csw_want, csw_found);
        look_ns = now + (csw_budget > 0 ? 1000000000ull : 100000000ull);
    }
    for (int i = 0; i < csw_n; i++) {
        struct CswSw *s = &csw_sws[i];
        if (!csw_alive(s)) { csw_sws[i--] = csw_sws[--csw_n]; continue; }
        if (s->hit) {
            if (joined_shrine && s->hit_on && !csw_is_pinwheel(s->name) && now - s->found_ns > 1500000000ull) {
                CopEvSwitch e = {s->hash, here, 1, {0}};
                coop_net_send_event(COP_EV_SWITCH_HIT, &e, sizeof e);
                LOG("[coop] switch %s %u: host shared active shrine switch on join\n", s->name, s->hash);
            }
            csw_hit_frame(c, s, together, here, now);
            continue;
        }
        float y = cop_f(s->body + 0x1a4);
        bool hold = false;
        for (int k = 0; k < CSW_REMOTE_MAX; k++) hold |= csw_remote[k].hash == s->hash && csw_remote[k].until > now;
        if (hold != s->holding) {
            if (hold) s->low_y = y;
            LOG("[coop] switch %s %u: %s (plate %.2f, rest %.2f, lowest %.2f)\n", s->name, s->hash,
                hold ? "held down for the other player" : "let go", y, s->rest_y, s->low_y);
            if (!hold) s->released_ns = now;
            s->holding = hold;
        }
        if (hold) {
            if (y < s->low_y) s->low_y = y;
            cop_rb_unfix(c, s->rb);
            // A plate at rest is asleep, and a velocity alone does not wake it (only the first press after a load moved
            // it: POCO, 2026-11-30). Set a little lower it wakes, and the velocity takes it down to its stop.
            if (s->rest_y - y < CSW_PRESSED_M && now - s->nudged_ns > 250000000ull) {
                float pos[3], rot[4], m[12];
                memcpy(pos, (const void *)(uintptr_t)(s->body + 0x1a0), sizeof pos);
                memcpy(rot, (const void *)(uintptr_t)(s->body + 0x1d0), sizeof rot);
                pos[1] -= 0.1f;
                obj_quat_mtx(rot, pos, m);
                cop_rb_set_transform(c, s->rb, m);
                s->nudged_ns = now;
            }
            static const float down[3] = {0, -3.0f, 0};
            cop_rb_set_linvel(c, s->rb, down);
        } else if (y > s->rest_y && now - s->released_ns > CSW_GRACE_NS) {
            s->rest_y = y;
        }
        bool pressed = !hold && now - s->released_ns > CSW_GRACE_NS && s->rest_y - y > CSW_PRESSED_M;
        if (pressed && (!s->pressed_sent || now - s->sent_ns > CSW_REFRESH_NS)) csw_send(s, true, here, now);
        else if (!pressed && s->pressed_sent && !hold) csw_send(s, false, here, now);
    }
}

// Every frame (game thread, with a world up; net_frame, after the figures were moved and animated): doors and switches
static void switches_frame(Cpu *c, uint64_t pinfo) {
    if (!enemies_ready()) return;  // (actor_hash needs the HashId string: 1.9.0's)
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ready = csw_sync(now, &here);
    if (!ready || framepace_in_menu()) return;
    cdoors_frame(c, pinfo, now);
    if (csw_on()) csw_frame(c, now, here);
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void switches_reset(void) {
    memset(csw_sws, 0, sizeof csw_sws), csw_n = 0, csw_gen = 0;
    memset(csw_remote, 0, sizeof csw_remote), memset(csw_hits_in, 0, sizeof csw_hits_in);
    memset(cdr_open, 0, sizeof cdr_open), memset(cdr_seen, 0, sizeof cdr_seen);
    memset(&cop_g, 0, sizeof cop_g), memset(&cop_t, 0, sizeof cop_t);
    cop_mem = 0, cop_c = NULL;
}
