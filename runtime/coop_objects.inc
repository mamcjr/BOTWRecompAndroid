// Part of runtime/coop.c (included there, same translation unit): shared physics objects and breakables (1.9.0).
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/objects.inc (rb_*, obj_*, EV_OBJ, carried objects, breakables, objects_frame).
// Elsewhere: far breaks (things broken while the players are apart) and the Korok Leaf's gust on rafts (coop_gusts.inc), tilt
// mazes (coop_gyro.inc), the avatar's and the horse's collision bodies (coop_collide.inc: it also hooks the claim rule here,
// ccol_calm_off). Not ported: dev commands.
// Added here: a claim for what our Magnesis holds (the manager names it; the reference waits until it has moved).
//
// Rule: inside a shrine several players are in (and in the overworld within 120 m of another player), every placed
// object with a map HashId and a main rigid body (boxes, blocks, balls, barrels, doors...) is shared. Whichever game
// moves it takes it (a claim with a generation; the newer wins, a tie: the lower player id) and sends its pose and
// velocity 20 times a second; the other games hold their copy there. If our player moves a copy another side owns (it
// ends a frame > OBJ_CLAIM_M from where we put it), we take it over with a newer claim. Owners keep their objects (no
// time-out: a door that one side opened must not be closed again by the other side's logic).
// - Carried overhead: claimed at once and flagged; the other games' copy follows the carrier's real object, without
//   claims (the reference parks it out of sight and shows a prop puppet, which this overlay does not have). Three frames
//   after the hold ends the carrier sends a reliable release event (pose + velocity): the copies fly on their own
//   physics until they rest, then follow again.
// - Held by our Magnesis, frozen by our Stasis: claimed at once too (Stasis: the copies are fixed there, coop_runes.inc).
// - Breakables: one that vanishes near a player while we are together goes out as an event; the other games break their
//   copy the game's way (life 0: effect, sound, its own drops), or delete it when it has no life to take.
// More than two players: all of it (coop_net merges the claims on the host). The host's rail lifts (coop_water.inc
// rails_fill) travel in the same list, first.
//
// Writing a body: a resting body is FIXED and ignores raw writes to its havok transform, so a copy only ever moves by
// the game's RigidBody wrapper calls, from the game thread (rt_coop_frame). The wrapper (havok body +0x18, back pointer
// wrapper +0x78) keeps the new transform / velocity in its motion accessor and queues itself under its own lock (+0x28)
// for the physics step, so this is safe while physics threads run; the havok transform (body +0x1a0) only shows it
// after that step. Nothing is written while a menu stands the game's clock still, while a save loads, or to a body whose
// actor / wrapper / body chain no longer matches; a resting copy that matches is left alone (holding it wakes it up, and
// in a stack the others then push it around). Sensor bodies (+0x68 bit 0) are skipped.
// SAVAGEWIND_COOP_OBJECTS=0: off; the reference's _CARRY, _BREAK, _BREAK_LOOT, _HINGE, _CRATES, _CHESTOBJ =0 keep their
// names; SAVAGEWIND_COOP_MAGNECLAIM=0: no claim by Magnesis. LARECOMP_COOP_OBJLOG=1: a status line every 10 s.
//
// Game side (1.9.0): setTransform(rb, Matrix34f *, bool propagate), setLinearVelocity(s0 epsilon, rb, Vec3 *),
// setFixed(rb, bool fixed, bool keep) (flags +0x68: 0x40000 asked, 0x80000 is fixed). An actor's main havok body is
// *(*(actor+0x190)+0x78). What Link holds overhead is *(player actor+0x88). The Magnesis manager *(0x7001e15f18) +0x318
// is the AI action holding the object (its actor at +8; taken and released with an atomic swap, disassembly of
// 0x7000b99ee4). Actor vfunc +0x2b8: the life's address.
#define A_RB_SET_TRANSFORM 0x70012d3d24ull
#define A_RB_SET_LINVEL 0x70012d3210ull
#define A_RB_SET_FIXED 0x70012d316cull
#define A_MAGNE_MGR 0x7001e15f18ull
#define MAGNE_HOLDER 0x318
#define A_ACTOR_LIFE_VF 0x2b8
#define RB_FLAGS 0x68
#define RB_FIXED 0x80000u
#define RB_FIX_ANY 0xc0000u  // (is fixed, or asked to be)
#define OBJ_MAX 160
#define OBJ_NO_MAX 256
#define OBJ_MOVE_M 0.20f    // our copy moved this far from where it rested: ours now (when nobody owns it)
#define OBJ_CLAIM_M 0.50f   // a followed copy ended a frame this far from where we put it: our player moved it
#define OBJ_CALM_NS 1500000000ull    // after an object changed hands: no claim of ours for this long
#define OBJ_VEL_MAX 25.0f            // m/s: a faster sample is a jump (a teleport, a reset), sent as 0
#define OBJ_SETTLE_NS 3000000000ull  // after an object is found / the world is up: no claims (spawn settling)
#define OBJ_STALE_S 1.5              // the owner's pose this old: stop holding the copy
// Objects on a hinge (seesaws, hinged doors, gears, the dynamic fence) barely move their centre when they swing, and the
// hinge solver kicks a copy we set in place: a claim needs larger moves that last OBJ_HINGE_FRAMES looks in a row, and a
// longer calm period. SAVAGEWIND_COOP_HINGE=0: the normal rules.
#define OBJ_HINGE_MOVE_M 0.35f
#define OBJ_HINGE_CLAIM_M 0.80f
#define OBJ_HINGE_FRAMES 8
#define OBJ_HINGE_CALM_NS 4000000000ull
#define OBJ_FREE_NS 6000000000ull   // a released copy flies by itself at most this long
#define OBJ_GONE_NS 8000000000ull   // a break this soon after the release is shared, whatever the thing is
#define OBJECTS_EV 8                // the reference's EV_OBJ (coop_net.c EV_NUM_OBJ)
#define OBJECTS_EV_RELEASE 1
#define OBJECTS_EV_GONE 2
typedef struct {
    uint32_t hash;
    uint16_t gen;
    uint8_t kind, pad;  // pad 1: an overworld hash
    float pos[3], rot[4], vel[3];
} ObjectsEv;
_Static_assert(sizeof(ObjectsEv) == 48, "wire format of EV_OBJ (the reference's)");

// (coop_share.inc, coop_runes.inc)
static bool share_paused(void);
static uint32_t share_area(char *out, size_t cap);
static bool runes_stasis_on(void);
static uint64_t runes_stasis_target(Cpu *c);
static void runes_stasis_fx(Cpu *c, uint64_t actor, bool start);
static bool cwp_on(void);  // (coop_water.inc: capstans are handled there)
static int rails_fill(Cpu *c, CoopObject *out, int max);
static bool gyro_maze_ball(uint32_t hash, bool *driving);  // (coop_gyro.inc)
static bool gyro_partner_tilting(void);
static bool ccol_calm_off(const char *name, const float pos[3], const float me[3], int owner);  // (coop_collide.inc)

