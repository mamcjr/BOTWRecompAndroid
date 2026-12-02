// Part of runtime/coop.c (included there, same translation unit, after coop_switches.inc whose cop_ helpers it uses): the
// things the players operate in the world, part 2: shrine water wheels / capstans, dynamic water / lava levels, timed
// switches and gates, and rail lifts.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/water.inc (the waterpuz part: wp_*) and runtime/coop/rails.inc. Not ported:
// the `coop water ...` dev commands and the wp_probe / shutter listing. The 1.9.0 instruction check (cwp_code_ok) stays.
//
// Water puzzles (SAVAGEWIND_COOP_WATERPUZ=0: off; reliable event COOP_EV_WATERPUZ 29, CoopWaterPuz, taken by share_event
// through water_event()). Only inside a shrine (area "CDungeon/..."), only with another player in the same area. The
// sync is by claim: one owner per object (whoever moved / triggered it), with a generation number (a newer claim wins,
// a tie goes to the host); the owner sends and the others follow. More than two players: the events go to every world
// player, so the claims are the same for all; the host's periodic SwitchTimer is canonical.
// - Water wheels and capstans (SwitchWaterWheel_A, DgnObj_SwitchCapstan_A / _B_01; AI SwitchWheel): the owner sends the
//   body's pose and world angular velocity; a follower sets its body's angular velocity (the game's own call) and
//   corrects drift with setTransform, so its own SwitchWheel AI turns the wheel, plays "Roll" and fires the linked signals.
// - Dynamic water / lava (DgnObj_DungeonWater*, DgnObj_DungeonLava*; AI WaterSurface; static surfaces, with no incoming
//   signal, are skipped): the owner sends (height, target height, speed, raised, moving); a follower aligns its height
//   (keyframed move / setTransform) only while its own incoming signal agrees, so the WaterSurface AI never fights it.
// - Timed switches: SwitchTimer (periodic: the host owns the phase), SwitchTimeLimited (retriggerable hold countdown),
//   SwitchTimeLag (rising-edge delay): whoever triggers one owns it; followers set the child state ("On" / "Off" through
//   the AI's change-child call) and the elapsed counter (age-compensated, 30 ticks a second) without fighting gated inputs.
// Game side (1.9.0): AI vtables WP_VT_* below (found through the AI controller at actor+0x558); SwitchWheel reads the
// body's angular velocity (0x70012d4cc8) and RotAxis *(ai+0x60); WaterSurface: base height ai+0x6c, RiseLength
// *(ai+0x80), RiseSpeed *(ai+0x88); timers: WaitTime *(ai+0x38) in 30 fps frames, elapsed ai+0x40, state through
// 0x70015375d4(ai, child name, 0) with "On" / "Off" in Japanese (0x70015f88fa / 0x700164f567).
//
// Rail lifts (SAVAGEWIND_COOP_RAILSYNC=0: off): RailLift, RailLift_B, DgnObj_Hrl_RailLift_6x6_01 loop along their rail on
// their own from the moment their stage loads, so two games run them out of step. The host's lifts lead: the host sends
// each one's rail state in its object list (CoopObject with COOP_OBJ_RAIL: rails_fill(), which the object code calls when
// it builds the list), and every guest steers its own lift to it (rails_frame). The AI class RailMoveObject
// (vtable RAIL_AI_VT): +0x6c the rail coordinate the leg started from (or the point it waits at), +0x70 the leg's
// destination, +0x74 the direction byte; its active child (array +0x30, index u16 +0x1c, count +0x28) is MoveToTarget
// (cursor xyz at +0x30, advanced by speed * delta; the keyframed body follows it, so riders are carried) or
// StopForLimitedTime (elapsed wait at +0x58). 0x7000a050f0(ai) enters a leg from +0x6c to +0x70, 0x7000a04d7c(ai) the
// wait at +0x6c. Wire: pos = the cursor (moving) or the lift's position (waiting); rot = {start, destination, direction,
// elapsed wait or -1 while moving}; vel = the cursor's velocity. Guest: same leg -> the cursor is nudged toward the host's
// (2 m/s on top of its own speed; more than 8 m off: set); same wait -> the elapsed time copied; the host just left the
// point we wait at -> our leg starts now; any other difference -> our lift is put on the host's leg / wait (a jump, at
// most once per 2 s). Only polling and guest calls (no function hooks): the same in Recompiled and Native mode.

#define CWP_VT_WHEEL 0x7001c95358ull       // SwitchWheel (ctor 0x7000a89484)
#define CWP_VT_WATER 0x7001c9ca90ull       // WaterSurface (ctor 0x7000ab81fc)
#define CWP_VT_TIMELAG 0x7001c94ed8ull     // SwitchTimeLag (ctor 0x7000a887d0)
#define CWP_VT_TIMELIMITED 0x7001c94ff8ull // SwitchTimeLimited (ctor 0x7000a88a54)
#define CWP_VT_TIMER 0x7001c95118ull       // SwitchTimer (ctor 0x7000a88cec)
#define CWP_A_RB_GET_ANGVEL 0x70012d4cc8ull      // void f(rb, float out[3])
#define CWP_A_RB_SET_ANGVEL 0x70012d32a8ull      // f(rb, const float v[3])
#define CWP_A_RB_MOVE_KEYFRAMED 0x70012d4e18ull  // f(rb, const float mtx[12])
#define CWP_A_AI_CHANGE_CHILD 0x70015375d4ull    // void f(ai, const char *child_name, void *params)
#define CWP_A_LINK_IS_BASIC_ON 0x700120f8f0ull   // bool f(actor)
#define CWP_A_LINK_HAS_BASIC 0x700120f910ull     // bool f(actor)
#define CWP_STR_ON 0x70015f88faull               // "On" (Japanese)
#define CWP_STR_OFF 0x700164f567ull              // "Off"
#define CWP_WHEEL_MAX 8
#define CWP_WATER_MAX 8
#define CWP_TIMER_MAX 32
#define CWP_PEND_MAX 32

#define CRL_AI_VT 0x7001c839e0ull
#define CRL_MOVE_VT 0x7001c12e30ull
#define CRL_STOP_VT 0x7001c2ea98ull
#define CRL_A_ENTER_MOVE 0x7000a050f0ull
#define CRL_A_ENTER_STOP 0x7000a04d7cull
#define CRL_MAX 8
#define CRL_SYNC_V 2.0f
#define CRL_SET_M 8.0f

static int cwp_c = -1;
static bool cwp_on(void) { return cop_on("SAVAGEWIND_COOP_WATERPUZ", &cwp_c); }

static bool cwp_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CWP_A_RB_GET_ANGVEL)) == 0xaa0003e8u && LD32(G(CWP_A_RB_SET_ANGVEL)) == 0x2d400821u &&
             LD32(G(CWP_A_RB_MOVE_KEYFRAMED)) == 0xd10343ffu && LD32(G(CWP_A_AI_CHANGE_CHILD)) == 0xd100c3ffu &&
             LD32(G(CWP_A_LINK_IS_BASIC_ON)) == 0x2a1f03e1u && LD32(G(CWP_A_LINK_HAS_BASIC)) == 0xa9bf7bfdu;
        if (!ok) LOG("[coop] water: 1.9.0 instruction check failed; water puzzle sync disabled\n");
    }
    return ok != 0;
}

