// Part of runtime/coop.c (included there, same translation unit): the Divine Beasts.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/beast.inc (the terminal count and the moving parts).
//
// A beast's interior is its own area "MainFieldDungeon/Remains<Water|Fire|Wind|Electric>". The per-object flags there are
// shared by coop_share.inc (the prefix "MainFieldDungeon"); what that cannot do is here:
//  - the terminal count. Each terminal's event (Demo044_0 Access00..04) turns its own bool on and lowers the s32
//    Counter_Terminal<Beast> (5 at the start); at 0 the main control unit opens. A terminal the other player activated
//    reaches us only as its bool (coop_share.inc), so the counter is put back to "5 - terminals on" whenever it disagrees
//    for 2 s and no event runs. The terminal events themselves are not replayed for the partner (coop_story.inc: they
//    would count twice).
//  - the moving parts (COOP_EV_BEAST_ROT, protocol 36). Vah Ruta's trunk is turned by the Slate's beast map: the rotate
//    tag actor DungeonRotateTagRemainsWater's AI (actor +0x558) has at +0x190 the turning action with the current angle
//    at +0x80 (radians) and its speed at +0x84; Vah Rudania's tilt (DungeonRotateTagRemainsFire) is a sibling class of
//    the same base (target at +0xd8 instead of +0x110). The owner is the last mover: a game whose own tag turns sends the
//    angle (every 0.2 s while it turns, every 4 s after); the other game, while its own tag is still, swings its angle
//    toward the received one at the part's own speed and applies it through the game's own apply function.
//    With more than two players every game that is not turning the part follows the last angle received.
//
// Only polling and guest calls (no function hook): the same in Recompiled and Native mode.
// SAVAGEWIND_COOP_BEAST=0 turns the beast parts off; SAVAGEWIND_COOP_BEASTROT=0 only the moving parts.
//
// Not ported: the dev commands (`coop s32`, `coop watchai`): they are research tools, and gdt_get_s32 / gdt_set_s32 are in
// coop_share.inc already.
//
// Integration (see the report): beast_frame(c) once per frame in net_frame (after switches_frame); beast_event(type, data,
// len) from share_frame's event loop; beast_not_in_world(); beast_reset().
#define BEAST_A_ROT_APPLY 0x7000633638ull      // FUN_7100633638(action, vec3 *, bool past target)
#define BEAST_ROT_VT 0x7001be4ab8ull           // Vah Ruta's turning action
#define BEAST_ROT_VT_FIRE 0x7001be4d18ull      // Vah Rudania's
#define BEAST_ROT_MAX 8
#define BEAST_ROT_STEP 0.00698f                // rad per frame (the action's own +0x88)
#define BEAST_COUNT_MS 500                     // the terminal count is looked at twice a second
static bool beast_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_BEAST", &on); }
static bool beast_rot_on(void) {
    static int on = -1;
    return beast_on() && cop_on("SAVAGEWIND_COOP_BEASTROT", &on);
}
static const struct { const char *name; uint32_t term[5]; } beast_tab[] = {
    {"Water", {1474232055u, 2841367266u, 969080608u, 3878009531u, 2418182701u}},
    {"Fire", {2189178038u, 830334165u, 114051416u, 2028699826u, 2019624366u}},
    {"Wind", {346006798u, 3082533551u, 646222239u, 260772032u, 2384676482u}},
    {"Electric", {2032252909u, 2536494785u, 1770834567u, 1283068278u, 1285400923u}},
};
// index into beast_tab of the beast the area text names ("MainFieldDungeon/RemainsWater"), or -1
static int beast_of(const char *area) {
    if (strncmp(area, "MainFieldDungeon/Remains", 24)) return -1;
    for (int b = 0; b < 4; b++)
        if (!strcmp(area + 24, beast_tab[b].name)) return b;
    return -1;
}