static struct Obj {
    uint32_t hash;
    uint64_t actor, unit, rb, body;
    uint32_t unit_id;
    char name[40];
    int owner;              // 0 nobody, 1 us, 2 another player
    int8_t opid;            // owner 2: which player (the copy can change hands between two others)
    uint16_t gen;           // the claim's generation (ours or theirs)
    float rest[3];          // where it rested when nobody owned it
    float last[3], vel[3];  // last sample, and the velocity from the last two
    uint64_t last_ns, found_ns, moved_ns, changed_ns;
    float put[3];           // where we put it last frame (following)
    bool have_put;
    bool matched;           // following: resting where they have it, and let go of
    bool carried;           // our player holds it overhead
    int release_wait;       // frames until we send its release (the throw's velocity needs two samples)
    uint64_t released_ns;   // when it was let go (ours sent / theirs received): a break soon after is shared
    bool held_there;        // another player carries it: our copy follows their hands
    uint64_t held_ns;       // ... last seen so
    uint64_t free_until_ns, free_rest_ns;  // released there: our copy flies by itself until it rests (or then)
    uint64_t driven_ns;     // when we last put it where the other player has it (following)
    uint64_t kill_ns;       // broken because the other player's broke: removed by force if still here then
    uint64_t sm_ns;         // (obj_smooth) when the other player's last sample was taken, its rotation, how fast it turns
    float sm_rot[4], sm_w[3];
    bool stasis;            // our Stasis holds it (we own it and send COOP_OBJ_STASIS)
    bool frozen_there;      // the other player's Stasis holds it: our copy is fixed at their pose
    bool magne;             // our Magnesis holds it
    bool hinged;            // a seesaw / hinged door / fence / gear
    uint8_t claim_frames;   // consecutive looks a claim condition held (hinged objects need OBJ_HINGE_FRAMES)
} objs[OBJ_MAX];
static int obj_n;
static struct { uint64_t actor, next_ns; uint32_t id; } obj_no[OBJ_NO_MAX];  // looked at, not shareable (asked again later)
static int obj_no_n, obj_no_next;
static uint32_t obj_area, obj_loads;
static uint64_t obj_world_since, obj_look_ns, obj_log_ns;  // (obj_world_since 0: loading)
static uint64_t obj_mem;  // guest scratch: a Matrix34f and a Vec3 (reset on reboot)
static int obj_code_ok = -1;
static unsigned obj_said;  // (log lines of this run: capped, a fight over an object must not flood the log)
static Cpu *obj_cur_c;     // for the scan's callbacks
static float obj_cur_me[3];
static bool obj_cur_overworld;
static int obj_budget;
static uint64_t obj_cur_now;
#define OBJ_LOG(...) do { if (obj_said < 1500) obj_said++, LOG(__VA_ARGS__); } while (0)

static bool obj_sw(const char *env, int *cache) {  // (the reference's look_on: on unless "=0", read once)
    if (*cache < 0) *cache = !(getenv(env) && !strcmp(getenv(env), "0"));
    return *cache;
}
static bool objects_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_OBJECTS", &on); }
static bool obj_carry_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_CARRY", &on); }
static bool brk_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_BREAK", &on); }
static bool brk_loot_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_BREAK_LOOT", &on); }

// The first instructions of what is called here, as in 1.9.0 (coop.c's own table covers its functions only)
static bool objects_code(void) {
    static const struct { uint64_t addr; uint32_t word; } want[] = {
        {A_RB_SET_TRANSFORM, 0xa9bd7bfd},  // stp x29, x30, [sp, #-0x30]!
        {A_RB_SET_LINVEL, 0xfc1d0fe8},     // str d8, [sp, #-0x30]!
        {A_RB_SET_FIXED, 0xa9bd7bfd},      // stp x29, x30, [sp, #-0x30]!
    };
    if (obj_code_ok < 0) {
        obj_code_ok = 1;
        for (size_t i = 0; i < sizeof want / sizeof *want; i++)
            if (LD32(G(want[i].addr)) != want[i].word) obj_code_ok = 0;
        if (!obj_code_ok) LOG("[coop] objects: 1.9.0's code differs: off\n");
    }
    return obj_code_ok > 0;
}