static bool cwp_get_angvel(Cpu *c, uint64_t rb, float out[3]) {
    if (!in_window(rb) || !cop_ensure_mem()) { out[0] = out[1] = out[2] = 0; return false; }
    memset((void *)(uintptr_t)(cop_mem + 0x40), 0, 12);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = cop_mem + 0x40;
    guest_call(c, G(CWP_A_RB_GET_ANGVEL));
    *c = saved;
    memcpy(out, (const void *)(uintptr_t)(cop_mem + 0x40), 12);
    for (int i = 0; i < 3; i++)
        if (!isfinite(out[i])) { out[0] = out[1] = out[2] = 0; return false; }
    return true;
}
static bool cwp_set_angvel(Cpu *c, uint64_t rb, const float v[3]) {
    if (!in_window(rb) || !in_window(LD64(rb + 0xb8)) || !cop_ensure_mem()) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(v[i]) || fabsf(v[i]) > 50.0f) return false;
    cop_rb_unfix(c, rb);
    memcpy((void *)(uintptr_t)(cop_mem + 0x40), v, 12);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = cop_mem + 0x40;
    guest_call(c, G(CWP_A_RB_SET_ANGVEL));
    *c = saved;
    return true;
}
static void cwp_move_keyframed(Cpu *c, uint64_t rb, const float m[12]) {
    if (!in_window(rb) || !cop_ensure_mem()) return;
    memcpy((void *)(uintptr_t)cop_mem, m, 48);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = cop_mem;
    guest_call(c, G(CWP_A_RB_MOVE_KEYFRAMED));
    *c = saved;
}
static void cwp_ai_change_child(Cpu *c, uint64_t ai, uint64_t str_addr) {
    if (!in_window(ai)) return;
    Cpu saved = *c;
    c->x[0] = ai, c->x[1] = G(str_addr), c->x[2] = 0;
    guest_call(c, G(CWP_A_AI_CHANGE_CHILD));
    *c = saved;
}
static bool cwp_link_bool(Cpu *c, uint64_t actor, uint64_t fn) {  // (the game's input-signal queries: bool f(actor))
    if (!in_window(actor)) return false;
    Cpu saved = *c;
    c->x[0] = actor;
    guest_call(c, G(fn));
    bool r = (c->x[0] & 1) != 0;
    *c = saved;
    return r;
}
static bool cwp_link_has_basic(Cpu *c, uint64_t actor) { return cwp_link_bool(c, actor, CWP_A_LINK_HAS_BASIC); }
static bool cwp_link_is_basic_on(Cpu *c, uint64_t actor) { return cwp_link_bool(c, actor, CWP_A_LINK_IS_BASIC_ON); }

// An AI object owned by `actor` with vtable `vt` (a real address) reachable from actor+0x558 (the AI controller)
static uint64_t cwp_find_ai(uint64_t actor, uint64_t vt) {
    uint64_t ctrl = LD64(actor + 0x558);
    if (!in_window(ctrl) || (ctrl & 7) || !in_window(ctrl + 0x300)) return 0;
    if (LD64(ctrl) == vt && LD64(ctrl + 8) == actor) return ctrl;
    for (uint32_t o = 0; o < 0x300; o += 8) {
        uint64_t p = LD64(ctrl + o);
        if (!in_window(p) || (p & 7) || !in_window(p + 0x48)) continue;
        if (LD64(p) == vt && LD64(p + 8) == actor) return p;
        for (uint32_t o2 = 0; o2 < 0x200 && in_window(p + o2 + 8); o2 += 8) {
            uint64_t q = LD64(p + o2);
            if (!in_window(q) || (q & 7) || !in_window(q + 0x48)) continue;
            if (LD64(q) == vt && LD64(q + 8) == actor) return q;
            for (uint32_t o3 = 0; o3 < 0x100 && in_window(q + o3 + 8); o3 += 8) {
                uint64_t r = LD64(q + o3);
                if (in_window(r) && !(r & 7) && in_window(r + 0x48) && LD64(r) == vt && LD64(r + 8) == actor) return r;
            }
        }
    }
    return 0;
}

static bool cwp_quat_norm(float q[4]) {
    float n2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!isfinite(n2) || n2 < 0.25f) return false;
    float inv = 1.0f / sqrtf(n2);
    for (int i = 0; i < 4; i++) q[i] *= inv;
    return true;
}
static float cwp_quat_absdot(const float a[4], const float b[4]) {
    return fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
}
// Extrapolate unit quaternion q by world angular velocity w (rad/s) over dt seconds: out = exp(0.5*w*dt) * q
static void cwp_quat_extrap(const float q[4], const float w[3], float dt, float out[4]) {
    float spd = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (spd < 1e-4f || dt <= 0.0f) { memcpy(out, q, 16); return; }
    float half = 0.5f * spd * dt;
    float s = sinf(half) / spd, dw = cosf(half);
    float dx = w[0] * s, dy = w[1] * s, dz = w[2] * s;
    out[0] = dw * q[0] + dx * q[3] + dy * q[2] - dz * q[1];
    out[1] = dw * q[1] - dx * q[2] + dy * q[3] + dz * q[0];
    out[2] = dw * q[2] + dx * q[1] - dy * q[0] + dz * q[3];
    out[3] = dw * q[3] - dx * q[0] - dy * q[1] - dz * q[2];
    if (!cwp_quat_norm(out)) memcpy(out, q, 16);
}

// ---- tracked state (dropped on an area change, a save load or a reboot)
struct CwpWheel {
    uint32_t hash, unit_id;
    uint64_t actor, unit, rb, body, ai;
    char name[40];
    int rot_axis;
    int owner;  // 0 nobody, 1 us, 2 remote
    uint16_t gen, top;
    uint8_t claim_frames;
    bool spinning_sent, have_remote, remote_active, remote_fresh, matched;
    float rest_q[4];
    float remote_pos[3], remote_rot[4], remote_angvel[3];
    uint64_t found_ns, changed_ns, sent_ns, remote_ns, ai_try_ns;
};
struct CwpWater {
    uint32_t hash, unit_id;
    uint64_t actor, unit, rb, body, ai;
    char name[48];
    float base_y, rise_len, rise_spd;
    int owner;
    uint16_t gen, top;
    bool last_raised, last_moving, have_remote, remote_raised, remote_moving;
    float remote_y, remote_target_y, remote_speed;
    uint64_t found_ns, changed_ns, sent_ns, remote_ns;
};
struct CwpTimer {
    uint32_t hash, unit_id;
    uint64_t actor, unit, ai;
    char name[32];
    uint8_t kind;  // COOP_WP_TIMER / COOP_WP_LIMITED / COOP_WP_TIMELAG
    int owner;
    uint16_t gen, top;
    bool last_on, last_in_on, have_remote, remote_on;
    float wait_time, last_elapsed, remote_elapsed, remote_wait;
    uint64_t found_ns, changed_ns, sent_ns, remote_ns, applied_ns, ai_try_ns;
};
static struct CwpWheel cwp_wheels[CWP_WHEEL_MAX];
static int cwp_wheel_n;
static struct CwpWater cwp_waters[CWP_WATER_MAX];
static int cwp_water_n;
static struct CwpTimer cwp_timers[CWP_TIMER_MAX];
static int cwp_timer_n;
static uint32_t cwp_gen;
// Events that arrived before the actor was found in this shrine
static struct { CoopWaterPuz e; uint64_t at_ns; } cwp_pend[CWP_PEND_MAX];

static void cwp_drop(void) {
    if (cwp_wheel_n || cwp_water_n || cwp_timer_n)
        LOG("[coop] water: forgotten (wheels=%d waters=%d timers=%d)\n", cwp_wheel_n, cwp_water_n, cwp_timer_n);
    cwp_wheel_n = cwp_water_n = cwp_timer_n = 0;
    memset(cwp_pend, 0, sizeof cwp_pend);
}

static bool cwp_wheel_alive(const struct CwpWheel *w) {
    return cop_alive(w->actor, w->unit, w->unit_id) && in_window(w->rb) && LD64(w->rb + 0x78) == w->body;
}
static bool cwp_water_alive(const struct CwpWater *w) {
    return cop_alive(w->actor, w->unit, w->unit_id) && in_window(w->rb) && LD64(w->rb + 0x78) == w->body &&
           in_window(w->ai) && LD64(w->ai) == G(CWP_VT_WATER) && LD64(w->ai + 8) == w->actor;
}
static uint64_t cwp_timer_vt(uint8_t kind) {
    if (kind == COOP_WP_TIMER) return G(CWP_VT_TIMER);
    if (kind == COOP_WP_LIMITED) return G(CWP_VT_TIMELIMITED);
    return G(CWP_VT_TIMELAG);
}
static bool cwp_wheel_name(const char *n) { return !strncmp(n, "SwitchWaterWheel", 16) || !strncmp(n, "DgnObj_SwitchCapstan_", 21); }
static bool cwp_water_name(const char *n) { return !strncmp(n, "DgnObj_DungeonWater", 19) || !strncmp(n, "DgnObj_DungeonLava", 18); }
static uint8_t cwp_timer_kind(const char *n) {
    if (!strcmp(n, "SwitchTimer")) return COOP_WP_TIMER;
    if (!strcmp(n, "SwitchTimeLimited")) return COOP_WP_LIMITED;
    if (!strcmp(n, "SwitchTimeLag")) return COOP_WP_TIMELAG;
    return 0;
}
static int cwp_want(const char *n) { return cwp_wheel_name(n) || cwp_water_name(n) || cwp_timer_kind(n) ? 0 : -1; }