static uint32_t beast_target_off(uint64_t vt) {
    return vt == G(BEAST_ROT_VT) ? 0x110 : vt == G(BEAST_ROT_VT_FIRE) ? 0xd8 : 0;
}
static struct BeastRot {
    uint64_t actor, unit, obj, vt;
    uint32_t id, hash, tgt;           // tgt: the action's target angle field (beast_target_off)
    bool mine, moving, have_remote;
    float remote, sent, last, wrote;  // last: the angle last frame; wrote: what we wrote there last frame (follower)
    int still;                        // frames the angle has not changed
    uint64_t sent_ns;
} beast_rot[BEAST_ROT_MAX];
static int beast_rot_n;
static uint32_t beast_rot_area, beast_rot_gen;
static uint64_t beast_rot_scan_ns;
static uint64_t beast_mem;            // guest scratch: the rotation vector (reset on reboot)
static Cpu *beast_cur_c;              // for the scan's callbacks
static bool beast_cur_fresh;
static bool beast_code_ok(void) {  // (the apply function's first instruction, sub sp, sp, #0x80, as the lifted 1.9.0 code has it)
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(BEAST_A_ROT_APPLY)) == 0xd10203ffu;
        if (!ok) LOG("[coop] beast: 1.9.0's code differs at the apply function: the trunk's angle is only written\n");
    }
    return ok > 0;
}