// ---- the physics wrapper
static uint64_t obj_actor_rb(uint64_t a) {  // the wrapper of the actor's main body, or 0
    if (!in_window(a) || !in_window(a + 0x1000)) return 0;
    uint64_t pi = LD64(a + 0x190), body = in_window(pi) ? LD64(pi + 0x78) : 0;
    if (!in_window(body) || LD64(body) != G(A_RIGID_BODY_VT)) return 0;
    uint64_t rb = LD64(body + 0x18);
    return in_window(rb) && LD64(rb + 0x78) == body && !(LD32(rb + RB_FLAGS) & 1) && in_window(LD64(rb + 0xb8)) ? rb : 0;
}
static bool obj_scratch(void) {
    if (!obj_mem) obj_mem = (uint64_t)(uintptr_t)hle_alloc(0x80);
    return obj_mem != 0;
}
static void obj_rb_transform(Cpu *c, uint64_t rb, const float m[12]) {
    if (!obj_scratch()) return;
    memcpy((void *)(uintptr_t)obj_mem, m, 48);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = obj_mem, c->x[2] = 1;
    guest_call(c, G(A_RB_SET_TRANSFORM));
    *c = saved;
}
static void obj_rb_linvel(Cpu *c, uint64_t rb, const float v[3]) {
    if (!obj_scratch()) return;
    memcpy((void *)(uintptr_t)(obj_mem + 0x40), v, 12);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = obj_mem + 0x40;
    memset(&c->v[0], 0, 16);  // (s0: epsilon 0)
    guest_call(c, G(A_RB_SET_LINVEL));
    *c = saved;
}
static void obj_rb_fix(Cpu *c, uint64_t rb, bool fixed) {
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = fixed, c->x[2] = 0;
    guest_call(c, G(A_RB_SET_FIXED));
    *c = saved;
}
static void obj_quat_mtx(const float q[4], const float p[3], float m[12]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), p[0],
                   2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), p[1],
                   2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), p[2]};
    memcpy(m, r, sizeof r);
}
static float obj_dist(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
static const float obj_zero[3] = {0, 0, 0};
// The copy to pos / rot, moving at vel (a fixed body would ignore it)
static void obj_put(Cpu *c, struct Obj *o, const float pos[3], const float rot[4], const float vel[3]) {
    float m[12];
    if (LD32(o->rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, o->rb, false);
    obj_quat_mtx(rot, pos, m);
    obj_rb_transform(c, o->rb, m);
    obj_rb_linvel(c, o->rb, vel);
}

// The copy of an object another player moves: their samples come about 20 times a second, our frames 30 or 60. The
// rotation goes on at the turning speed of their last two samples, and what is left of the last position's and
// rotation's error goes away over about 0.1 s instead of in one jump (a rock seen to slide: the user, 2026-11-30). Not for
// hinged parts, nor beyond OBJ_SMOOTH_M (put there at once, as before). SAVAGEWIND_COOP_OBJSMOOTH=0: off.
#define OBJ_SMOOTH_M 2.5f
static void obj_quat_mul(const float a[4], const float b[4], float o[4]) {
    float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                  a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    memcpy(o, r, sizeof r);
}
static void obj_smooth(struct Obj *o, const CoopObject *ro, const float pos[3], float to[3], float rot[4], float lead, uint64_t now) {
    static int on = -1;
    memcpy(rot, ro->rot, 16);
    if (!obj_sw("SAVAGEWIND_COOP_OBJSMOOTH", &on) || o->hinged) return;
    uint64_t at = now - (uint64_t)(lead * 1e9f);
    double dt = o->sm_ns ? (double)(int64_t)(at - o->sm_ns) / 1e9 : 0;
    if (!o->sm_ns || dt > 0.5 || dt < 0) {  // (the first look)
        memcpy(o->sm_rot, ro->rot, 16), memset(o->sm_w, 0, sizeof o->sm_w), o->sm_ns = at;
    } else if (dt > 0.02) {  // a new sample: how fast it turns
        float inv[4] = {-o->sm_rot[0], -o->sm_rot[1], -o->sm_rot[2], o->sm_rot[3]}, d[4];
        obj_quat_mul(ro->rot, inv, d);
        if (d[3] < 0) d[0] = -d[0], d[1] = -d[1], d[2] = -d[2], d[3] = -d[3];
        float s = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), ang = 2 * atan2f(s, d[3]);
        for (int k = 0; k < 3; k++) o->sm_w[k] = s > 1e-5f ? d[k] / s * ang / (float)dt : 0;
        memcpy(o->sm_rot, ro->rot, 16), o->sm_ns = at;
    }
    float w = sqrtf(o->sm_w[0] * o->sm_w[0] + o->sm_w[1] * o->sm_w[1] + o->sm_w[2] * o->sm_w[2]);
    if (w > 0.01f && w < 40 && lead > 0) {
        float h = w * lead / 2, q[4] = {o->sm_w[0] / w * sinf(h), o->sm_w[1] / w * sinf(h), o->sm_w[2] / w * sinf(h), cosf(h)};
        obj_quat_mul(q, ro->rot, rot);
    }
    float fdt = o->driven_ns && now - o->driven_ns < 200000000ull ? (float)(now - o->driven_ns) / 1e9f : 0;
    float err = obj_dist(pos, to);
    if (fdt <= 0 || !(err < OBJ_SMOOTH_M)) return;  // (just taken up, or far: there at once)
    float k = 1 - expf(-fdt / 0.045f);
    for (int i = 0; i < 3; i++) to[i] = pos[i] + (to[i] - pos[i]) * k;
    const float *cur = (const float *)(uintptr_t)(o->body + 0x1d0);
    float dot = cur[0] * rot[0] + cur[1] * rot[1] + cur[2] * rot[2] + cur[3] * rot[3], n = 0;
    for (int i = 0; i < 4; i++) rot[i] = cur[i] + ((dot < 0 ? -rot[i] : rot[i]) - cur[i]) * k, n += rot[i] * rot[i];
    n = sqrtf(n);
    if (!(n > 0.1f)) { memcpy(rot, ro->rot, 16); return; }
    for (int i = 0; i < 4; i++) rot[i] /= n;
}

// ---- which actors
static bool obj_is_hinged(const char *n) {
    static const char *const parts[] = {"Seesaw", "HingeBoard", "FenceDynamic", "DoorStone", "DoorIron", "IronDoor",
                                        "SwitchGear", "SpurGear", "Capstan", "WaterWheel", "BoardStone", "StageWood_A_06"};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++)
        if (strstr(n, parts[i])) return true;
    return false;
}
static bool obj_is_ball(const char *n) {
    return !strncmp(n, "AncientBall", 11) || !strncmp(n, "StoneBall", 9) || !strncmp(n, "IronBall", 8) ||
           !strncmp(n, "ElectricBall", 12) || !strncmp(n, "DgnObj_AncientBall_", 19) || !strncmp(n, "DgnObj_StoneBall", 16) ||
           !strncmp(n, "DgnObj_IronBall", 15) || !strncmp(n, "DgnObj_SpikeBall", 16);
}
static bool obj_name(const char *n) {
    static int chest = -1, crates = -1;
    if (!strncmp(n, "DgnObj_SwitchCapstan_", 21) && cwp_on()) return false;
    // (the sockets AncientBallSwitch* only check what lies in them)
    if (!strncmp(n, "AncientBallSwitch", 17)) return false;
    if (!strncmp(n, "TBox_", 5)) return obj_sw("SAVAGEWIND_COOP_CHESTOBJ", &chest);  // (a metal chest moved with Magnesis)
    if (!strncmp(n, "AncientBall", 11) || !strncmp(n, "StoneBall", 9) || !strncmp(n, "IronBall", 8) ||
        !strncmp(n, "ElectricBall", 12) || !strncmp(n, "Barrel", 6) || !strcmp(n, "Pot") ||
        !strncmp(n, "RockRoll", 8) || !strncmp(n, "FldObj_PushRock", 15) || !strncmp(n, "FldObj_BoardIron", 16) ||
        !strncmp(n, "FldObj_KorokStone", 17) || !strncmp(n, "BoxWater", 8))
        return true;
    if (!strncmp(n, "Kibako", 6)) return obj_sw("SAVAGEWIND_COOP_CRATES", &crates);  // (wooden crates)
    if (strncmp(n, "Obj_", 4) && strncmp(n, "DgnObj_", 7)) return false;
    // (architecture, lights, water, the entrance / goal machinery, trees / plants / rocks: they never move or must not be
    // shared; BoxShutter: each game's own machinery moves them, shared they changed hands 2700 times; SwitchStep: floor
    // switches; IceMakerBlock: Cryonis, coop_runes.inc)
    static const char *const skip[] = {"DgnObj_Hrl_", "DgnObj_hrl_", "DgnObj_DungeonWater", "DgnObj_DungeonLava",
                                       "DgnObj_Pillar", "DgnObj_Entrance", "DgnObj_Goal", "DgnObj_Warp", "DgnObj_DownloadTerminal",
                                       "DgnMrgPrt", "DgnObj_SwitchStep", "Obj_Tree", "Obj_Plant", "Obj_Flower",
                                       "Obj_Mineral", "Obj_Rock", "Obj_IceMakerBlock", "DgnObj_BoxShutter"};
    for (size_t i = 0; i < sizeof skip / sizeof *skip; i++)
        if (!strncmp(n, skip[i], strlen(skip[i]))) return false;
    return true;
}
// Shared physics objects that break: pots, barrels, breakable iron crates, wooden crates, hidden barrels, Korok pots,
// shrine stone barrels
static bool obj_breakable(const char *n) {
    return !strcmp(n, "Pot") || !strncmp(n, "Barrel", 6) || !strncmp(n, "Obj_BarrelOld", 13) ||
           !strncmp(n, "Obj_BreakBox", 12) || !strncmp(n, "Obj_HideBarrel", 14) || !strncmp(n, "Obj_KorokPot", 12) ||
           !strncmp(n, "DgnObj_StoneBarrel", 18) || !strncmp(n, "Kibako", 6) || !strncmp(n, "DgnObj_KibakoDungeon", 20);
}
// Things that never move and only break (no pose sync; their own small table): ore deposits, breakable rocks, cracked
// walls, rock covers, town pots, wooden scaffolds, ice
static bool brk_delete_only(const char *n) { return !strcmp(n, "IceBlock") || !strcmp(n, "IceWall"); }  // (melts by volume: no life)
static bool brk_only_name(const char *n) {
    if (brk_delete_only(n)) return true;
    if (!strncmp(n, "Obj_Mineral", 11) || !strncmp(n, "BreakableRock", 13) || !strncmp(n, "FldObj_BreakableRock", 20) ||
        !strncmp(n, "Obj_RockCover", 13) || !strncmp(n, "FldObj_ScaffoldWoodBreak", 24) || !strncmp(n, "BlockCrack", 10))
        return true;
    return !strncmp(n, "TwnObj_", 7) && strstr(n, "Pot_") && strstr(n, "_Act_");
}
static int obj_want(const char *n) { return obj_name(n) || (brk_on() && brk_only_name(n)) ? 0 : -1; }