// Does a claim of generation new_gen beat the current owner's? A newer one does; a tie goes to the host.
static bool cwp_claim_beats(int cur_owner, uint16_t cur_gen, uint16_t new_gen) {
    int16_t dg = (int16_t)(new_gen - cur_gen);
    if (cur_owner == 1) return dg > 0 || (dg == 0 && !coop_net_is_host());
    return cur_owner == 0 || dg >= 0;
}

static void cwp_apply_wheel(struct CwpWheel *w, const CoopWaterPuz *e, uint64_t now) {
    if ((int16_t)(e->gen - w->top) > 0) w->top = e->gen;
    if (!cwp_claim_beats(w->owner, w->gen, e->gen)) return;
    bool active = (e->flags & COOP_WP_F_ACTIVE) != 0;
    if (w->owner != 2 || w->gen != e->gen || w->remote_active != active) {
        LOG("[coop] water: wheel %s %u is remote's (claim %u, %s, angvel %.2f %.2f %.2f)\n", w->name[0] ? w->name : "?",
            w->hash, e->gen, active ? "spinning" : "stopped", e->val[0], e->val[1], e->val[2]);
        if (w->owner != 2 || w->gen != e->gen) w->changed_ns = now;
    }
    bool was_active = w->remote_active;
    bool diff_rot = w->owner != 2 || !w->have_remote || cwp_quat_absdot(w->remote_rot, e->rot) < 0.999f;
    w->owner = 2;
    w->gen = e->gen;
    w->have_remote = true;
    w->remote_active = active;
    w->remote_fresh = true;
    if (active || was_active || diff_rot) w->matched = false;
    memcpy(w->remote_pos, e->pos, 12);
    memcpy(w->remote_rot, e->rot, 16);
    cwp_quat_norm(w->remote_rot);
    memcpy(w->remote_angvel, e->val, 12);
    w->remote_ns = now;
}
static void cwp_apply_water(struct CwpWater *w, const CoopWaterPuz *e, uint64_t now) {
    if ((int16_t)(e->gen - w->top) > 0) w->top = e->gen;
    if (!cwp_claim_beats(w->owner, w->gen, e->gen)) return;
    bool raised = (e->flags & COOP_WP_F_ON) != 0;
    bool moving = (e->flags & COOP_WP_F_ACTIVE) != 0;
    if (w->owner != 2 || w->remote_raised != raised || w->remote_moving != moving) {
        LOG("[coop] water: surface %s %u remote y=%.2f target=%.2f (%s, %s)\n", w->name[0] ? w->name : "?", w->hash,
            e->pos[1], e->val[0], raised ? "raised" : "base", moving ? "moving" : "still");
        if (w->owner != 2) w->changed_ns = now;
    }
    w->owner = 2;
    w->gen = e->gen;
    w->have_remote = true;
    w->remote_raised = raised;
    w->remote_moving = moving;
    w->remote_y = e->pos[1];
    w->remote_target_y = e->val[0];
    w->remote_speed = e->val[1];
    w->remote_ns = now;
}
static void cwp_apply_timer(struct CwpTimer *t, const CoopWaterPuz *e, uint64_t now) {
    if (t->kind == COOP_WP_TIMER) {  // periodic SwitchTimer: the host is the canonical owner and ignores the guests'
        if (coop_net_is_host()) return;
        t->owner = 2;
        t->have_remote = true;
        t->remote_on = (e->flags & COOP_WP_F_ON) != 0;
        t->remote_elapsed = e->val[0];
        t->remote_wait = e->val[1];
        t->remote_ns = now;
        return;
    }
    if ((int16_t)(e->gen - t->top) > 0) t->top = e->gen;
    if (!cwp_claim_beats(t->owner, t->gen, e->gen)) return;
    bool on = (e->flags & COOP_WP_F_ON) != 0;
    if (t->owner != 2 || t->gen != e->gen || t->remote_on != on) {
        LOG("[coop] water: timer %s %u remote %s (claim %u, el=%.1f/%.1f)\n", t->name[0] ? t->name : "?", t->hash,
            on ? "ON" : "OFF", e->gen, e->val[0], e->val[1]);
        if (t->owner != 2 || t->gen != e->gen) t->changed_ns = now;
    }
    t->owner = 2;
    t->gen = e->gen;
    t->have_remote = true;
    t->remote_on = on;
    t->remote_elapsed = e->val[0];
    t->remote_wait = e->val[1];
    t->remote_ns = now;
}

static void cwp_pend_store(const CoopWaterPuz *e, uint64_t now) {
    int k = -1;
    for (int i = 0; i < CWP_PEND_MAX; i++)
        if (cwp_pend[i].at_ns && cwp_pend[i].e.hash == e->hash && cwp_pend[i].e.kind == e->kind) { k = i; break; }
    if (k < 0)
        for (int i = 0; i < CWP_PEND_MAX; i++)
            if (!cwp_pend[i].at_ns || now - cwp_pend[i].at_ns > 10000000000ull) { k = i; break; }
    if (k < 0) return;
    cwp_pend[k].e = *e;
    cwp_pend[k].at_ns = now;
}
static void cwp_pend_drain(uint8_t kind, uint32_t hash, void *slot, uint64_t now) {
    for (int i = 0; i < CWP_PEND_MAX; i++) {
        if (!cwp_pend[i].at_ns || cwp_pend[i].e.kind != kind || cwp_pend[i].e.hash != hash) continue;
        if (now - cwp_pend[i].at_ns <= 10000000000ull) {
            if (kind == COOP_WP_WHEEL) cwp_apply_wheel(slot, &cwp_pend[i].e, cwp_pend[i].at_ns);
            else if (kind == COOP_WP_WATER) cwp_apply_water(slot, &cwp_pend[i].e, cwp_pend[i].at_ns);
            else cwp_apply_timer(slot, &cwp_pend[i].e, cwp_pend[i].at_ns);
        }
        cwp_pend[i].at_ns = 0;
    }
}

static void cwp_sync(uint64_t now) {  // (the generation first: an event that arrives before the frame sees the new area)
    uint32_t here;
    cop_gate(now, &here);
    if (cwp_gen != cop_g.gen) cwp_gen = cop_g.gen, cwp_drop();
}

// (share_event, game thread) COOP_EV_WATERPUZ
static void water_event(const uint8_t *data, int len) {
    if (len != (int)sizeof(CoopWaterPuz) || !cwp_on() || load_on) return;
    CoopWaterPuz e;
    memcpy(&e, data, sizeof e);
    uint64_t now = plat_now_ns();
    cwp_sync(now);
    if (!coop_waterpuz_ok(&e) || !cop_g.area || e.area != cop_g.area || strncmp(cop_g.text, "CDungeon", 8)) return;
    if (e.kind == COOP_WP_WHEEL) {
        for (int i = 0; i < cwp_wheel_n; i++)
            if (cwp_wheels[i].hash == e.hash) { cwp_apply_wheel(&cwp_wheels[i], &e, now); return; }
        cwp_pend_store(&e, now);
    } else if (e.kind == COOP_WP_WATER) {
        for (int i = 0; i < cwp_water_n; i++)
            if (cwp_waters[i].hash == e.hash) { cwp_apply_water(&cwp_waters[i], &e, now); return; }
        cwp_pend_store(&e, now);
    } else {
        for (int i = 0; i < cwp_timer_n; i++)
            if (cwp_timers[i].hash == e.hash && cwp_timers[i].kind == e.kind) { cwp_apply_timer(&cwp_timers[i], &e, now); return; }
        cwp_pend_store(&e, now);
    }
}