static int beast_rot_want(const char *n) { return !strncmp(n, "DungeonRotateTag", 16) ? 0 : -1; }
static void beast_rot_add(uint64_t a, const char *name) {
    if (beast_rot_n >= BEAST_ROT_MAX || !in_window(a) || !in_window(a + 0x600)) return;
    uint64_t ai = LD64(a + 0x558), obj = in_window(ai) ? LD64(ai + 0x190) : 0;
    if (!in_window(obj) || !in_window(obj + 0x120) || !beast_target_off(LD64(obj)) || LD64(obj + 8) != a) return;
    struct BeastRot *r = &beast_rot[beast_rot_n++];
    memset(r, 0, sizeof *r);
    r->actor = a, r->obj = obj, r->vt = LD64(obj), r->tgt = beast_target_off(r->vt);
    r->unit = LD64(a + PROC_UNIT);
    r->id = in_window(r->unit) ? LD32(r->unit + UNIT_ID) : 0;
    r->hash = actor_hash(beast_cur_c, a);
    r->last = r->wrote = cop_f(obj + 0x80);
    if (!r->hash || !in_window(r->unit)) { beast_rot_n--; return; }  // (no HashId: nothing to name it by)
    if (beast_cur_fresh) LOG("[coop] beast: moving part %s (hash %u) angle %.3f\n", name, r->hash, r->last);
}
static bool beast_rot_alive(const struct BeastRot *r) {
    return cop_alive(r->actor, r->unit, r->id) && in_window(r->obj) && LD64(r->obj) == r->vt && LD64(r->obj + 8) == r->actor;
}
static void beast_rot_send(struct BeastRot *r, float ang, uint64_t now) {
    CoopBeastRot e = {r->hash, beast_rot_area, ang};
    coop_net_send_event(COOP_EV_BEAST_ROT, &e, sizeof e);
    r->sent = ang, r->sent_ns = now;
}
// The angle alone is the action's bookkeeping: the trunk the player sees (scenery, physics) is moved by the action's
// per-frame code only while it runs, through FUN_7100633638(action, angle * axis, past target). The axis (+0x70..+0x78) is
// set on the action's enter: column *(int *)(action+0x20) of the actor's matrix rows at actor+0x3d0/+0x3e0/+0x3f0. The
// follower's action never entered, so it is computed here the same way.
static bool beast_apply(Cpu *c, const struct BeastRot *r, float ang) {
    uint64_t o = r->obj, a = r->actor, kp = LD64(o + 0x20);
    if (!isfinite(ang) || fabsf(ang) > 6.3f) return false;
    if (!LD64(o + 0x90) || !in_window(kp)) return false;  // (the game skips it too without +0x90)
    uint32_t k = LD32(kp);
    if (k > 2) return false;
    if (!beast_code_ok()) return false;
    float axis[3] = {cop_f(a + 0x3d0 + 4 * k), cop_f(a + 0x3e0 + 4 * k), cop_f(a + 0x3f0 + 4 * k)};
    for (int i = 0; i < 3; i++)
        if (!isfinite(axis[i])) return false;
    if (!beast_mem) beast_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!beast_mem) return false;
    for (int i = 0; i < 3; i++) cop_stf(o + 0x70 + 4 * i, axis[i]);
    cop_stf(o + 0x80, ang);
    float v[3] = {ang * axis[0], ang * axis[1], ang * axis[2]};
    memcpy((void *)(uintptr_t)beast_mem, v, 12);
    Cpu saved = *c;
    c->x[0] = o, c->x[1] = beast_mem, c->x[2] = cop_f(o + r->tgt) < ang;
    guest_call(c, G(BEAST_A_ROT_APPLY));
    *c = saved;
    return true;
}
static void beast_rot_frame(Cpu *c, uint64_t now, uint32_t here, uint32_t gen, int b) {
    if (!beast_rot_on() || b < 0) {
        beast_rot_n = 0, beast_rot_area = 0;
        return;
    }
    bool fresh = here != beast_rot_area || gen != beast_rot_gen;
    if (fresh || now > beast_rot_scan_ns) {  // (re-found every 5 s: cheap, and the actors may be reloaded)
        struct BeastRot keep[BEAST_ROT_MAX];
        int kn = fresh ? 0 : beast_rot_n;
        memcpy(keep, beast_rot, sizeof keep);
        beast_rot_n = 0, beast_rot_area = here, beast_rot_gen = gen, beast_rot_scan_ns = now + 5000000000ull;
        uint64_t pi = LD64(G(A_PLAYER_INFO)), pa = in_window(pi) ? LD64(pi + PINFO_PLAYER) : 0;
        beast_cur_c = c, beast_cur_fresh = fresh;
        walk_actors(c, pa, beast_rot_want, beast_rot_add);
        for (int i = 0; i < beast_rot_n; i++)  // (keep what we knew about each part)
            for (int k = 0; k < kn; k++)
                if (keep[k].hash == beast_rot[i].hash) {
                    struct BeastRot n = beast_rot[i];
                    beast_rot[i] = keep[k];
                    beast_rot[i].actor = n.actor, beast_rot[i].obj = n.obj, beast_rot[i].unit = n.unit;
                    beast_rot[i].id = n.id, beast_rot[i].vt = n.vt, beast_rot[i].tgt = n.tgt;
                }
    }
    // (the speed at +0x84 is not 0 at rest in a fresh game (0.00698 until the first use), so "turning" is told from the
    // angle itself: it changed, and not to the value we wrote.)
    for (int i = 0; i < beast_rot_n; i++) {
        struct BeastRot *r = &beast_rot[i];
        if (!beast_rot_alive(r)) continue;
        float ang = cop_f(r->obj + 0x80);
        if (!isfinite(ang)) continue;
        bool ours = isfinite(r->wrote) && fabsf(ang - r->wrote) <= 1e-6f;
        bool changed = fabsf(ang - r->last) > 1e-6f && !ours;
        r->last = ang, r->wrote = NAN;
        if (changed) {  // our player turns it
            if (!r->moving) LOG("[coop] beast: part %u turning here (from %.3f): we lead it\n", r->hash, ang);
            r->mine = true, r->moving = true, r->have_remote = false, r->still = 0;
            if (now - r->sent_ns > 200000000ull) beast_rot_send(r, ang, now);
            continue;
        }
        if (r->moving && ++r->still < 20) continue;  // (a turn may pause for a few frames)
        if (r->moving) {
            r->moving = false;
            beast_rot_send(r, ang, now);
            LOG("[coop] beast: part %u stopped at %.3f: sent\n", r->hash, ang);
        } else if (r->mine && now - r->sent_ns > 4000000000ull) {
            beast_rot_send(r, ang, now);
        }
        if (!r->have_remote || r->mine) continue;
        float d = r->remote - ang;
        if (fabsf(d) < 1e-5f) continue;
        float step = cop_f(r->obj + 0x88);  // (the part's own top speed: Ruta 0.00698; Rudania turned ~0.004/frame)
        if (!(step > 1e-4f && step < 0.05f)) step = BEAST_ROT_STEP;
        float to = fabsf(d) <= step ? r->remote : ang + (d > 0 ? step : -step);
        if (!beast_apply(c, r, to)) cop_stf(r->obj + 0x80, to);
        r->last = r->wrote = to;
        if (to == r->remote) LOG("[coop] beast: part %u now at the other player's angle %.3f\n", r->hash, to);
    }
}
static void beast_event(uint16_t type, const uint8_t *data, int len) {
    if (type != COOP_EV_BEAST_ROT || len != (int)sizeof(CoopBeastRot) || !beast_rot_on()) return;
    CoopBeastRot e;
    memcpy(&e, data, sizeof e);
    if (!coop_beast_rot_ok(&e) || e.area != beast_rot_area) return;
    for (int i = 0; i < beast_rot_n; i++) {
        struct BeastRot *r = &beast_rot[i];
        if (r->hash != e.hash || r->moving) continue;  // (our own player turning it right now wins)
        if (!r->have_remote || fabsf(r->remote - e.angle) > 1e-4f)
            LOG("[coop] beast: the other player turned part %u to %.3f\n", r->hash, e.angle);
        r->mine = false, r->have_remote = true, r->remote = e.angle;
    }
}