// ---- other players near us
struct ObjNear { int n; int pid[COOP_MAX_PLAYERS]; float pos[COOP_MAX_PLAYERS][3]; };
static void obj_near_players(struct ObjNear *nr, uint32_t here, bool shrine, bool overworld, const float me[3]) {
    nr->n = 0;
    uint32_t w = coop_net_world_players(3.0);
    for (int p = 0; p < COOP_MAX_PLAYERS; p++) {
        if (!(w >> p & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(p);
        bool ok = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        if (!ok || age >= 3.0 || !(rs.flags & COOP_FLAG_IN_WORLD) || rs.area != here) continue;
        if (!shrine && !(overworld && obj_dist(me, rs.pos) < 120.0f)) continue;
        nr->pid[nr->n] = p;
        memcpy(nr->pos[nr->n++], rs.pos, 12);
    }
}
static bool obj_near_any(const struct ObjNear *nr, const float me[3], const float p[3], float r) {
    if (obj_dist(p, me) < r) return true;
    for (int i = 0; i < nr->n; i++)
        if (obj_dist(p, nr->pos[i]) < r) return true;
    return false;
}

// ---- the tables
#define BRK_NEAR_M 28.0f           // a vanish this close to OUR Link is a break (an ore unloaded at 33 m, 2026-12-01; the others'
                                   // breaks come from their own games)
#define BRK_WAIT_NS 250000000ull   // a vanish is sent after this (a load in between drops it)
#define BRK_MASS 6                 // more vanishes than this within the wait: a load, nothing sent
#define BRK_KILL_NS 1500000000ull  // the game's break did not remove our copy by then: delete it
#define BRK_MAX 128
static struct Brk {
    uint32_t hash;  // 0: an actor without a HashId (kept so that the walk does not ask again)
    uint64_t actor, unit;
    uint32_t unit_id;
    char name[40];
    float pos[3];
    uint64_t kill_ns;
} brks[BRK_MAX];
static int brk_n;
static struct { uint32_t hash; uint16_t gen; float pos[3]; uint64_t at_ns; char name[40]; } brk_pend[BRK_MASS];
static int brk_pend_n, brk_pend_over;

static bool obj_actor_alive(uint64_t actor, uint64_t unit, uint32_t unit_id) {
    return in_window(actor) && in_window(unit) && LD32(unit + UNIT_ID) == unit_id && LD64(unit + UNIT_ACTOR) == actor &&
           LD8(actor + PROC_STATE) != 3;
}
static bool obj_alive(const struct Obj *o) {
    return obj_actor_alive(o->actor, o->unit, o->unit_id) && LD64(o->rb + 0x78) == o->body &&
           LD64(o->body) == G(A_RIGID_BODY_VT) && LD64(o->body + 0x18) == o->rb;
}
static bool brk_alive(const struct Brk *b) { return obj_actor_alive(b->actor, b->unit, b->unit_id); }

static void obj_seen(uint64_t a, const char *name) {
    Cpu *c = obj_cur_c;
    bool only = brk_only_name(name);
    float p[3];
    if (only) {
        for (int i = 0; i < brk_n; i++)
            if (brks[i].actor == a) return;
        if (obj_budget <= 0 || brk_n == BRK_MAX || enemy_dist(a, obj_cur_me, p) > 80.0f) return;
        obj_budget--;
        struct Brk *b = &brks[brk_n++];
        memset(b, 0, sizeof *b);
        b->hash = actor_hash(c, a), b->actor = a, b->unit = LD64(a + PROC_UNIT), b->unit_id = LD32(a + PROC_ID);
        snprintf(b->name, sizeof b->name, "%s", name);
        memcpy(b->pos, p, 12);
        return;
    }
    for (int i = 0; i < obj_n; i++)
        if (objs[i].actor == a) return;
    if (obj_budget <= 0 || obj_n == OBJ_MAX) return;
    if (obj_cur_overworld && enemy_dist(a, obj_cur_me, p) > 80.0f) return;
    uint32_t id = LD32(a + PROC_ID);
    int no = 0;
    while (no < obj_no_n && !(obj_no[no].actor == a && obj_no[no].id == id)) no++;
    if (no < obj_no_n && obj_cur_now < obj_no[no].next_ns) return;
    obj_budget--;
    uint32_t h = actor_hash(c, a);
    uint64_t rb = h ? obj_actor_rb(a) : 0;
    if (!rb) {  // (nothing to share: made at run time, or without a main body - a dormant one may get it later)
        if (no == obj_no_n) no = obj_no_n < OBJ_NO_MAX ? obj_no_n++ : (obj_no_next++ % OBJ_NO_MAX);
        obj_no[no].actor = a, obj_no[no].id = id, obj_no[no].next_ns = obj_cur_now + (h ? 3000000000ull : 60000000000ull);
        return;
    }
    static int hinge = -1;
    struct Obj *o = &objs[obj_n++];
    memset(o, 0, sizeof *o);
    o->hash = h, o->actor = a, o->unit = LD64(a + PROC_UNIT), o->unit_id = id, o->rb = rb;
    o->body = LD64(rb + 0x78);
    snprintf(o->name, sizeof o->name, "%s", name);
    o->hinged = obj_sw("SAVAGEWIND_COOP_HINGE", &hinge) && obj_is_hinged(name);
    memcpy(o->rest, (void *)(uintptr_t)(o->body + 0x1a0), 12);
    memcpy(o->last, o->rest, 12);
    o->found_ns = o->last_ns = obj_cur_now;
}

static void brk_pend_drop(const char *why) {
    if (brk_pend_n || brk_pend_over)
        OBJ_LOG("[coop] break: %d vanished object(s) not sent (%s)\n", brk_pend_n + brk_pend_over, why);
    brk_pend_n = brk_pend_over = 0;
}
// Host state only: the actors are gone, or not to be touched
static void objects_forget(const char *why) {
    if (obj_n || brk_n) OBJ_LOG("[coop] objects: %d objects, %d breakables forgotten (%s)\n", obj_n, brk_n, why);
    obj_n = brk_n = obj_no_n = 0;
    brk_pend_drop(why);
    coop_net_set_objects((const CoopObject[1]){{0}}, 0);
}

// ---- breakables
static void brk_vanished(uint32_t hash, uint16_t gen, const char *name, const float pos[3], uint64_t now, const char *why) {
    if (!hash) return;
    if (brk_pend_n == BRK_MASS) { brk_pend_over++; return; }
    brk_pend[brk_pend_n].hash = hash, brk_pend[brk_pend_n].gen = gen, brk_pend[brk_pend_n].at_ns = now;
    memcpy(brk_pend[brk_pend_n].pos, pos, 12);
    snprintf(brk_pend[brk_pend_n].name, sizeof brk_pend[brk_pend_n].name, "%s", name);
    brk_pend_n++;
    OBJ_LOG("[coop] break: %s %u broke here (%s) at %.1f %.1f %.1f\n", name, hash, why, pos[0], pos[1], pos[2]);
}
static void cfb_add(uint32_t hash, const char *name, const char *why);  // (coop_gusts.inc)
static bool cfb_on(void);
static void brk_pend_flush(uint64_t now, bool overworld) {
    if (brk_pend_over) { brk_pend_drop("too many at once: a load or an unload"); return; }
    for (int i = 0; i < brk_pend_n; i++) {
        if (now - brk_pend[i].at_ns < BRK_WAIT_NS) continue;
        ObjectsEv e;
        memset(&e, 0, sizeof e);
        e.hash = brk_pend[i].hash, e.gen = brk_pend[i].gen, e.kind = OBJECTS_EV_GONE, e.rot[3] = 1;
        e.pad = overworld;  // (1: the reference remembers it for when the thing loads there)
        memcpy(e.pos, brk_pend[i].pos, 12);
        bool ok = coop_net_send_event(OBJECTS_EV, &e, sizeof e);
        if (ok && overworld && cfb_on()) cfb_add(e.hash, brk_pend[i].name, "broken here");  // (as the others remember it)
        OBJ_LOG("[coop] break: %s %u broken here: sent%s\n", brk_pend[i].name, brk_pend[i].hash, ok ? "" : " - NOT queued");
        brk_pend[i--] = brk_pend[--brk_pend_n];
    }
}
// The game's own break on our copy: its life to 0 (true), or false when it has no life to take (then delete it)
static bool brk_kill(Cpu *c, uint64_t a) {
    if (!brk_loot_on()) return false;
    uint64_t vt = LD64(a), fn = in_window(vt) ? LD64(vt + A_ACTOR_LIFE_VF) : 0;
    if (fn < G(0x7000000000ull) || fn >= G(0x7003000000ull)) return false;
    Cpu saved = *c;
    c->x[0] = a;
    guest_call(c, fn);
    uint64_t life = c->x[0];
    *c = saved;
    if (life < a || life >= a + 0x2000 || (int32_t)LD32(life) <= 0) return false;  // (not inside the actor: unknown)
    ST32(life, 0);
    return true;
}
// Another player's break of a shared thing: true when we know it
static bool brk_apply(Cpu *c, uint32_t hash) {
    uint64_t now = plat_now_ns();
    for (int i = 0; i < obj_n; i++) {
        struct Obj *o = &objs[i];
        if (o->hash != hash || !obj_alive(o)) continue;
        if (o->carried) {
            OBJ_LOG("[coop] break: %s %u broke in the other game - ignored: our Link holds it\n", o->name, hash);
            return true;
        }
        if (o->kill_ns) return true;
        if (brk_kill(c, o->actor)) {
            o->kill_ns = now + BRK_KILL_NS;
            OBJ_LOG("[coop] break: %s %u broke in the other game: broken here too (life 0)\n", o->name, hash);
        } else {
            OBJ_LOG("[coop] break: %s %u broke in the other game: removed here\n", o->name, hash);
            uint64_t a = o->actor;
            *o = objs[--obj_n];
            despawn_now(c, a);
        }
        return true;
    }
    for (int i = 0; i < brk_n; i++) {
        struct Brk *b = &brks[i];
        if (b->hash != hash || !brk_alive(b)) continue;
        if (b->kill_ns) return true;
        if (!brk_delete_only(b->name) && brk_kill(c, b->actor)) {
            b->kill_ns = now + BRK_KILL_NS;
            OBJ_LOG("[coop] break: %s %u broke in the other game: broken here too (life 0)\n", b->name, hash);
        } else {
            OBJ_LOG("[coop] break: %s %u broke in the other game: removed here\n", b->name, hash);
            uint64_t a = b->actor;
            *b = brks[--brk_n];
            despawn_now(c, a);
        }
        return true;
    }
    return false;
}
// Per frame (together, in the world): break-only things that vanished, our forced breaks that did not happen
static void brk_frame(Cpu *c, uint64_t now, const float me[3], const struct ObjNear *nr, bool overworld, bool paused) {
    for (int i = 0; i < brk_n; i++) {
        struct Brk *b = &brks[i];
        if (!brk_alive(b)) {
            if (b->hash && !b->kill_ns && obj_dist(me, b->pos) < BRK_NEAR_M)
                brk_vanished(b->hash, 0, b->name, b->pos, now, "gone");
            brks[i--] = brks[--brk_n];
        } else if (b->kill_ns && paused) {  // (the game's own break waits for its clock)
            b->kill_ns = now + BRK_KILL_NS;
        } else if (b->kill_ns && now > b->kill_ns) {
            OBJ_LOG("[coop] break: %s %u still here %.1f s after its life 0: removed\n", b->name, b->hash, BRK_KILL_NS / 1e9);
            uint64_t a = b->actor;
            brks[i--] = brks[--brk_n];
            despawn_now(c, a);
        } else if (overworld && !obj_near_any(nr, me, b->pos, 120.0f)) {
            brks[i--] = brks[--brk_n];
        }
    }
    brk_pend_flush(now, overworld);
}

// ---- events
static void obj_send_release(const struct Obj *o) {
    ObjectsEv e;
    memset(&e, 0, sizeof e);
    e.hash = o->hash, e.gen = o->gen, e.kind = OBJECTS_EV_RELEASE;
    memcpy(e.pos, (void *)(uintptr_t)(o->body + 0x1a0), 12);
    memcpy(e.rot, (void *)(uintptr_t)(o->body + 0x1d0), 16);
    memcpy(e.vel, o->vel, 12);
    bool ok = coop_net_send_event(OBJECTS_EV, &e, sizeof e);
    OBJ_LOG("[coop] objects: %s %u release sent (claim %u, at %.2f %.2f %.2f, vel %.2f %.2f %.2f)%s\n", o->name, o->hash,
            o->gen, e.pos[0], e.pos[1], e.pos[2], e.vel[0], e.vel[1], e.vel[2], ok ? "" : " - NOT queued");
}

static bool objects_ready(uint64_t now) {  // (the world has been up for OBJ_SETTLE_NS)
    return objects_on() && objects_code() && !load_on && obj_world_since && now - obj_world_since > OBJ_SETTLE_NS;
}

// (share_frame's event loop, game thread) another player's OBJECTS_EV; origin: who sent it
static void objects_ev(Cpu *c, const uint8_t *data, int len, int origin) {
    uint64_t now = plat_now_ns();
    if (len != (int)sizeof(ObjectsEv)) return;
    ObjectsEv e;
    memcpy(&e, data, sizeof e);
    bool ok = e.hash && (e.kind == OBJECTS_EV_RELEASE || e.kind == OBJECTS_EV_GONE);
    for (int k = 0; k < 3 && ok; k++)
        ok = isfinite(e.pos[k]) && fabsf(e.pos[k]) < 100000.0f && isfinite(e.vel[k]) && fabsf(e.vel[k]) <= OBJ_VEL_MAX;
    float qn = 0;
    for (int k = 0; k < 4 && ok; k++) ok = isfinite(e.rot[k]), qn += e.rot[k] * e.rot[k];
    if (!ok || qn < 0.9f || qn > 1.1f) { OBJ_LOG("[coop] objects: bad event dropped\n"); return; }
    if (!objects_ready(now) || obj_area != local_area()) return;
    if (e.kind == OBJECTS_EV_GONE) {  // (any shared thing, whoever owns it)
        if (brk_on() && !brk_apply(c, e.hash))
            OBJ_LOG("[coop] break: %u broke in the other game: not a shared object here\n", e.hash);
        return;
    }
    if (!obj_carry_on()) return;
    struct Obj *o = NULL;
    for (int i = 0; i < obj_n && !o; i++)
        if (objs[i].hash == e.hash && obj_alive(&objs[i])) o = &objs[i];
    if (!o) { OBJ_LOG("[coop] objects: release of %u: not a shared object here\n", e.hash); return; }
    if (o->kill_ns) return;
    if (o->carried || o->stasis || o->magne || (o->owner == 1 && (int16_t)(e.gen - o->gen) <= 0)) {
        OBJ_LOG("[coop] objects: release of %s %u (claim %u) ignored: ours (claim %u)\n", o->name, o->hash, e.gen, o->gen);
        return;
    }
    // (their newest pose, when it is from after the release and fresher than the event, is the better start: the object
    // has flown on while the event travelled)
    CoopObject ro;
    double age = 99;
    bool newer = coop_net_remote_object(e.hash, &ro, &age) && age < 0.1 && ro.gen == e.gen &&
                 (ro.flags & COOP_OBJ_OWNED) && !(ro.flags & (COOP_OBJ_CARRIED | COOP_OBJ_RAIL)) &&
                 obj_dist(ro.pos, e.pos) < 5.0f;
    if (newer) {
        float p[3];
        for (int k = 0; k < 3; k++) p[k] = ro.pos[k] + ro.vel[k] * (float)age;
        obj_put(c, o, p, ro.rot, ro.vel);
    } else {
        obj_put(c, o, e.pos, e.rot, e.vel);
    }
    o->owner = 2, o->gen = e.gen, o->changed_ns = now, o->released_ns = now;
    o->held_there = o->matched = o->have_put = false;
    if (origin >= 0) o->opid = (int8_t)origin;
    o->free_until_ns = now + OBJ_FREE_NS, o->free_rest_ns = 0;
    OBJ_LOG("[coop] objects: %s %u released by player %d at %.2f %.2f %.2f, vel %.2f %.2f %.2f: flying here%s\n", o->name,
            o->hash, origin, e.pos[0], e.pos[1], e.pos[2], e.vel[0], e.vel[1], e.vel[2],
            newer ? " (from their newer pose)" : "");
}

// ---- what our Link holds
static uint64_t obj_local_held(uint64_t pinfo) {  // overhead
    uint64_t pa = LD64(pinfo + PINFO_PLAYER), h = in_window(pa) ? LD64(pa + 0x88) : 0;
    return in_window(h) && LD8(h + PROC_STATE) != 3 ? h : 0;
}
static uint64_t obj_magne_held(void) {  // with Magnesis (only compared, never dereferenced)
    static int on = -1;
    uint64_t mgr = obj_sw("SAVAGEWIND_COOP_MAGNECLAIM", &on) ? LD64(G(A_MAGNE_MGR)) : 0;
    uint64_t act = in_window(mgr) && in_window(mgr + MAGNE_HOLDER) ? LD64(mgr + MAGNE_HOLDER) : 0;
    return in_window(act) && !(act & 7) ? LD64(act + 8) : 0;
}
static void obj_take(struct Obj *o, const CoopObject *ro, bool have_ro, uint64_t now, const char *why) {  // a newer claim of ours
    if (o->owner == 1) return;
    uint16_t g = o->gen;
    if (have_ro && (int16_t)(ro->gen - g) > 0) g = ro->gen;
    o->owner = 1, o->gen = (uint16_t)(g + 1), o->changed_ns = now;
    OBJ_LOG("[coop] objects: %s %u %s: ours (claim %u)\n", o->name, o->hash, why, o->gen);
}
static void obj_entry(const struct Obj *o, bool vel, CoopObject *e) {
    memset(e, 0, sizeof *e);
    e->hash = o->hash, e->gen = o->gen;
    e->flags = (uint8_t)(COOP_OBJ_OWNED | (o->carried ? COOP_OBJ_CARRIED : 0) | (o->stasis ? COOP_OBJ_STASIS : 0));
    memcpy(e->pos, (void *)(uintptr_t)(o->body + 0x1a0), 12);
    memcpy(e->rot, (void *)(uintptr_t)(o->body + 0x1d0), 16);
    if (vel) memcpy(e->vel, o->vel, 12);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void objects_not_in_world(void) {
    if (obj_world_since) objects_forget("no world");
    obj_world_since = 0;
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void objects_reset(void) {
    obj_n = brk_n = obj_no_n = obj_no_next = brk_pend_n = brk_pend_over = 0;
    obj_area = 0, obj_world_since = obj_look_ns = obj_log_ns = 0;
    obj_mem = 0, obj_code_ok = -1, obj_said = 0;
}

// Every frame (game thread, with a world up)
static void objects_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    if (!objects_on() || !objects_code() || !enemies_ready()) return;
    uint64_t now = plat_now_ns();
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    if (load_on || load_count != obj_loads) {
        if (obj_world_since) objects_forget("a save is being loaded");
        obj_loads = load_count, obj_world_since = 0;
        return;
    }
    if (here != obj_area) {
        objects_forget("another area");
        obj_area = here, obj_world_since = now;
    }
    if (!obj_world_since) obj_world_since = now;
    if (now - obj_world_since < OBJ_SETTLE_NS) return;
    bool overworld = !strcmp(area, "MainField");
    struct ObjNear nr;
    obj_near_players(&nr, here, !strncmp(area, "CDungeon", 8), overworld, me);
    static CoopObject out[COOP_OBJ_MAX];
    int out_n = rails_fill(c, out, 4);
    if (!nr.n) {
        // Copies held for someone who is not here any more: ours to the game again
        for (int i = 0; i < obj_n; i++) {
            struct Obj *o = &objs[i];
            if (!(o->held_there || o->frozen_there) || !obj_alive(o)) continue;
            if (o->frozen_there) obj_rb_fix(c, o->rb, false), runes_stasis_fx(c, o->actor, false);
            o->held_there = o->frozen_there = false;
            o->owner = 0, o->changed_ns = now, o->have_put = o->matched = false;
        }
        brk_n = 0;  // (found again when together; what breaks meanwhile is not shared)
        brk_pend_drop("not together any more");
        coop_net_set_objects(out, out_n);
        return;
    }
    if (now >= obj_look_ns) {  // new objects (a few per look)
        static int said_max;
        int before = obj_n;
        if (!before) said_max = 0;
        obj_cur_c = c, obj_cur_now = now, obj_cur_overworld = overworld, obj_budget = 6;
        memcpy(obj_cur_me, me, sizeof obj_cur_me);
        walk_actors(c, LD64(pinfo + PINFO_PLAYER), obj_want, obj_seen);
        obj_look_ns = now + (obj_budget > 0 ? 1000000000ull : 100000000ull);
        if (obj_n > said_max) {
            OBJ_LOG("[coop] objects: %d shared objects known (+%d)\n", obj_n, obj_n - before);
            for (int i = before; i < obj_n && getenv("LARECOMP_COOP_OBJLOG"); i++)  // (for the bot's -o)
                LOG("[coop] objects: %s %u at %.1f %.1f %.1f\n", objs[i].name, objs[i].hash, objs[i].last[0], objs[i].last[1], objs[i].last[2]);
            said_max = obj_n;
        }
    }
    bool host = coop_net_is_host();
    bool paused = share_paused();
    uint64_t held = obj_carry_on() ? obj_local_held(pinfo) : 0;
    uint64_t frozen_actor = runes_stasis_target(c);  // (what our Stasis holds now, 0: nothing)
    uint64_t magne_actor = obj_magne_held();
    for (int i = 0; i < obj_n; i++) {
        struct Obj *o = &objs[i];
        if (!obj_alive(o)) {
            // A breakable that vanished near a player, seen alive just before: broken here. Not when another player's
            // break did it (kill_ns), not a copy in another player's hands, and not a copy our following drove while our
            // Link was away from it (our physics, not a break by our player).
            bool fresh = now - o->last_ns < 500000000ull && now - o->found_ns > 1000000000ull;
            bool near = obj_dist(me, o->last) < BRK_NEAR_M;
            bool released = obj_carry_on() && o->released_ns && now - o->released_ns < OBJ_GONE_NS;
            bool driven = o->driven_ns && now - o->driven_ns < 500000000ull && obj_dist(o->last, me) > 4.0f;
            bool theirs_held = o->held_ns && now - o->held_ns < 500000000ull;
            if (brk_on() && !o->kill_ns && fresh && near && (obj_breakable(o->name) || released)) {
                if ((driven && !released) || theirs_held)
                    OBJ_LOG("[coop] break: %s %u vanished while %s (our Link %.1f m away): not sent\n", o->name, o->hash,
                            theirs_held ? "another player held it" : "our following drove it", obj_dist(o->last, me));
                else
                    brk_vanished(o->hash, o->gen, o->name, o->last, now, released ? "after its release" : "gone");
            }
            objs[i--] = objs[--obj_n];
            continue;
        }
        if (o->kill_ns) {  // (broken by another player's break: the game's own break runs; nothing else to do)
            if (paused) {  // (the game's own break waits for its clock)
                o->kill_ns = now + BRK_KILL_NS;
            } else if (now > o->kill_ns) {
                OBJ_LOG("[coop] break: %s %u still here %.1f s after its life 0: removed\n", o->name, o->hash, BRK_KILL_NS / 1e9);
                uint64_t a = o->actor;
                objs[i--] = objs[--obj_n];
                despawn_now(c, a);
            }
            continue;
        }
        float pos[3];
        memcpy(pos, (void *)(uintptr_t)(o->body + 0x1a0), 12);
        if (overworld && o->owner == 0 && !obj_near_any(&nr, me, pos, 120.0f)) {
            objs[i--] = objs[--obj_n];
            continue;
        }
        if (paused) {  // (the physics stand still: nothing we put shows, so nothing is put or judged)
            o->changed_ns = now, o->have_put = false;
            memset(o->vel, 0, sizeof o->vel);
            memcpy(o->last, pos, 12), o->last_ns = now;
            continue;
        }
        CoopObject ro = {0};
        double age = 99;
        bool have_ro = coop_net_remote_object(o->hash, &ro, &age) && !(ro.flags & COOP_OBJ_RAIL);
        bool theirs = have_ro && age < OBJ_STALE_S && (ro.flags & COOP_OBJ_OWNED);
        bool settled = now - o->found_ns > OBJ_SETTLE_NS;
        // Our player holds it - overhead, by Stasis or by Magnesis: ours at once (a newer claim; no settle / calm wait)
        bool holding = held && o->actor == held, frozen = frozen_actor && o->actor == frozen_actor;
        bool magne = magne_actor && o->actor == magne_actor;
        if (holding) {
            obj_take(o, &ro, have_ro, now, "lifted here");
            if (!o->carried) OBJ_LOG("[coop] objects: %s %u carried here\n", o->name, o->hash);
            o->carried = true, o->release_wait = 0;
        } else if (o->carried) {
            o->carried = false, o->release_wait = 3, o->released_ns = now;
            OBJ_LOG("[coop] objects: %s %u let go here (at %.2f %.2f %.2f)\n", o->name, o->hash, pos[0], pos[1], pos[2]);
        }
        if (frozen) {
            obj_take(o, &ro, have_ro, now, "frozen by our Stasis");
            if (!o->stasis) OBJ_LOG("[coop] stasis: %s %u frozen here\n", o->name, o->hash);
            o->stasis = true;
        } else if (o->stasis) {
            o->stasis = false, o->moved_ns = now;
            OBJ_LOG("[coop] stasis: %s %u released here (at %.2f %.2f %.2f)\n", o->name, o->hash, pos[0], pos[1], pos[2]);
        }
        if (magne) obj_take(o, &ro, have_ro, now, "held by our Magnesis");
        o->magne = magne;
        bool grip = holding || frozen || magne;
        if (grip) {
            o->moved_ns = now, o->have_put = o->matched = o->held_there = false, o->free_until_ns = 0;
            if (o->frozen_there) {  // (ours now: the other player's Stasis on it is over for us)
                o->frozen_there = false;
                if (!frozen) obj_rb_fix(c, o->rb, false);
                runes_stasis_fx(c, o->actor, false);
            }
        }
        // A newer claim of theirs wins (a tie: the lower player id) - not while our player holds it
        if (theirs && !grip && o->owner != 2 &&
            (o->owner == 0 || (int16_t)(ro.gen - o->gen) > 0 || (ro.gen == o->gen && !host && ro.pid < coop_net_my_id()))) {
            OBJ_LOG("[coop] objects: %s %u is player %u's now (claim %u)\n", o->name, o->hash, ro.pid, ro.gen);
            o->owner = 2, o->gen = ro.gen, o->opid = (int8_t)ro.pid, o->have_put = o->matched = false, o->changed_ns = now;
            o->release_wait = 0;
        } else if (theirs && o->owner == 2 && ro.pid != (uint8_t)o->opid && (int16_t)(ro.gen - o->gen) >= 0) {
            OBJ_LOG("[coop] objects: %s %u: player %d's -> player %u's now (claim %u)\n", o->name, o->hash, o->opid, ro.pid, ro.gen);
            o->gen = ro.gen, o->opid = (int8_t)ro.pid, o->have_put = o->matched = false, o->changed_ns = now;
        } else if (theirs && o->owner == 2 && ro.pid == (uint8_t)o->opid && (int16_t)(ro.gen - o->gen) > 0) {
            o->gen = ro.gen;
        }
        // (no claim of ours right after a change of hands: the copy is still catching up. Without this two games took a
        // box from each other 100 times a minute and flung it away.)
        bool calm = now - o->changed_ns > (o->hinged ? OBJ_HINGE_CALM_NS : OBJ_CALM_NS);
        bool maze_driving;
        if (calm && gyro_maze_ball(o->hash, &maze_driving) && gyro_partner_tilting()) calm = false;  // (their tilt moves it)
        // (the other player's body pushes our copy where it pushes theirs: not our player's move; RAFTRIDER: coop_collide.inc)
        if (calm && ccol_calm_off(o->name, pos, me, o->owner)) calm = false;
        float move_m = o->hinged ? OBJ_HINGE_MOVE_M : OBJ_MOVE_M, claim_m = o->hinged ? OBJ_HINGE_CLAIM_M : OBJ_CLAIM_M;
        // (hinged: a claim condition must hold OBJ_HINGE_FRAMES looks in a row, and a resting copy that left its spot
        // ("hold") is left alone meanwhile instead of being put back)
        bool claim_seen = false, claim_hold = false;
#define CLAIM_OK(cond, hold) \
    ((cond) && (claim_seen = true, claim_hold |= o->hinged && (hold), !o->hinged || o->claim_frames + 1 >= OBJ_HINGE_FRAMES))
        float lead = (float)(age < 0.1 ? age : 0.1);  // (a little ahead along its velocity)
        bool carried_there = obj_carry_on() && theirs && (ro.flags & COOP_OBJ_CARRIED) && o->owner == 2 &&
                             (!o->released_ns || now - o->released_ns > 300000000ull);
        if (carried_there) {  // Another player carries it: our copy goes along with theirs, no claims
            if (!o->held_there)
                OBJ_LOG("[coop] objects: %s %u carried by player %u: our copy follows their hands\n", o->name, o->hash, ro.pid);
            float to[3];
            for (int k = 0; k < 3; k++) to[k] = ro.pos[k] + ro.vel[k] * lead;
            obj_put(c, o, to, ro.rot, ro.vel);
            o->held_there = true, o->held_ns = o->driven_ns = now, o->matched = o->have_put = false, o->free_until_ns = 0;
        } else if (o->held_there) {
            // They let go of it (the release event, reliable, starts its flight; without it the following below goes on)
            o->held_there = false, o->changed_ns = now;
        }
        if (o->free_until_ns && o->owner == 2 && theirs) {
            // Released there: our own physics flies it (no following, no claims) until it has rested 0.5 s
            if (obj_dist(o->vel, obj_zero) < 0.1f && now - o->changed_ns > 500000000ull) {
                if (!o->free_rest_ns) o->free_rest_ns = now;
            } else {
                o->free_rest_ns = 0;
            }
            // (a roll or bounce that went another way than theirs: following again from here, while it is still close,
            // is a small step; at the end of a long roll it was an 18 m jump)
            float there[3], far_lead = (float)(age < 0.2 ? age : 0.2);
            for (int k = 0; k < 3; k++) there[k] = ro.pos[k] + ro.vel[k] * far_lead;
            bool drift = now - o->changed_ns > 300000000ull && obj_dist(pos, there) > 2.0f;
            if (drift || now >= o->free_until_ns || (o->free_rest_ns && now - o->free_rest_ns > 500000000ull)) {
                OBJ_LOG("[coop] objects: %s %u %s at %.2f %.2f %.2f, %.2f m from theirs\n", o->name, o->hash,
                        drift ? "went its own way: following again" : "landed", pos[0], pos[1], pos[2], obj_dist(pos, ro.pos));
                o->free_until_ns = 0, o->changed_ns = now, o->matched = o->have_put = false;
            }
        } else if (o->free_until_ns) {
            o->free_until_ns = 0;
        }
        // Another player's Stasis holds it: our copy fixed at their pose until it ends; then the following below flies it
        // along their launch (calm: none of that is our player's move)
        bool stasis_there = runes_stasis_on() && theirs && (ro.flags & COOP_OBJ_STASIS) && o->owner == 2;
        if (stasis_there) {
            if (!o->frozen_there || obj_dist(pos, ro.pos) > 0.03f || !(LD32(o->rb + RB_FLAGS) & RB_FIX_ANY)) {
                obj_put(c, o, ro.pos, ro.rot, obj_zero);
                obj_rb_fix(c, o->rb, true);
            }
            if (!o->frozen_there) {
                OBJ_LOG("[coop] stasis: %s %u frozen by player %u's Stasis: our copy held at %.2f %.2f %.2f\n", o->name,
                        o->hash, ro.pid, ro.pos[0], ro.pos[1], ro.pos[2]);
                runes_stasis_fx(c, o->actor, true);
            }
            o->frozen_there = true, o->held_there = o->matched = o->have_put = false, o->free_until_ns = 0, o->driven_ns = now;
        } else if (o->frozen_there) {
            o->frozen_there = o->matched = o->have_put = false, o->changed_ns = now;
            obj_rb_fix(c, o->rb, false);
            runes_stasis_fx(c, o->actor, false);
            OBJ_LOG("[coop] stasis: %s %u: the other player's Stasis ended: following (their vel %.2f %.2f %.2f)\n", o->name,
                    o->hash, ro.vel[0], ro.vel[1], ro.vel[2]);
        }
        if (o->held_there || o->free_until_ns || o->frozen_there) {
            // (handled above)
        } else if (o->owner == 2) {
            if (!theirs) {  // (they stopped sending it: it stays where it is, nobody's)
                o->owner = 0, o->have_put = o->matched = false, o->changed_ns = now;
                memcpy(o->rest, pos, 12);
                OBJ_LOG("[coop] objects: %s %u let go by the other player\n", o->name, o->hash);
            } else if (CLAIM_OK(o->have_put && settled && calm && obj_dist(pos, o->put) > claim_m, false)) {  // our player moved it
                o->owner = 1, o->gen = (uint16_t)(ro.gen + 1), o->have_put = false, o->moved_ns = o->changed_ns = now;
                OBJ_LOG("[coop] objects: %s %u taken over here (moved %.2f m off; claim %u)\n", o->name, o->hash,
                        obj_dist(pos, o->put), o->gen);
            } else if (CLAIM_OK(o->matched && settled && calm && obj_dist(pos, o->rest) > move_m, true)) {
                // We had let go of it (it rested at o->rest, matching theirs) and OUR copy left that spot: our player
                // moved it. This must not depend on their velocity (a barrel that still crept on the owner's side sent
                // us to the follow branch below, which silently put our player's move back).
                o->owner = 1, o->gen = (uint16_t)(ro.gen + 1), o->have_put = o->matched = false;
                o->moved_ns = o->changed_ns = now;
                OBJ_LOG("[coop] objects: %s %u moved here: taken over (%.2f m off its resting spot; claim %u)\n", o->name,
                        o->hash, obj_dist(pos, o->rest), o->gen);
            } else if (o->matched && obj_dist(ro.vel, obj_zero) < 0.05f) {
                // Resting on both sides and we let go of it: if it drifts off their spot now, our player is moving it
                if (CLAIM_OK(settled && calm && obj_dist(pos, ro.pos) > move_m, true)) {
                    o->owner = 1, o->gen = (uint16_t)(ro.gen + 1), o->have_put = o->matched = false;
                    o->moved_ns = o->changed_ns = now;
                    OBJ_LOG("[coop] objects: %s %u moved here: taken over (%.2f m off their spot; claim %u)\n", o->name,
                            o->hash, obj_dist(pos, ro.pos), o->gen);
                }
            } else if (claim_hold) {
                // (hinged: our resting copy left its spot; not put back while the claim waits)
            } else if (obj_dist(pos, ro.pos) < 0.03f && obj_dist(ro.vel, obj_zero) < 0.05f) {
                // Already where they have it, and resting there: let go of it
                if (!o->matched && obj_is_ball(o->name)) {
                    // A ball put into a socket by our following does not count there: the socket notices a ball that
                    // moves into its area by physics, not one set in place. So a ball we let go of drops the last 0.4 m
                    // by itself (calm period: the drop is not our player's).
                    float up[3] = {pos[0], pos[1] + 0.4f, pos[2]}, q[4];
                    memcpy(q, (void *)(uintptr_t)(o->body + 0x1d0), 16);
                    obj_put(c, o, up, q, obj_zero);
                    o->changed_ns = now;
                }
                if (!o->matched) memcpy(o->rest, pos, 12);  // (where our copy rests while we leave it alone)
                o->matched = true, o->have_put = false;
            } else {
                o->matched = false;
                float to[3], rot[4];
                for (int k = 0; k < 3; k++) to[k] = ro.pos[k] + ro.vel[k] * lead;
                obj_smooth(o, &ro, pos, to, rot, lead, now);
                obj_put(c, o, to, rot, ro.vel);
                o->driven_ns = now;
                // (where it should be at our next look: it moves along that velocity until then)
                for (int k = 0; k < 3; k++) o->put[k] = to[k] + ro.vel[k] * (1.0f / 30.0f);
                o->have_put = true;
            }
        } else if (o->owner == 0) {
            if (CLAIM_OK(settled && calm && obj_dist(pos, o->rest) > move_m, false)) {  // moved here: ours
                o->owner = 1, o->gen = (uint16_t)(o->gen + 1), o->moved_ns = o->changed_ns = now;
                OBJ_LOG("[coop] objects: %s %u moved here: ours (claim %u)\n", o->name, o->hash, o->gen);
            } else if (!settled) {
                memcpy(o->rest, pos, 12);
            }
        }
#undef CLAIM_OK
        o->claim_frames = claim_seen && o->owner != 1 ? (uint8_t)(o->claim_frames < 250 ? o->claim_frames + 1 : 250) : 0;
        double dt = (double)(now - o->last_ns) / 1e9;
        if (dt > 0.001 && dt < 0.5)
            for (int k = 0; k < 3; k++) o->vel[k] = (float)((pos[k] - o->last[k]) / dt);
        else
            memset(o->vel, 0, sizeof o->vel);
        if (!(obj_dist(o->vel, obj_zero) <= OBJ_VEL_MAX)) memset(o->vel, 0, sizeof o->vel);
        memcpy(o->last, pos, 12), o->last_ns = now;
        static int trace = -1;  // LARECOMP_COOP_OBJTRACE=1: where each copy the other player moves is, every frame
        if (env_off_once("LARECOMP_COOP_OBJTRACE", &trace) && o->owner == 2 && theirs && o->driven_ns + 200000000ull > now) {
            const float *q = (const float *)(uintptr_t)(o->body + 0x1d0);
            LOG("[coop] trace %u %.4f pos %.3f %.3f %.3f rot %.4f %.4f %.4f %.4f theirs %.3f %.3f %.3f age %.3f\n", o->hash,
                (double)now / 1e9, pos[0], pos[1], pos[2], q[0], q[1], q[2], q[3], ro.pos[0], ro.pos[1], ro.pos[2], (double)age);
        }
        if (o->owner == 1 && obj_dist(o->vel, obj_zero) > 0.05f) o->moved_ns = now;
        // Three frames after our player let go of it: its release pose and velocity (a throw's velocity shows in the
        // samples only two frames after the hold ended)
        if (o->release_wait > 0 && --o->release_wait == 0 && o->owner == 1) obj_send_release(o), o->moved_ns = now;
    }
    if (brk_on()) brk_frame(c, now, me, &nr, overworld, paused);
    // What we own: the most recently moved first, the rest in turns
    static int owned[OBJ_MAX];
    static int rr;  // (round-robin start among the resting ones: more than fit in a packet)
    int on_ = 0;
    for (int i = 0; i < obj_n; i++)
        if (objs[i].owner == 1 && !objs[i].kill_ns && obj_alive(&objs[i])) {
            int k = on_++;  // (insertion sort by moved_ns, newest first)
            while (k > 0 && objs[owned[k - 1]].moved_ns < objs[i].moved_ns) owned[k] = owned[k - 1], k--;
            owned[k] = i;
        }
    int fresh = 0;
    while (fresh < on_ && now - objs[owned[fresh]].moved_ns < 2000000000ull && out_n < COOP_OBJ_MAX)
        obj_entry(&objs[owned[fresh++]], true, &out[out_n++]);
    for (int k = 0; k < on_ - fresh && out_n < COOP_OBJ_MAX; k++)
        obj_entry(&objs[owned[fresh + (rr + k) % (on_ - fresh)]], false, &out[out_n++]);
    if (on_ > fresh) rr = (rr + 1) % (on_ - fresh);
    coop_net_set_objects(out, out_n);
    static int logon = -1;
    if (env_off_once("LARECOMP_COOP_OBJLOG", &logon) && now >= obj_log_ns) {
        obj_log_ns = now + 10000000000ull;
        int theirs = 0, matched = 0;
        for (int i = 0; i < obj_n; i++) theirs += objs[i].owner == 2, matched += objs[i].matched;
        LOG("[coop] objects: %s, %d players near, %d objects (%d ours, %d theirs, %d resting on their spot), %d breakables, "
            "%d not shareable, sent %d, held %llx magne %llx\n", area, nr.n, obj_n, on_, theirs, matched, brk_n, obj_no_n, out_n,
            (unsigned long long)held, (unsigned long long)magne_actor);
    }
}