static uint64_t cwp_now_ns;
static void cwp_found(uint64_t a, const char *name) {
    Cpu *c = cop_c;
    uint64_t now = cwp_now_ns;
    uint32_t uid = LD32(a + PROC_ID);
    if (cwp_wheel_name(name)) {
        for (int i = 0; i < cwp_wheel_n; i++)
            if (cwp_wheels[i].actor == a && cwp_wheels[i].unit_id == uid) return;
        if (cwp_wheel_n >= CWP_WHEEL_MAX) return;
        uint32_t h = actor_hash(c, a);
        uint64_t rb = h ? cop_actor_rb(a) : 0;
        if (!rb) return;
        struct CwpWheel *w = &cwp_wheels[cwp_wheel_n++];
        memset(w, 0, sizeof *w);
        w->hash = h, w->actor = a, w->unit = LD64(a + PROC_UNIT), w->unit_id = uid;
        w->rb = rb, w->body = LD64(rb + 0x78);
        snprintf(w->name, sizeof w->name, "%s", name);
        w->ai = cwp_find_ai(a, G(CWP_VT_WHEEL));
        w->rot_axis = !strncmp(name, "DgnObj_SwitchCapstan", 20) ? 1 : 0;
        if (w->ai) {
            uint64_t axp = LD64(w->ai + 0x60);
            if (in_window(axp)) {
                int ax = (int)LD32(axp);
                if (ax >= 0 && ax <= 2) w->rot_axis = ax;
            }
        }
        memcpy(w->rest_q, (const void *)(uintptr_t)(w->body + 0x1d0), 16);
        cwp_quat_norm(w->rest_q);
        w->found_ns = w->ai_try_ns = now;
        LOG("[coop] water: found wheel %s %u actor %llx rb %llx ai %llx axis %d\n", w->name, w->hash,
            (unsigned long long)w->actor, (unsigned long long)w->rb, (unsigned long long)w->ai, w->rot_axis);
        cwp_pend_drain(COOP_WP_WHEEL, h, w, now);
        return;
    }
    if (cwp_water_name(name)) {
        for (int i = 0; i < cwp_water_n; i++)
            if (cwp_waters[i].actor == a && cwp_waters[i].unit_id == uid) return;
        if (cwp_water_n >= CWP_WATER_MAX) return;
        if (!cwp_link_has_basic(c, a)) return;  // a static water plane: nothing to sync
        uint32_t h = actor_hash(c, a);
        uint64_t ai = h ? cwp_find_ai(a, G(CWP_VT_WATER)) : 0;
        uint64_t rb = ai ? cop_actor_rb(a) : 0;
        if (!rb || !ai) return;
        struct CwpWater *w = &cwp_waters[cwp_water_n++];
        memset(w, 0, sizeof *w);
        w->hash = h, w->actor = a, w->unit = LD64(a + PROC_UNIT), w->unit_id = uid;
        w->rb = rb, w->body = LD64(rb + 0x78), w->ai = ai;
        snprintf(w->name, sizeof w->name, "%s", name);
        w->base_y = cop_f(ai + 0x6c);
        uint64_t lp = LD64(ai + 0x80), sp = LD64(ai + 0x88);
        w->rise_len = in_window(lp) ? cop_f(lp) : 0.0f;
        w->rise_spd = in_window(sp) ? cop_f(sp) : 1.0f;
        if (!isfinite(w->rise_len)) w->rise_len = 0.0f;
        if (!isfinite(w->rise_spd) || w->rise_spd < 0.0f || w->rise_spd > 100.0f) w->rise_spd = 1.0f;
        w->last_raised = cwp_link_is_basic_on(c, a);
        w->found_ns = now;
        LOG("[coop] water: found dynamic surface %s %u actor %llx ai %llx base_y=%.2f rise=%.2f spd=%.2f sig=%d\n", w->name,
            w->hash, (unsigned long long)w->actor, (unsigned long long)w->ai, w->base_y, w->rise_len, w->rise_spd,
            (int)w->last_raised);
        cwp_pend_drain(COOP_WP_WATER, h, w, now);
        return;
    }
    uint8_t kind = cwp_timer_kind(name);
    if (kind) {
        for (int i = 0; i < cwp_timer_n; i++)
            if (cwp_timers[i].actor == a && cwp_timers[i].unit_id == uid) return;
        if (cwp_timer_n >= CWP_TIMER_MAX) return;
        uint32_t h = actor_hash(c, a);
        if (!h) return;
        struct CwpTimer *t = &cwp_timers[cwp_timer_n++];
        memset(t, 0, sizeof *t);
        t->hash = h, t->actor = a, t->unit = LD64(a + PROC_UNIT), t->unit_id = uid;
        t->kind = kind;
        snprintf(t->name, sizeof t->name, "%s", name);
        t->ai = cwp_find_ai(a, cwp_timer_vt(kind));
        if (t->ai) {
            uint64_t wp = LD64(t->ai + 0x38);
            if (in_window(wp)) t->wait_time = cop_f(wp);
            t->last_elapsed = cop_f(t->ai + 0x40);
        }
        if (!isfinite(t->wait_time) || t->wait_time <= 0.0f) t->wait_time = 30.0f;
        t->last_on = (LD32(a + COP_OUT_SIGNALS) & 1) != 0;
        t->last_in_on = cwp_link_is_basic_on(c, a);
        t->found_ns = t->ai_try_ns = now;
        LOG("[coop] water: found timer %s %u actor %llx ai %llx wait=%.1f on=%d in=%d\n", t->name, t->hash,
            (unsigned long long)t->actor, (unsigned long long)t->ai, t->wait_time, (int)t->last_on, (int)t->last_in_on);
        cwp_pend_drain(kind, h, t, now);
    }
}

static bool cwp_send_wheel(struct CwpWheel *w, uint32_t area, const float pos[3], const float rot[4], const float angvel[3],
                           bool spinning, uint64_t now) {
    CoopWaterPuz e;
    memset(&e, 0, sizeof e);
    e.hash = w->hash, e.area = area, e.gen = w->gen;
    e.kind = COOP_WP_WHEEL;
    e.flags = spinning ? (COOP_WP_F_ON | COOP_WP_F_ACTIVE) : 0;
    memcpy(e.pos, pos, 12);
    memcpy(e.rot, rot, 16);
    if (!cwp_quat_norm(e.rot)) e.rot[0] = e.rot[1] = e.rot[2] = 0, e.rot[3] = 1;
    if (spinning) memcpy(e.val, angvel, 12);
    if (!coop_waterpuz_ok(&e)) return false;
    bool ok = coop_net_send_event(COOP_EV_WATERPUZ, &e, sizeof e);
    if (ok) {
        if (spinning != w->spinning_sent)
            LOG("[coop] water: wheel %s %u sent %s (claim %u, angvel %.2f %.2f %.2f)\n", w->name, w->hash,
                spinning ? "spinning" : "stopped", w->gen, e.val[0], e.val[1], e.val[2]);
        w->spinning_sent = spinning;
        w->sent_ns = now;
    }
    return ok;
}
static bool cwp_send_water(struct CwpWater *w, uint32_t area, float cur_y, float target_y, bool raised, bool moving, uint64_t now) {
    CoopWaterPuz e;
    memset(&e, 0, sizeof e);
    e.hash = w->hash, e.area = area, e.gen = w->gen;
    e.kind = COOP_WP_WATER;
    e.flags = (uint8_t)((raised ? COOP_WP_F_ON : 0) | (moving ? COOP_WP_F_ACTIVE : 0));
    e.pos[1] = cur_y;
    e.rot[3] = 1.0f;
    e.val[0] = target_y;
    e.val[1] = w->rise_spd;
    if (!coop_waterpuz_ok(&e)) return false;
    bool ok = coop_net_send_event(COOP_EV_WATERPUZ, &e, sizeof e);
    if (ok) w->sent_ns = now;
    return ok;
}
static bool cwp_send_timer(struct CwpTimer *t, uint32_t area, bool on, float elapsed, uint64_t now) {
    CoopWaterPuz e;
    memset(&e, 0, sizeof e);
    e.hash = t->hash, e.area = area, e.gen = t->gen;
    e.kind = t->kind;
    e.flags = on ? COOP_WP_F_ON : 0;
    e.rot[3] = 1.0f;
    e.val[0] = elapsed < 0.0f ? 0.0f : (elapsed > 10000.0f ? 10000.0f : elapsed);
    e.val[1] = t->wait_time > 0.0f ? t->wait_time : 30.0f;
    if (!coop_waterpuz_ok(&e)) return false;
    bool ok = coop_net_send_event(COOP_EV_WATERPUZ, &e, sizeof e);
    if (ok) t->sent_ns = now;
    return ok;
}