// ---- the terminal count
static uint64_t beast_count_ns, beast_wrong_since;
static void beast_count_frame(Cpu *c, uint64_t now, int b) {
    if (now < beast_count_ns) return;
    beast_count_ns = now + (uint64_t)BEAST_COUNT_MS * 1000000ull;
    if (b < 0 || !beast_on() || framepace_in_event() || story_event_ptr()) { beast_wrong_since = 0; return; }
    int on = 0;
    char flag[96];
    for (int t = 0; t < 5; t++) {
        snprintf(flag, sizeof flag, "MainFieldDungeon_FldObj_Terminal_A_01_%u", beast_tab[b].term[t]);
        if (gdt_get_bool(flag) == 1) on++;
    }
    char counter[48];
    snprintf(counter, sizeof counter, "Counter_Terminal%s", beast_tab[b].name);
    int32_t cur;
    if (!gdt_get_s32(counter, &cur)) return;
    int32_t want = 5 - on;
    if (cur == want) { beast_wrong_since = 0; return; }
    if (!beast_wrong_since) { beast_wrong_since = now; return; }
    if (now - beast_wrong_since < 2000000000ull) return;
    beast_wrong_since = 0;
    bool ok = gdt_set_s32(c, counter, want);
    LOG("[coop] beast: %d of 5 terminals on (some by the other player): %s %d -> %d%s\n", on, counter, cur, want,
        ok ? "" : " - FAILED");
}

static void beast_frame(Cpu *c) {
    if (!beast_on() || !story_world()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here)) return;  // (a load or an area change just happened: pointers dropped)
    int b = beast_of(cop_g.text);
    if (b < 0) {
        beast_rot_n = 0, beast_rot_area = 0, beast_wrong_since = 0;
        return;
    }
    beast_rot_frame(c, now, here, cop_g.gen, b);
    beast_count_frame(c, now, b);
}
static void beast_not_in_world(void) {
    beast_rot_n = 0, beast_rot_area = 0, beast_wrong_since = 0, beast_rot_scan_ns = 0;
}
static void beast_reset(void) {
    beast_not_in_world();
    beast_mem = 0, beast_count_ns = 0;
}