// Is another player closer to `pos` than our own Link (so a wheel moved by them is not claimed by us)?
static bool cwp_remote_closer(const float pos[3], float max_m) {
    float me[3];
    if (!player_pos(me)) return false;
    float d_me = cop_dist3(pos, me);
    for (int i = 0; i < cop_t.n; i++) {
        float d_r = cop_dist3(pos, cop_t.pos[i]);
        if (d_r < max_m && d_r + 0.5f < d_me) return true;
    }
    return false;
}

static void cwp_wheels_frame(Cpu *c, uint32_t here, bool together, uint64_t now) {
    for (int i = 0; i < cwp_wheel_n; i++) {
        struct CwpWheel *w = &cwp_wheels[i];
        if (!cwp_wheel_alive(w)) { cwp_wheels[i--] = cwp_wheels[--cwp_wheel_n]; continue; }
        if (!w->ai && now - w->ai_try_ns > 500000000ull) {
            w->ai_try_ns = now;
            w->ai = cwp_find_ai(w->actor, G(CWP_VT_WHEEL));
            if (w->ai) {
                uint64_t axp = LD64(w->ai + 0x60);
                if (in_window(axp)) {
                    int ax = (int)LD32(axp);
                    if (ax >= 0 && ax <= 2) w->rot_axis = ax;
                }
            }
        }
        if (!together) {
            w->owner = 0, w->have_remote = false, w->remote_active = false, w->spinning_sent = false;
            continue;
        }
        float pos[3], cur_q[4], angvel[3];
        memcpy(pos, (const void *)(uintptr_t)(w->body + 0x1a0), 12);
        memcpy(cur_q, (const void *)(uintptr_t)(w->body + 0x1d0), 16);
        cwp_quat_norm(cur_q);
        cwp_get_angvel(c, w->rb, angvel);
        float ang_spd = sqrtf(angvel[0] * angvel[0] + angvel[1] * angvel[1] + angvel[2] * angvel[2]);
        uint32_t sig = LD32(w->actor + COP_OUT_SIGNALS) & 7u;
        bool spinning = ang_spd > 0.08f || sig != 0;
        bool remote_live = w->have_remote && w->remote_active && now - w->remote_ns < 1500000000ull;

        if (w->owner == 0) {
            bool settled = now - w->found_ns > 1500000000ull;
            if (!settled) memcpy(w->rest_q, cur_q, 16);
            bool moved = ang_spd > 0.12f || sig != 0 || cwp_quat_absdot(cur_q, w->rest_q) < 0.998f;
            if (settled && moved && !cwp_remote_closer(pos, 5.0f)) {
                w->gen = w->top = (uint16_t)((w->top > w->gen ? w->top : w->gen) + 1);
                w->owner = 1, w->changed_ns = now, w->sent_ns = 0, w->claim_frames = 0;
                LOG("[coop] water: wheel %s %u moved here: ours (claim %u, spd=%.2f sig=%u)\n", w->name, w->hash, w->gen, ang_spd, sig);
            }
        } else if (w->owner == 2 && !remote_live && now - w->changed_ns > 2500000000ull) {
            bool want = ang_spd > 0.25f && !cwp_remote_closer(pos, 5.0f);
            if (want) {
                if (++w->claim_frames >= 4) {
                    w->gen = w->top = (uint16_t)((w->top > w->gen ? w->top : w->gen) + 1);
                    w->owner = 1, w->changed_ns = now, w->sent_ns = 0, w->claim_frames = 0;
                    w->have_remote = false, w->remote_active = false;
                    LOG("[coop] water: wheel %s %u taken over here (claim %u, spd=%.2f)\n", w->name, w->hash, w->gen, ang_spd);
                }
            } else {
                w->claim_frames = 0;
            }
        }

        if (w->owner == 1) {
            uint64_t since = now - w->sent_ns;
            if (!w->sent_ns || spinning != w->spinning_sent || (spinning && since >= 80000000ull) || (!spinning && since >= 3000000000ull))
                cwp_send_wheel(w, here, pos, cur_q, angvel, spinning, now);
            if (!spinning) memcpy(w->rest_q, cur_q, 16);
        } else if (w->owner == 2 && w->have_remote) {
            if (remote_live) {
                float dt = (float)(now - w->remote_ns) / 1e9f;
                if (dt > 0.25f) dt = 0.25f;
                float target_q[4];
                cwp_quat_extrap(w->remote_rot, w->remote_angvel, dt, target_q);
                // Only nudge the transform if the angle drifted > ~8 deg (or the first frame after a packet with > ~4 deg)
                float dot = cwp_quat_absdot(cur_q, target_q);
                if ((w->remote_fresh && dot < 0.9993f) || dot < 0.9975f) {
                    float m[12];
                    cop_quat_mtx(target_q, w->remote_pos, m);
                    cop_rb_unfix(c, w->rb);
                    cop_rb_set_transform(c, w->rb, m);
                }
                w->remote_fresh = false;
                cwp_set_angvel(c, w->rb, w->remote_angvel);
            } else if (!w->matched) {
                float zero[3] = {0, 0, 0};
                cwp_set_angvel(c, w->rb, zero);
                if (cwp_quat_absdot(cur_q, w->remote_rot) < 0.9995f) {
                    float m[12];
                    cop_quat_mtx(w->remote_rot, w->remote_pos, m);
                    cop_rb_set_transform(c, w->rb, m);
                }
                memcpy(w->rest_q, w->remote_rot, 16);
                w->matched = true;
                w->remote_fresh = false;
                LOG("[coop] water: wheel %s %u matched at rest\n", w->name, w->hash);
            }
        }
    }
}

static void cwp_waters_frame(Cpu *c, uint32_t here, bool together, uint64_t now) {
    for (int i = 0; i < cwp_water_n; i++) {
        struct CwpWater *w = &cwp_waters[i];
        if (!cwp_water_alive(w)) { cwp_waters[i--] = cwp_waters[--cwp_water_n]; continue; }
        if (!together) {
            w->owner = 0, w->have_remote = false;
            continue;
        }
        float cur_y = cop_f(w->actor + ACTOR_MTX + 0x1c);
        bool raised = cwp_link_is_basic_on(c, w->actor);
        float target_y = raised ? (w->base_y + w->rise_len) : w->base_y;
        bool moving = fabsf(cur_y - target_y) > 0.05f;
        bool changed = raised != w->last_raised;
        w->last_raised = raised;

        if (w->owner == 0) {
            if ((changed && now - w->found_ns > 1500000000ull) || (coop_net_is_host() && now - w->found_ns > 2000000000ull)) {
                w->gen = w->top = (uint16_t)((w->top > w->gen ? w->top : w->gen) + 1);
                w->owner = 1, w->changed_ns = now, w->sent_ns = 0;
            }
        } else if (w->owner == 2 && changed && now - w->changed_ns > 1500000000ull && (!w->have_remote || raised != w->remote_raised)) {
            w->gen = w->top = (uint16_t)((w->top > w->gen ? w->top : w->gen) + 1);
            w->owner = 1, w->changed_ns = now, w->sent_ns = 0;
        }

        if (w->owner == 1) {
            uint64_t since = now - w->sent_ns;
            if (!w->sent_ns || changed || moving != w->last_moving || (moving && since >= 250000000ull) || (!moving && since >= 3000000000ull))
                cwp_send_water(w, here, cur_y, target_y, raised, moving, now);
        } else if (w->owner == 2 && w->have_remote && now - w->remote_ns < 5000000000ull) {
            // Only align the height when our incoming signal agrees with the owner's target, so the WaterSurface AI never fights us
            if (raised == w->remote_raised) {
                float want_y = w->remote_y;
                if (w->remote_moving) {
                    float age = (float)(now - w->remote_ns) / 1e9f;
                    if (age > 0.5f) age = 0.5f;
                    float dir = (w->remote_target_y > w->remote_y) ? 1.0f : -1.0f;
                    want_y += dir * w->remote_speed * age;
                    if ((dir > 0.0f && want_y > w->remote_target_y) || (dir < 0.0f && want_y < w->remote_target_y)) want_y = w->remote_target_y;
                }
                if (fabsf(cur_y - want_y) > 0.35f) {
                    float m[12];
                    memcpy(m, (const void *)(uintptr_t)(w->actor + ACTOR_MTX), 48);
                    m[7] = want_y;
                    if (w->remote_moving) {
                        cwp_move_keyframed(c, w->rb, m);
                    } else {
                        cop_rb_set_transform(c, w->rb, m);
                        static const float zero[3] = {0, 0, 0};
                        cop_rb_set_linvel(c, w->rb, zero);
                    }
                }
            }
        }
        w->last_moving = moving;
    }
}

static void cwp_timers_frame(Cpu *c, uint32_t here, bool together, uint64_t now) {
    bool host = coop_net_is_host();
    for (int i = 0; i < cwp_timer_n; i++) {
        struct CwpTimer *t = &cwp_timers[i];
        if (!cop_alive(t->actor, t->unit, t->unit_id)) { cwp_timers[i--] = cwp_timers[--cwp_timer_n]; continue; }
        if (!t->ai && now - t->ai_try_ns > 500000000ull) {
            t->ai_try_ns = now;
            t->ai = cwp_find_ai(t->actor, cwp_timer_vt(t->kind));
            if (t->ai) {
                uint64_t wp = LD64(t->ai + 0x38);
                if (in_window(wp) && isfinite(cop_f(wp)) && cop_f(wp) > 0.0f) t->wait_time = cop_f(wp);
            }
        }
        if (!t->ai || !in_window(t->ai + 0x48) || LD64(t->ai) != cwp_timer_vt(t->kind) || LD64(t->ai + 8) != t->actor) continue;

        bool on = (LD32(t->actor + COP_OUT_SIGNALS) & 1) != 0;
        float elapsed = cop_f(t->ai + 0x40);
        if (!isfinite(elapsed) || elapsed < 0.0f) elapsed = 0.0f;
        bool has_in = cwp_link_has_basic(c, t->actor);
        bool in_on = has_in ? cwp_link_is_basic_on(c, t->actor) : false;

        if (!together) {
            t->owner = 0, t->have_remote = false;
            t->last_on = on, t->last_elapsed = elapsed, t->last_in_on = in_on;
            continue;
        }

        if (t->kind == COOP_WP_TIMER) {  // periodic oscillator: the host is the canonical owner
            if (host) {
                bool active = !has_in || in_on || on;
                if (active && (on != t->last_on || !t->sent_ns || now - t->sent_ns >= 2000000000ull)) cwp_send_timer(t, here, on, elapsed, now);
            } else if (t->have_remote && now - t->remote_ns < 5000000000ull) {
                // Only adjust if the timer is free-running or its gating input is ON locally
                if (!has_in || in_on) {
                    float wt = t->wait_time > 1.0f ? t->wait_time : t->remote_wait;
                    float want_el = t->remote_elapsed + (float)(now - t->remote_ns) / 1e9f * 30.0f;
                    bool want_on = t->remote_on;
                    for (int k = 0; k < 4 && wt > 1.0f && want_el >= wt; k++) want_el -= wt, want_on = !want_on;
                    if (want_el >= wt) want_el = wt - 0.5f;
                    if (on != want_on && now - t->applied_ns > 250000000ull) {
                        cwp_ai_change_child(c, t->ai, want_on ? CWP_STR_ON : CWP_STR_OFF);
                        cop_stf(t->ai + 0x40, want_el);
                        t->applied_ns = now;
                        LOG("[coop] water: SwitchTimer %u aligned to host (%s, el=%.1f/%.1f)\n", t->hash, want_on ? "ON" : "OFF", want_el, wt);
                    } else if (on == want_on && fabsf(elapsed - want_el) > 6.0f && want_el > 3.0f && want_el < wt - 3.0f &&
                               now - t->applied_ns > 500000000ull) {
                        cop_stf(t->ai + 0x40, want_el);
                        t->applied_ns = now;
                    }
                }
            }
            t->last_on = on, t->last_elapsed = elapsed, t->last_in_on = in_on;
            continue;
        }

        // SwitchTimeLimited and SwitchTimeLag: the owner is whoever triggers it
        bool ours_edge = (on != t->last_on) && (now - t->applied_ns > 1000000000ull) && (now - t->found_ns > 1000000000ull);
        bool counting_start = (t->kind == COOP_WP_TIMELAG) && in_on && !on && elapsed > 1.0f && t->last_elapsed <= 1.0f &&
                              (now - t->applied_ns > 1000000000ull);
        bool retriggered = (t->kind == COOP_WP_LIMITED) && on && in_on && !t->last_in_on && (now - t->applied_ns > 1000000000ull);

        if (t->owner == 0 && (ours_edge || counting_start)) {
            t->gen = t->top = (uint16_t)((t->top > t->gen ? t->top : t->gen) + 1);
            t->owner = 1, t->changed_ns = now, t->sent_ns = 0;
        } else if (t->owner == 2 && (retriggered || (ours_edge && on && !t->remote_on && now - t->changed_ns > 1000000000ull))) {
            t->gen = t->top = (uint16_t)((t->top > t->gen ? t->top : t->gen) + 1);
            t->owner = 1, t->changed_ns = now, t->sent_ns = 0, t->have_remote = false;
        }

        if (t->owner == 1) {
            bool active = (t->kind == COOP_WP_LIMITED) ? on : (on || (in_on && elapsed > 0.5f));
            uint64_t since = now - t->sent_ns;
            if (!t->sent_ns || on != t->last_on || retriggered || (active && since >= 400000000ull)) {
                cwp_send_timer(t, here, on, elapsed, now);
                if (on != t->last_on)
                    LOG("[coop] water: %s %u %s here (sent, claim %u, el=%.1f/%.1f)\n", t->name, t->hash, on ? "ON" : "OFF", t->gen, elapsed, t->wait_time);
            }
            if (!active && !on && now - t->changed_ns > 2000000000ull) t->owner = 0;
        } else if (t->owner == 2 && t->have_remote) {
            float wt = t->wait_time > 1.0f ? t->wait_time : t->remote_wait;
            float want_el = t->remote_elapsed + (float)(now - t->remote_ns) / 1e9f * 30.0f;
            if (t->kind == COOP_WP_LIMITED) {
                if (t->remote_on && want_el < wt && now - t->remote_ns < 5000000000ull) {
                    if (!on && now - t->applied_ns > 250000000ull) {
                        cwp_ai_change_child(c, t->ai, CWP_STR_ON);
                        cop_stf(t->ai + 0x40, want_el);
                        t->applied_ns = now;
                        LOG("[coop] water: SwitchTimeLimited %u ON here too (el=%.1f/%.1f)\n", t->hash, want_el, wt);
                    } else if (on && !in_on && fabsf(elapsed - want_el) > 4.5f && want_el < wt - 2.0f && now - t->applied_ns > 400000000ull) {
                        cop_stf(t->ai + 0x40, want_el);
                        t->applied_ns = now;
                    }
                } else if (!t->remote_on || want_el >= wt) {
                    if (on && !in_on && now - t->applied_ns > 250000000ull) {
                        cwp_ai_change_child(c, t->ai, CWP_STR_OFF);
                        cop_stf(t->ai + 0x40, 0.0f);
                        t->applied_ns = now;
                        LOG("[coop] water: SwitchTimeLimited %u OFF here too\n", t->hash);
                    }
                    if (!on) t->owner = 0, t->have_remote = false;
                }
            } else {
                // SwitchTimeLag: only act while our incoming signal is ON, so its own calc never fights us
                if (in_on && now - t->remote_ns < 5000000000ull) {
                    if (t->remote_on && !on && now - t->applied_ns > 250000000ull) {
                        cwp_ai_change_child(c, t->ai, CWP_STR_ON);
                        cop_stf(t->ai + 0x40, 0.0f);
                        t->applied_ns = now;
                        LOG("[coop] water: SwitchTimeLag %u ON here too\n", t->hash);
                    } else if (!t->remote_on && !on && want_el < wt - 2.0f && fabsf(elapsed - want_el) > 4.5f &&
                               now - t->applied_ns > 400000000ull) {
                        cop_stf(t->ai + 0x40, want_el);
                        t->applied_ns = now;
                    }
                } else if (!t->remote_on && !in_on && !on) {
                    t->owner = 0, t->have_remote = false;
                }
            }
        }
        t->last_on = on, t->last_elapsed = elapsed, t->last_in_on = in_on;
    }
}

static void cwp_frame(Cpu *c, uint32_t here, uint64_t now) {
    if (!cwp_on() || !cwp_code_ok() || strncmp(cop_g.text, "CDungeon", 8)) return;
    bool together = cop_others(here) > 0;
    if (!together) {  // (alone: what was tracked stays, unowned; nothing is scanned)
        cwp_wheels_frame(c, here, false, now), cwp_waters_frame(c, here, false, now), cwp_timers_frame(c, here, false, now);
        return;
    }
    static uint64_t scan_ns;
    if (now >= scan_ns) {
        scan_ns = now + 2000000000ull;
        cwp_now_ns = now;
        cop_walk(c, cwp_want, cwp_found);
    }
    cwp_wheels_frame(c, here, true, now);
    cwp_waters_frame(c, here, true, now);
    cwp_timers_frame(c, here, true, now);
}

// ---- rail lifts
static int crl_c = -1;
static bool railsync_on(void) { return cop_on("SAVAGEWIND_COOP_RAILSYNC", &crl_c); }
static struct Rail {
    uint64_t actor, unit;
    uint32_t id, hash;
    float last_cur[3];
    uint64_t last_ns, hard_ns;
    bool have_last;
    int state_logged;  // (log: the last case seen, so each change is one line)
} rails[CRL_MAX];
static int rail_n;
static uint32_t rail_gen;
static uint64_t rail_scan_ns;

static int crl_want(const char *n) {
    return !strcmp(n, "RailLift") || !strcmp(n, "RailLift_B") || !strcmp(n, "DgnObj_Hrl_RailLift_6x6_01") ? 0 : -1;
}
static void crl_found(uint64_t a, const char *nm) {
    if (rail_n >= CRL_MAX) return;
    uint32_t id = LD32(a + PROC_ID);
    for (int i = 0; i < rail_n; i++)
        if (rails[i].actor == a && rails[i].id == id) return;
    struct Rail *r = &rails[rail_n++];
    memset(r, 0, sizeof *r);
    r->actor = a, r->unit = LD64(a + PROC_UNIT), r->id = id, r->hash = actor_hash(cop_c, a);
    LOG("[coop] rails: %s %u found (%llx)\n", nm, r->hash, (unsigned long long)a);
}
static uint64_t rail_ai(uint64_t actor) {  // the actor's RailMoveObject AI (in the AI manager's list)
    uint64_t man = LD64(actor + 0x558);
    if (!in_window(man) || !in_window(man + 0x88)) return 0;
    uint32_t n = LD32(man + 0x78);
    uint64_t list = LD64(man + 0x80);
    for (uint32_t i = 0; i < n && i < 64 && in_window(list + (uint64_t)i * 8); i++) {
        uint64_t ai = LD64(list + (uint64_t)i * 8);
        if (in_window(ai) && in_window(ai + 0x78) && LD64(ai) == G(CRL_AI_VT) && LD64(ai + 8) == actor) return ai;
    }
    return 0;
}
static uint64_t rail_child(uint64_t ai) {  // its active child: MoveToTarget or StopForLimitedTime
    uint16_t i = LD16(ai + 0x1c);
    if (i >= LD32(ai + 0x28)) return 0;
    uint64_t slot = LD64(ai + 0x30) + (uint64_t)i * 8;
    uint64_t ch = in_window(slot) ? LD64(slot) : 0;
    return in_window(ch) && in_window(ch + 0x60) ? ch : 0;
}
// The list of loaded rail lifts (rescanned every second; emptied on an area change or a save load)
static bool rails_scan(Cpu *c, uint64_t now) {  // false: not now (loading or settling): nothing is known
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (rail_gen != cop_g.gen) rail_gen = cop_g.gen, rail_n = 0;
    if (!ok || cop_others(here) <= 0) return false;  // (alone, or loading: nothing to keep in step; no scan)
    for (int i = 0; i < rail_n; i++)
        if (!cop_alive(rails[i].actor, rails[i].unit, rails[i].id)) rails[i--] = rails[--rail_n];
    if (now - rail_scan_ns >= 1000000000ull) {
        rail_scan_ns = now;
        cop_walk(c, crl_want, crl_found);
    }
    return true;
}

// Host: our lifts' rail state for the object list (call it where the objects are put together, before the physics
// objects, and add the entries to what coop_net_set_objects gets). Returns how many entries went into out.
static int rails_fill(Cpu *c, CoopObject *out, int max) {
    if (!railsync_on() || !coop_net_is_host() || !enemies_ready() || framepace_in_menu()) return 0;
    uint64_t now = plat_now_ns();
    if (!rails_scan(c, now)) return 0;
    int n = 0;
    for (int i = 0; i < rail_n && n < max; i++) {
        struct Rail *r = &rails[i];
        uint64_t ai = rail_ai(r->actor), ch = ai ? rail_child(ai) : 0;
        if (!ch) continue;
        bool moving = LD64(ch) == G(CRL_MOVE_VT);
        if (!moving && LD64(ch) != G(CRL_STOP_VT)) continue;
        CoopObject e = {.hash = r->hash, .flags = COOP_OBJ_RAIL};
        if (moving) {
            memcpy(e.pos, (const void *)(uintptr_t)(ch + 0x30), 12);
            double dt = r->have_last && now > r->last_ns ? (now - r->last_ns) / 1e9 : 0;
            if (dt > 0.005 && dt < 0.5)
                for (int j = 0; j < 3; j++) e.vel[j] = (float)((e.pos[j] - r->last_cur[j]) / dt);
        } else {
            const float *m = (const float *)(uintptr_t)(r->actor + ACTOR_MTX);
            e.pos[0] = m[3], e.pos[1] = m[7], e.pos[2] = m[11];
        }
        memcpy(r->last_cur, e.pos, 12), r->last_ns = now, r->have_last = moving;
        e.rot[0] = cop_f(ai + 0x6c), e.rot[1] = cop_f(ai + 0x70), e.rot[2] = (float)LD8(ai + 0x74);
        e.rot[3] = moving ? -1.0f : cop_f(ch + 0x58);
        bool ok = r->hash != 0;
        for (int j = 0; j < 3; j++) ok = ok && isfinite(e.pos[j]) && isfinite(e.vel[j]) && fabsf(e.vel[j]) < 50;
        for (int j = 0; j < 4; j++) ok = ok && isfinite(e.rot[j]);
        if (ok) out[n++] = e;
    }
    return n;
}

static void rail_log(struct Rail *r, int st, const char *what, float a, float b) {
    if (r->state_logged == st) return;
    r->state_logged = st;
    LOG("[coop] rails: lift %u %s (%.2f, %.2f) (RAILSYNC)\n", r->hash, what, a, b);
}

// Guest: steer our lifts to the host's
static void rails_frame(Cpu *c, uint64_t now) {
    if (!railsync_on() || coop_net_is_host() || !coop_net_on()) return;
    if (!rails_scan(c, now)) return;
    static uint64_t last_ns;
    float dt = last_ns && now > last_ns ? (float)((now - last_ns) / 1e9) : 0;
    last_ns = now;
    if (dt <= 0 || dt > 0.25f) return;
    static float corr_v = -1;
    if (corr_v < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_RAILSYNC_V");
        corr_v = e && atof(e) > 0 ? (float)atof(e) : CRL_SYNC_V;
    }
    for (int i = 0; i < rail_n; i++) {
        struct Rail *r = &rails[i];
        CoopObject h = {0};
        double age;
        bool have = r->hash && coop_net_remote_object(r->hash, &h, &age);
        uint64_t ai = rail_ai(r->actor), ch = ai ? rail_child(ai) : 0;
        if (!have || !(h.flags & COOP_OBJ_RAIL) || h.pid != 0 || age > 0.5) continue;  // (only the host runs the lifts)
        if (!ch) continue;
        // (the host's rail coordinates are written into our lift's AI: only accept ones inside our own rail - point
        // count at rail +0x18, the rail at AI +0x60 - and a sane wait time, so a bad packet can only be ignored)
        uint64_t rail = LD64(ai + 0x60);
        float npts = in_window(rail) ? (float)LD32(rail + 0x18) : 0;
        if (!(npts >= 1 && h.rot[0] >= 0 && h.rot[0] <= npts && h.rot[1] >= 0 && h.rot[1] <= npts && h.rot[2] >= 0 &&
              h.rot[2] <= 255 && h.rot[3] >= -1 && h.rot[3] <= 3600))
            continue;
        bool hmove = h.rot[3] < 0, gmove = LD64(ch) == G(CRL_MOVE_VT);
        if (!gmove && LD64(ch) != G(CRL_STOP_VT)) continue;
        const float *m = (const float *)(uintptr_t)(r->actor + ACTOR_MTX);
        float mine[3] = {m[3], m[7], m[11]};
        if (cop_dist3(mine, h.pos) > 80) continue;  // (not the same rail: another stage's lift with this hash)
        float gc = cop_f(ai + 0x6c), gd = cop_f(ai + 0x70);
        uint8_t gdir = LD8(ai + 0x74), hdir = (uint8_t)h.rot[2];
        bool same_leg = fabsf(gd - h.rot[1]) < 0.01f && gdir == hdir;
        float target[3] = {h.pos[0] + h.vel[0] * (float)age, h.pos[1] + h.vel[1] * (float)age, h.pos[2] + h.vel[2] * (float)age};
        if (cop_dist3(mine, target) > 80) continue;
        if (gmove && !hmove && fabsf(gc - h.rot[0]) < 0.01f && cop_dist3(mine, h.pos) < 1.5f) {
            // our lift left the point the host still waits at (a few frames early): held there until the host's goes
            memcpy((void *)(uintptr_t)(ch + 0x30), h.pos, 12);
            rail_log(r, 5, "held at the stop until the host's leaves", gc, h.rot[3]);
            continue;
        }
        if (gmove && (hmove ? same_leg && fabsf(gc - h.rot[0]) < 0.01f : fabsf(gd - h.rot[0]) < 0.01f)) {
            // our leg is the host's (or ends where the host waits): our cursor moves toward the host's lift
            float *cur = (float *)(uintptr_t)(ch + 0x30);
            float e[3] = {target[0] - cur[0], target[1] - cur[1], target[2] - cur[2]};
            float d = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            if (d > CRL_SET_M) {
                memcpy(cur, target, 12);
                LOG("[coop] rails: lift %u was %.1f m off the host's: set (RAILSYNC)\n", r->hash, d);
            } else if (d > 0.02f) {
                float step = corr_v * dt;
                if (step > d) step = d;
                for (int j = 0; j < 3; j++) cur[j] += e[j] / d * step;
            }
            rail_log(r, d > 0.3f ? 1 : 2, d > 0.3f ? "catching up with the host's" : "in step with the host's", d, 0);
            continue;
        }
        if (!gmove && !hmove && fabsf(gc - h.rot[0]) < 0.01f && gdir == hdir) {  // the same wait: the host's clock
            float *el = (float *)(uintptr_t)(ch + 0x58);
            if (*el > h.rot[3] + 0.5f || *el < h.rot[3] - 3) *el = h.rot[3];  // (never ahead: ours must not leave first)
            rail_log(r, 3, "waiting with the host's", gc, h.rot[3]);
            continue;
        }
        if (!gmove && hmove && fabsf(gc - h.rot[0]) < 0.01f) {  // the host just left the point we wait at: go too
            cop_stf(ai + 0x70, h.rot[1]), ST8(ai + 0x74, hdir);
            Cpu saved = *c;
            c->x[0] = ai;
            guest_call(c, G(CRL_A_ENTER_MOVE));
            *c = saved;
            rail_log(r, 4, "leaves its stop with the host's", gc, h.rot[1]);
            continue;
        }
        if (!gmove && hmove && fabsf(gc - h.rot[1]) < 0.01f) {  // ours arrived first where the host's is going: wait
            cop_stf(ch + 0x58, 0.0f);
            rail_log(r, 6, "arrived first: waits for the host's", gc, h.rot[1]);
            continue;
        }
        if (now - r->hard_ns < 2000000000ull) continue;
        r->hard_ns = now;
        // another leg / wait altogether: our lift onto the host's (one jump)
        cop_stf(ai + 0x6c, h.rot[0]), ST8(ai + 0x74, hdir);
        Cpu saved = *c;
        c->x[0] = ai;
        if (hmove) {
            cop_stf(ai + 0x70, h.rot[1]);
            guest_call(c, G(CRL_A_ENTER_MOVE));
            uint64_t mv = rail_child(ai);  // (the leg starts at its start point: our cursor where the host's is now)
            if (mv && LD64(mv) == G(CRL_MOVE_VT)) memcpy((void *)(uintptr_t)(mv + 0x30), target, 12);
        } else {
            guest_call(c, G(CRL_A_ENTER_STOP));
            uint64_t st = rail_child(ai);  // (entering the wait cleared its clock: the host's)
            if (st && LD64(st) == G(CRL_STOP_VT)) cop_stf(st + 0x58, h.rot[3]);
        }
        *c = saved;
        r->state_logged = 0;
        LOG("[coop] rails: lift %u on another %s than the host's (ours %s %.2f -> %.2f dir %u, host %s %.2f -> %.2f dir %u): put on the "
            "host's (RAILSYNC)\n", r->hash, hmove ? "leg" : "stop", gmove ? "moving" : "waiting", gc, gd, gdir,
            hmove ? "moving" : "waiting", h.rot[0], h.rot[1], hdir);
    }
}

// Every frame (game thread, with a world up; net_frame): the shrine puzzles and, on a guest, the rail lifts
static void water_frame(Cpu *c, uint64_t pinfo) {
    (void)pinfo;
    if (!enemies_ready()) return;  // (actor_hash needs the HashId string: 1.9.0's)
    uint64_t now = plat_now_ns();
    cwp_sync(now);
    uint32_t here;
    if (!cop_gate(now, &here) || framepace_in_menu()) return;
    rails_frame(c, now);
    cwp_frame(c, here, now);
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void water_reset(void) {
    cwp_wheel_n = cwp_water_n = cwp_timer_n = 0, cwp_gen = 0;
    memset(cwp_pend, 0, sizeof cwp_pend);
    memset(rails, 0, sizeof rails), rail_n = 0, rail_gen = 0, rail_scan_ns = 0;
}
