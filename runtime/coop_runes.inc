// Part of runtime/coop.c (included there, same translation unit): the other players' runes (1.9.0): Stasis, Cryonis,
// remote bombs, the Magnesis beam.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/runes.inc (Stasis, Cryonis), pvp.inc (pvp_bombs, pvp_bomb_view, the bomb part of
// pvp_areafx_ev) and magbeam.inc. Not ported: stasisfx.inc (the arrow, the chains, frozen enemies), the blast
// hurting our Link (pvp), dev commands. The blast of another player's bomb (the reference's Dm_CoopBoom, never seen working
// there) is below ("the blast of the other player's bomb"): look and sound only, untested.
//
// Stasis: the sharing itself is coop_objects.inc's (an object our Stasis holds is claimed by us at once and sent with
// COOP_OBJ_STASIS; the others fix their copy there until the flag clears and then follow the launch). Here: what our
// Stasis manager *(*(0x7001d6af70)) holds (time left +0x48; entry 0 of its targets at +0x60 starts with an ActorLink),
// and the yellow glow on a copy: our own manager is told to lock it (message 0x3000003 through its transceiver +0x3370 to
// the actor's message id *(actor+0x5f0); 0x3000004 releases), not while our player's own Stasis is in use; the recharge
// this would start (+0x44) is put back. SAVAGEWIND_COOP_STASIS=0: off; _STASISFX=0: no glow; _STASISCD=0: recharge kept.
//
// Cryonis: every block our player makes (every Obj_IceMakerBlock that is no copy of ours) is sent with its matrix once it
// stands still; the other games make a copy with that matrix. The block actors are pooled (an all-zero matrix while
// unused). A copy is not the rune manager's: its own AI breaks it, so the AI is switched off (the skip-AI bit: it stays a
// solid, climbable block) once its rise has played. Whichever block or copy vanishes, its game sends GONE and the others
// break theirs the game's way (0x7000b2e03c(manager *(*(0x7001d67ae8)), message id *, 1)); a copy's end is sent only when
// our player aimed Cryonis just before and is within its reach, else the copy is made again (at most ICE_REMAKES times).
// SAVAGEWIND_COOP_CRYONIS=0: off; _ICECOPY_AI_MS=<ms>.
//
// Remote bombs: actors of their owner's game only, without a HashId. Ours are picked up from Link's hands (*(player actor
// + 0x88)) and followed; where they are is sent with our state (in the hands too: there is no carried prop here) and
// their end as COOP_EV_AREAFX. A bomb moves and breaks things in its owner's game only: the objects it throws, the walls
// it breaks and the enemies it hurts reach the others as such (coop_objects.inc, coop_enemies.inc). The others' bombs are
// shown as Dm_CoopW_RemoteBomb / Dm_CoopW_RemoteBombCube, when the overlay has them (coop_gear.txt); no physics.
// SAVAGEWIND_COOP_AREAFX=0: off.
//
// Magnesis beam: the world effects' native "MagneConnect" ELink effect, aimed from the other Link's Slate to the point
// their state names. The held object itself is coop_objects.inc's. SAVAGEWIND_COOP_MAGBEAM=0: off.
//
// More than two players: all of it, but one Stasis glow at a time. Nothing is created or deleted while an event runs (and
// 1.5 s after), a menu is open or a save loads.
#define A_STASIS_MGR_SLOT 0x7001d6af70ull
#define A_HANDLE_RELEASE 0x7001126464ull  // (out of A_EQUIP_GET)
#define A_MSG_SEND 0x700140409cull        // (transceiver, message id *, u32 message *, 0, 1)
#define A_ICE_MGR_SLOT 0x7001d67ae8ull
#define A_ICE_BREAK 0x7000b2e03cull
#define A_KEY_MTX 0x700160f9e5ull  // "@M" (creation param: Matrix34f, size 0x30, type 7)
#define A_FX_WORLD 0x7001e3f2b0ull
#define A_FX_KEY_MAGNE 0x7001600222ull  // "MagneConnect"
#define A_FX_EMIT 0x7001100bd0ull       // (emitter, key, x8 = the handle out)
#define A_FX_FADE 0x700056d010ull       // (handle)
#define A_FX_SHADER_MGR 0x7001e58720ull
#define ACTOR_MSG_ID 0x5f0
#define STASIS_LOCKED 0x42
#define STASIS_RECHARGE 0x44
#define STASIS_LEFT 0x48
#define STASIS_ENTRY0 0x60
#define STASIS_TX 0x3370
#define STASIS_MSG_LOCK 0x3000003u
#define STASIS_MSG_RELEASE 0x3000004u
#define ICE_MAX 8
#define ICE_NAME "Obj_IceMakerBlock"
#define ICE_KILL_NS 3000000000ull  // a block we asked to break still here after this: deleted by force
#define ICE_REMAKES 5
#define ICE_AI_MS 3000             // (AI off at once: it never rises; 2.5 s and 4 s: full height)
#define ICE_RUNE_NS 3000000000ull  // Cryonis aimed this recently: a copy that vanished was broken by our player
#define ICE_RUNE_CRYONIS 4         // (gdt PlayerEquipItemType)
#define ICE_REACH 60.0f
#define BOMB_RADIUS 4.5f
#define BOMB_LEAD_MAX_S 0.12f      // (extrapolate at most this far ahead of the newest sample)
static bool gdt_get_s32(const char *name, int32_t *out);  // (coop_share.inc)

static int runes_code_ok = -1;
static unsigned runes_said;
static uint64_t runes_hold_until;    // no creation / deletion before this
static uint64_t runes_world_since;
static uint32_t runes_area, runes_loads;
static uint64_t runes_stasis_mem, runes_spawn_mem, runes_beam_mem;  // guest scratch (reset on reboot)
#define RUNES_LOG(...) do { if (runes_said < 800) runes_said++, LOG(__VA_ARGS__); } while (0)

static bool runes_stasis_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_STASIS", &on); }
static bool runes_ice_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_CRYONIS", &on); }
static bool runes_bombs_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_AREAFX", &on); }

static bool runes_code(void) {
    static const struct { uint64_t addr; uint32_t word; } want[] = {
        {A_HANDLE_RELEASE, 0xa9be7bfd},  // stp x29, x30, [sp, #-0x20]!
        {A_MSG_SEND, 0xa9bb7bfd},        // stp x29, x30, [sp, #-0x50]!
        {A_ICE_BREAK, 0xd101c3ff},       // sub sp, sp, #0x70
        {A_FX_EMIT, 0xd100c3ff},         // sub sp, sp, #0x30
        {A_FX_FADE, 0xa9bd7bfd},         // stp x29, x30, [sp, #-0x30]!
    };
    if (runes_code_ok < 0) {
        runes_code_ok = objects_code() && !memcmp((const void *)(uintptr_t)G(A_KEY_MTX), "@M", 3) &&
                        !memcmp((const void *)(uintptr_t)G(A_FX_KEY_MAGNE), "MagneConnect", 13);
        for (size_t i = 0; i < sizeof want / sizeof *want; i++)
            if (LD32(G(want[i].addr)) != want[i].word) runes_code_ok = 0;
        if (!runes_code_ok) LOG("[coop] runes: 1.9.0's code differs: off\n");
    }
    return runes_code_ok > 0;
}
static bool runes_may_spawn(uint64_t now) { return now >= runes_hold_until; }
static bool runes_ready(uint64_t now) {
    return !load_on && runes_world_since && now - runes_world_since > OBJ_SETTLE_NS && runes_code();
}

// ---- Stasis
static uint64_t runes_stasis_shown;  // our copy that our manager locks only to show another player's Stasis: not ours
static uint64_t runes_stasis_req_ns;
static struct { bool armed, watch; float saved; uint64_t lock_ns, until_ns; } runes_cd;
static uint64_t runes_stasis_mgr(void) {
    uint64_t slot = LD64(G(A_STASIS_MGR_SLOT)), mgr = in_window(slot) ? LD64(slot) : 0;
    return in_window(mgr) && in_window(mgr + STASIS_TX + 0x100) ? mgr : 0;
}
static uint64_t runes_link_actor(Cpu *c, uint64_t link) {  // an ActorLink resolved as the game does
    if (!runes_stasis_mem) runes_stasis_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!runes_stasis_mem) return 0;
    memset((void *)(uintptr_t)runes_stasis_mem, 0, 0x20);
    Cpu saved = *c;
    c->x[0] = link, c->x[1] = runes_stasis_mem;
    guest_call(c, G(A_EQUIP_GET));
    *c = saved;
    uint64_t a = LD64(runes_stasis_mem + 8);
    c->x[0] = runes_stasis_mem;
    guest_call(c, G(A_HANDLE_RELEASE));
    *c = saved;
    return in_window(a) && in_window(a + 0x1000) && LD8(a + PROC_STATE) != 3 ? a : 0;
}
static uint64_t runes_stasis_mgr_target(Cpu *c) {  // what our manager holds (0: nothing)
    uint64_t mgr = runes_stasis_on() && runes_code() ? runes_stasis_mgr() : 0;
    if (!mgr) return 0;
    float left = LDF32(mgr + STASIS_LEFT);
    return left > 0 && left <= 100000 ? runes_link_actor(c, mgr + STASIS_ENTRY0) : 0;
}
static uint64_t runes_stasis_target(Cpu *c) {  // what our player's Stasis holds
    uint64_t a = runes_stasis_mgr_target(c);
    return a != runes_stasis_shown ? a : 0;
}
static bool runes_stasis_msg(Cpu *c, uint64_t actor, uint32_t msg) {
    uint64_t mgr = runes_stasis_mgr(), id = in_window(actor) ? LD64(actor + ACTOR_MSG_ID) : 0;
    if (!mgr || !in_window(id) || !runes_stasis_mem) return false;
    ST32(runes_stasis_mem + 0x20, msg);
    Cpu saved = *c;
    c->x[0] = mgr + STASIS_TX, c->x[1] = id, c->x[2] = runes_stasis_mem + 0x20, c->x[3] = 0, c->x[4] = 1;
    guest_call(c, G(A_MSG_SEND));
    *c = saved;
    return true;
}
// (coop_objects.inc) the glow on our copy of what another player's Stasis holds
static void runes_stasis_fx(Cpu *c, uint64_t actor, bool start) {
    static int on = -1, cd = -1;
    uint64_t now = plat_now_ns(), mgr = runes_stasis_mgr();
    if (!obj_sw("SAVAGEWIND_COOP_STASISFX", &on) || !runes_code() || !mgr) return;
    if (!runes_stasis_mem) runes_stasis_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (start) {
        // (a request may not be acknowledged yet; one lock per manager)
        if ((runes_stasis_shown && now - runes_stasis_req_ns < 500000000ull) || runes_stasis_mgr_target(c)) {
            RUNES_LOG("[coop] stasis: no glow on our copy: our own Stasis is in use\n");
            return;
        }
        if (obj_sw("SAVAGEWIND_COOP_STASISCD", &cd)) {
            runes_cd.saved = LDF32(mgr + STASIS_RECHARGE);
            if (!(runes_cd.saved >= 0 && runes_cd.saved < 100000)) runes_cd.saved = 0;
            runes_cd.armed = true, runes_cd.watch = false, runes_cd.lock_ns = now;
        }
        runes_stasis_shown = actor, runes_stasis_req_ns = now;
        if (!runes_stasis_msg(c, actor, STASIS_MSG_LOCK)) runes_stasis_shown = 0, runes_cd.armed = false;
        RUNES_LOG("[coop] stasis: glow on our copy %llx: %s\n", (unsigned long long)actor, runes_stasis_shown ? "asked" : "no manager / id");
        return;
    }
    if (actor != runes_stasis_shown) return;
    runes_stasis_shown = 0;
    bool ok = runes_stasis_msg(c, actor, STASIS_MSG_RELEASE);
    if (runes_cd.armed) runes_cd.armed = false, runes_cd.watch = true, runes_cd.until_ns = now + 3000000000ull;
    RUNES_LOG("[coop] stasis: glow off our copy %llx: %s\n", (unsigned long long)actor, ok ? "asked" : "no manager / id");
}
// After the shown-only lock ends, our manager's release starts OUR rune's recharge: put back as it was before the lock
// (less the frames it would have counted down meanwhile), unless our own Stasis is busy again by then.
static void runes_cd_frame(Cpu *c, uint64_t now) {
    if (!runes_cd.watch) return;
    uint64_t mgr = runes_stasis_mgr();
    if (!mgr || now > runes_cd.until_ns) { runes_cd.watch = false; return; }
    if (LD8(mgr + STASIS_LOCKED)) return;  // (not released yet)
    runes_cd.watch = false;
    if (runes_stasis_target(c)) return;
    float left = runes_cd.saved - (float)((now - runes_cd.lock_ns) / 1e9 * 30.0);
    if (left < 0) left = 0;
    memcpy((void *)(uintptr_t)(mgr + STASIS_RECHARGE), &left, 4);
    RUNES_LOG("[coop] stasis: our rune's recharge put back to %.1f\n", left);
}

// ---- Cryonis
typedef struct {
    uint64_t actor, unit;
    uint32_t unit_id, id;
    float m[12];          // the matrix sent / received
    uint64_t found_ns, stable_ns, kill_ns, placed_ns;
    uint32_t sent_to;     // (ours) the players near when its CREATE went out (0: not sent)
    bool killing;         // we asked the game to break it (another game's GONE): no GONE back
    uint64_t ai_off_ns;   // (copy) when its AI is switched off (0: done / never)
    int remakes;          // (copy) made again after it broke by itself
} RuneIce;
static RuneIce ice_mine[ICE_MAX], ice_copy[ICE_MAX], ice_gone[ICE_MAX];
static int ice_mine_n, ice_copy_n, ice_gone_n;  // (ice_gone: the copies at the last moment without a world, same area)
static uint64_t ice_gone_ns, ice_look_ns, ice_aim_ns, ice_aim_look_ns;
static uint32_t ice_next;
static struct { CoopIce e; uint64_t until_ns, next_ns; int remakes; } ice_wait[ICE_MAX];  // copies to make (a hold, a refusal)
static float ice_cur_me[3];

static bool ice_alive(const RuneIce *b) { return obj_actor_alive(b->actor, b->unit, b->unit_id); }
static void ice_set_actor(RuneIce *b, uint64_t a) {
    b->actor = a, b->unit = LD64(a + PROC_UNIT), b->unit_id = LD32(a + PROC_ID);
}
static RuneIce *ice_find(RuneIce *t, int n, uint32_t id) {
    for (int i = 0; i < n; i++)
        if (t[i].id == id) return &t[i];
    return NULL;
}
static uint32_t ice_new_id(void) { return COOP_ICE_ID | coop_net_id_tag() | (++ice_next & 0x03ffffffu); }
static bool ice_matrix_ok(const float m[12]) {
    CoopIce e;
    memset(&e, 0, sizeof e);
    e.id = COOP_ICE_ID, e.area = 1, e.kind = COOP_ICE_CREATE;
    memcpy(e.m, m, sizeof e.m);
    return coop_ice_ok(&e);
}
// coop.c spawn_now with the full creation matrix ("@M" after "@P")
static uint64_t runes_spawn_mtx(Cpu *c, const char *name, const float mtx[12]) {
    if (!runes_spawn_mem) runes_spawn_mem = (uint64_t)(uintptr_t)hle_alloc(0x400);
    uint64_t m = runes_spawn_mem, params = m + 0x40, key = m + 0x140, vpos = m + 0x160, vname = m + 0x180, vmtx = m + 0x200;
    size_t n = strlen(name);
    if (!m || n > 0x7f) return 0;
    uint64_t cs = LD64(G(A_CREATOR_SLOT)), hs = LD64(G(A_HEAPS_SLOT));
    uint64_t creator = in_window(cs) ? LD64(cs) : 0, hp = in_window(hs) ? LD64(hs) : 0, heap = in_window(hp) ? LD64(hp + 0x28) : 0;
    if (!in_window(creator) || !in_window(heap)) return 0;
    memcpy((void *)(uintptr_t)vname, name, n + 1);
    float pos[3] = {mtx[3], mtx[7], mtx[11]};
    memcpy((void *)(uintptr_t)vpos, pos, 12);
    memcpy((void *)(uintptr_t)vmtx, mtx, 48);
    Cpu saved = *c;
    ST64(params, LD64(G(A_PARAMS_VT_SLOT)) + 0x10);
    ST64(params + 8, 0);
    c->x[0] = params + 0x10;
    guest_call(c, G(A_PARAMS_INIT));
    ST64(key, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(key + 8, G(A_KEY_POS));
    c->x[0] = params + 0x10, c->x[1] = vpos, c->x[2] = key, c->x[3] = 12, c->x[4] = 4;
    guest_call(c, G(A_PARAMS_ADD));
    ST64(key, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(key + 8, G(A_KEY_MTX));
    c->x[0] = params + 0x10, c->x[1] = vmtx, c->x[2] = key, c->x[3] = 0x30, c->x[4] = 7;
    guest_call(c, G(A_PARAMS_ADD));
    c->x[0] = creator, c->x[1] = vname, c->x[2] = heap, c->x[3] = params, c->x[4] = 0, c->x[5] = 0;
    guest_call(c, G(A_CREATE_NOW));
    uint64_t actor = c->x[0];
    *c = saved;
    return in_window(actor) ? actor : 0;
}
// Break a block the game's way (its AI plays the break); deleted by force later if it is still there (ice_frame)
static bool ice_break(Cpu *c, RuneIce *b) {
    uint64_t slot = LD64(G(A_ICE_MGR_SLOT)), mgr = in_window(slot) ? LD64(slot) : 0;
    b->killing = true, b->kill_ns = plat_now_ns() + ICE_KILL_NS, b->ai_off_ns = 0;
    if (!ice_alive(b)) return false;
    uint64_t id = LD64(b->actor + ACTOR_MSG_ID);
    if (LD8(b->actor + ENEMY_FLAGS) & ENEMY_SKIP_AI)  // (a copy's AI on again, to break)
        ST8(b->actor + ENEMY_FLAGS, (uint8_t)(LD8(b->actor + ENEMY_FLAGS) & ~ENEMY_SKIP_AI));
    if (!in_window(mgr) || !in_window(id)) return false;
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = id, c->x[2] = 1;
    guest_call(c, G(A_ICE_BREAK));
    *c = saved;
    return true;
}
static void ice_send(const RuneIce *b, int kind, uint32_t area) {
    CoopIce e;
    memset(&e, 0, sizeof e);
    e.id = b->id, e.area = area, e.kind = (uint8_t)kind;
    memcpy(e.m, b->m, sizeof e.m);
    bool ok = coop_net_send_event(COOP_EV_ICE, &e, sizeof e);
    RUNES_LOG("[coop] cryonis: %s %08x at %.2f %.2f %.2f sent%s\n", kind == COOP_ICE_CREATE ? "block" : "gone", b->id, b->m[3],
              b->m[7], b->m[11], ok ? "" : " - NOT queued");
}
static int ice_want(const char *n) { return !strcmp(n, ICE_NAME) ? 0 : -1; }
static void ice_seen(uint64_t a, const char *name) {
    (void)name;
    float p[3];
    for (int i = 0; i < ice_copy_n; i++)
        if (ice_copy[i].actor == a) return;
    for (int i = 0; i < ice_mine_n; i++)
        if (ice_mine[i].actor == a) return;
    // (a moment without a world that was no load left the copy standing: it must not be taken for a block of ours)
    for (int i = 0; i < ice_gone_n; i++)
        if (ice_gone[i].actor == a && ice_gone[i].unit_id == LD32(a + PROC_ID) &&
            plat_now_ns() - ice_gone_ns < 60000000000ull && ice_copy_n < ICE_MAX) {
            ice_copy[ice_copy_n++] = ice_gone[i];
            ice_gone[i].actor = 0;
            RUNES_LOG("[coop] cryonis: copy %08x still here: kept as a copy\n", ice_copy[ice_copy_n - 1].id);
            return;
        }
    if (ice_mine_n == ICE_MAX) return;
    // (a pooled one without a position yet is at 0,0,0: taken at any distance)
    if (enemy_dist(a, ice_cur_me, p) > 120.0f && fabsf(p[0]) + fabsf(p[1]) + fabsf(p[2]) > 0.01f) return;
    RuneIce *b = &ice_mine[ice_mine_n++];
    memset(b, 0, sizeof *b);
    ice_set_actor(b, a);
    b->id = ice_new_id();
    memcpy(b->m, (const void *)(uintptr_t)(a + ACTOR_MTX), 48);
    b->found_ns = b->stable_ns = plat_now_ns();
    RUNES_LOG("[coop] cryonis: our block actor %llx (%08x) at %.2f %.2f %.2f\n", (unsigned long long)a, b->id, b->m[3], b->m[7], b->m[11]);
}
static void ice_wait_add(const CoopIce *e, int remakes, uint64_t now) {
    int k = 0;
    while (k < ICE_MAX && ice_wait[k].e.id) k++;
    if (k == ICE_MAX) { RUNES_LOG("[coop] cryonis: block %08x: too many copies, ignored\n", e->id); return; }
    ice_wait[k].e = *e, ice_wait[k].until_ns = now + 20000000000ull, ice_wait[k].next_ns = 0, ice_wait[k].remakes = remakes;
}
// The copies to make (now, or once creations are possible again; a refused one is tried again every 2 s)
static void ice_wait_frame(Cpu *c, uint64_t now) {
    for (int i = 0; i < ICE_MAX; i++) {
        if (!ice_wait[i].e.id || now < ice_wait[i].next_ns) continue;
        uint32_t id = ice_wait[i].e.id;
        if (now > ice_wait[i].until_ns) {
            RUNES_LOG("[coop] cryonis: block %08x: no copy in 20 s, given up\n", id);
            ice_wait[i].e.id = 0;
            continue;
        }
        if (ice_copy_n == ICE_MAX || !runes_may_spawn(now)) continue;
        ice_wait[i].next_ns = now + 2000000000ull;
        const float *m = ice_wait[i].e.m;
        uint64_t a = runes_spawn_mtx(c, ICE_NAME, m);
        if (!a) { RUNES_LOG("[coop] cryonis: block %08x: the game refused the copy\n", id); continue; }
        RuneIce *b = &ice_copy[ice_copy_n++];
        memset(b, 0, sizeof *b);
        ice_set_actor(b, a);
        b->id = id, b->found_ns = now, b->remakes = ice_wait[i].remakes;
        memcpy(b->m, m, sizeof b->m);
        static int ms = -1;
        if (ms < 0) {
            const char *e = getenv("SAVAGEWIND_COOP_ICECOPY_AI_MS");
            ms = e && *e ? atoi(e) : ICE_AI_MS;
            if (ms < 0) ms = 0;
        }
        b->ai_off_ns = now + (uint64_t)ms * 1000000ull + 1;
        ice_wait[i].e.id = 0;
        RUNES_LOG("[coop] cryonis: block %08x from player %d: copy %llx at %.2f %.2f %.2f%s\n", id, coop_net_id_origin(id),
                  (unsigned long long)a, m[3], m[7], m[11], b->remakes ? " - made again" : "");
    }
}
// Our player aims Cryonis (ItemCommonReady / Start in any layer, with that rune selected)
static void ice_aim_frame(uint64_t pa, uint64_t now) {
    bool aim = false;
    for (int s = 0; s < COOP_AS_SLOTS && !aim; s++)
        for (int l = 0; l < COOP_AS_LAYERS && !aim; l++) {
            const char *n = as_layer_name(as_layer_rec(pa, s, l));
            aim = strstr(n, "ItemCommonReady") || strstr(n, "ItemCommonStart");
        }
    if (!aim || now < ice_aim_look_ns) return;
    ice_aim_look_ns = now + 250000000ull;  // (the flag's lookup walks the s32 flags)
    int32_t sel = -1;
    if (gdt_get_s32("PlayerEquipItemType", &sel) && sel == ICE_RUNE_CRYONIS) ice_aim_ns = now;
}
static bool ice_near_has(const struct ObjNear *nr, int pid) {
    for (int i = 0; i < nr->n; i++)
        if (nr->pid[i] == pid) return true;
    return pid < 0 && nr->n;
}
static void ice_frame(Cpu *c, uint64_t pinfo, const float me[3], uint64_t now, uint32_t here, const struct ObjNear *nr) {
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    uint32_t near = 0;
    for (int i = 0; i < nr->n; i++) near |= 1u << nr->pid[i];
    if (ice_copy_n && in_window(pa)) ice_aim_frame(pa, now);
    for (int i = 0; i < ice_copy_n; i++) {
        RuneIce *b = &ice_copy[i];
        bool with_maker = ice_near_has(nr, coop_net_id_origin(b->id));
        if (!ice_alive(b)) {
            // (a block made by our code can break by itself while its AI is on: that must not break the original)
            bool young = now - b->found_ns < 2500000000ull || (b->ai_off_ns && now < b->ai_off_ns);
            float bp[3] = {b->m[3], b->m[7], b->m[11]};
            bool ours = ice_aim_ns && now - ice_aim_ns < ICE_RUNE_NS && obj_dist(bp, me) < ICE_REACH;
            if (!b->killing && near && !young && ours) ice_send(b, COOP_ICE_GONE, here);
            RUNES_LOG("[coop] cryonis: copy %08x gone (%s)\n", b->id,
                      b->killing ? "their break" : young ? "broke by itself right after it was made: not sent"
                      : ours ? "broken here" : "broke by itself (no Cryonis of ours): not sent");
            RuneIce old = *b;
            ice_copy[i--] = ice_copy[--ice_copy_n];
            if (!old.killing && !(ours && !young) && with_maker && old.remakes < ICE_REMAKES) {
                CoopIce e;
                memset(&e, 0, sizeof e);
                e.id = old.id, e.area = here, e.kind = COOP_ICE_CREATE;
                memcpy(e.m, old.m, sizeof e.m);
                ice_wait_add(&e, old.remakes + 1, now);
            }
        } else if (b->ai_off_ns && now >= b->ai_off_ns && !b->killing) {  // (its rise played)
            b->ai_off_ns = 0;
            ST8(b->actor + ENEMY_FLAGS, (uint8_t)(LD8(b->actor + ENEMY_FLAGS) | ENEMY_SKIP_AI));
            RUNES_LOG("[coop] cryonis: copy %08x: its AI is off\n", b->id);
        } else if (b->killing && now > b->kill_ns && runes_may_spawn(now)) {
            RUNES_LOG("[coop] cryonis: copy %08x still here after its break: deleted\n", b->id);
            uint64_t a = b->actor;
            ice_copy[i--] = ice_copy[--ice_copy_n];
            despawn_now(c, a);
        } else if (!with_maker && !b->killing) {  // (its maker left: it is not there any more)
            RUNES_LOG("[coop] cryonis: copy %08x: its maker is not with us any more, broken\n", b->id);
            ice_break(c, b);
        }
    }
    for (int i = 0; i < ice_mine_n; i++) {
        RuneIce *b = &ice_mine[i];
        if (!ice_alive(b)) {
            if (b->sent_to && !b->killing && near) ice_send(b, COOP_ICE_GONE, here);
            ice_mine[i--] = ice_mine[--ice_mine_n];
            continue;
        }
        if (b->killing && now > b->kill_ns && runes_may_spawn(now)) {
            RUNES_LOG("[coop] cryonis: our block %08x still here after its break: deleted\n", b->id);
            uint64_t a = b->actor;
            ice_mine[i--] = ice_mine[--ice_mine_n];
            despawn_now(c, a);
            continue;
        }
        const float *am = (const float *)(uintptr_t)(b->actor + ACTOR_MTX);
        // (pooled: the actor exists with an all-zero matrix, gets a position when our player makes a block and goes back
        // to zeros when that block breaks)
        bool zero = fabsf(am[3]) + fabsf(am[7]) + fabsf(am[11]) <= 0.01f;
        if (zero) {
            if (b->placed_ns) {
                if (b->sent_to && !b->killing && near) ice_send(b, COOP_ICE_GONE, here);
                RUNES_LOG("[coop] cryonis: our block %08x broke: its actor waits for the next one\n", b->id);
                b->sent_to = 0, b->placed_ns = 0, b->killing = false, b->id = ice_new_id();
            }
            b->found_ns = b->stable_ns = now;
            continue;
        }
        b->sent_to &= near;  // (a player who was away gets it again; one who still has it ignores it)
        if (!near || b->killing || !(near & ~b->sent_to) || !ice_matrix_ok(am)) continue;
        // Sent once it has stood still for 0.5 s (it rises out of the water), at most 3 s after its position is known
        if (!b->placed_ns) b->placed_ns = now;
        float moved = fabsf(am[3] - b->m[3]) + fabsf(am[7] - b->m[7]) + fabsf(am[11] - b->m[11]);
        if (moved > 0.02f) memcpy(b->m, am, 48), b->stable_ns = now;
        if (now - b->stable_ns < 500000000ull && now - b->placed_ns < 3000000000ull) continue;
        memcpy(b->m, am, 48);
        ice_send(b, COOP_ICE_CREATE, here);
        b->sent_to = near;
    }
    ice_wait_frame(c, now);
    if (near && now >= ice_look_ns) {  // new blocks of ours (a name filter)
        ice_look_ns = now + 300000000ull;
        memcpy(ice_cur_me, me, sizeof ice_cur_me);
        walk_actors(c, pa, ice_want, ice_seen);
    }
}
// (share_frame's event loop, game thread) COOP_EV_ICE
static void ice_ev(Cpu *c, const uint8_t *data, int len) {
    uint64_t now = plat_now_ns();
    if (!runes_ice_on() || len != (int)sizeof(CoopIce)) return;
    CoopIce e;
    memcpy(&e, data, sizeof e);
    if (!coop_ice_ok(&e)) { RUNES_LOG("[coop] cryonis: bad event dropped\n"); return; }
    if (!runes_ready(now) || e.area != runes_area || e.area != local_area()) {
        RUNES_LOG("[coop] cryonis: %08x for another area / while loading: ignored\n", e.id);
        return;
    }
    if (e.kind == COOP_ICE_GONE) {
        for (int i = 0; i < ICE_MAX; i++)
            if (ice_wait[i].e.id == e.id) ice_wait[i].e.id = 0;
        RuneIce *b = ice_find(ice_copy, ice_copy_n, e.id);
        if (!b) b = ice_find(ice_mine, ice_mine_n, e.id);
        if (!b || b->killing) return;
        bool ok = ice_break(c, b);
        RUNES_LOG("[coop] cryonis: gone %08x from the other player: %s\n", e.id, ok ? "breaking" : "no manager / id (deleted in 3 s)");
        return;
    }
    if (ice_find(ice_copy, ice_copy_n, e.id)) return;  // (sent again: we still have it)
    for (int i = 0; i < ICE_MAX; i++)
        if (ice_wait[i].e.id == e.id) return;
    float me[3], at[3] = {e.m[3], e.m[7], e.m[11]};
    if (fabsf(at[0]) + fabsf(at[1]) + fabsf(at[2]) < 0.01f || !player_pos(me)) return;
    if (obj_dist(me, at) > 150.0f) { RUNES_LOG("[coop] cryonis: block %08x: %.0f m away, ignored\n", e.id, obj_dist(me, at)); return; }
    ice_wait_add(&e, 0, now);
}

// ---- remote bombs: ours
#define RUNE_SHOTS 8
static struct RuneShot { uint64_t actor, unit; uint32_t id; float pos[3], vel[3]; uint64_t at_ns; uint8_t kind; } rune_shots[RUNE_SHOTS];
static void bombs_none(void) {
    memset(rune_shots, 0, sizeof rune_shots);
    coop_net_set_bombs((const CoopBomb[1]){{0}}, 0);
}
static void bombs_send_frame(uint64_t pinfo, uint64_t now, const struct ObjNear *nr) {
    uint64_t held = obj_local_held(pinfo);
    if (held && !strncmp((const char *)(uintptr_t)(held + 0x1c), "RemoteBomb", 10)) {
        uint32_t id = LD32(held + PROC_ID);
        int k = -1;
        for (int i = 0; i < RUNE_SHOTS; i++) {
            if (rune_shots[i].actor == held && rune_shots[i].id == id) { k = -2; break; }
            if (!rune_shots[i].actor && k < 0) k = i;
        }
        if (k >= 0) {
            struct RuneShot *s = &rune_shots[k];
            memset(s, 0, sizeof *s);
            s->actor = held, s->unit = LD64(held + PROC_UNIT), s->id = id;
            s->kind = strstr((const char *)(uintptr_t)(held + 0x1c), "Cube") ? COOP_BOMB_CUBE : COOP_BOMB_ROUND;
            RUNES_LOG("[coop] bombs: following our %s\n", (const char *)(uintptr_t)(held + 0x1c));
        }
    }
    CoopBomb out[COOP_BOMBS];
    memset(out, 0, sizeof out);
    for (int i = 0; i < RUNE_SHOTS; i++) {
        struct RuneShot *s = &rune_shots[i];
        if (!s->actor) continue;
        if (obj_actor_alive(s->actor, s->unit, s->id)) {
            const float *m = (const float *)(uintptr_t)(s->actor + ACTOR_MTX);
            float np[3] = {m[3], m[7], m[11]};
            double dt = s->at_ns && now > s->at_ns ? (now - s->at_ns) / 1e9 : 0;
            if (dt > 0.001 && dt < 0.25)
                for (int k = 0; k < 3; k++) {
                    float v = (float)((np[k] - s->pos[k]) / dt);
                    s->vel[k] = v > 99 ? 99 : v < -99 ? -99 : v;
                }
            else if (dt >= 0.25) memset(s->vel, 0, sizeof s->vel);
            s->at_ns = now;
            memcpy(s->pos, np, 12);
            CoopBomb *b = &out[s->kind == COOP_BOMB_CUBE ? 1 : 0];
            if (!b->kind) {
                b->kind = s->kind;
                memcpy(b->pos, s->pos, 12), memcpy(b->vel, s->vel, 12);
                for (int r = 0; r < 3; r++)
                    for (int k = 0; k < 3; k++) b->rot[r * 3 + k] = m[r * 4 + k];
                if (!coop_bomb_ok(b)) memset(b, 0, sizeof *b);
            }
            continue;
        }
        bool near = false;
        for (int k = 0; k < nr->n; k++) near |= obj_dist(s->pos, nr->pos[k]) < 30.0f;
        if (near) {  // (a bomb put away counts as a blast too)
            CoopAreaFx e = {COOP_AREAFX_BOMB, 0, 8, {s->pos[0], s->pos[1], s->pos[2]}, {0, 0, 0}, BOMB_RADIUS};
            bool sent = coop_net_send_event(COOP_EV_AREAFX, &e, sizeof e);
            RUNES_LOG("[coop] bombs: ours blew up at %.1f %.1f %.1f: %s\n", s->pos[0], s->pos[1], s->pos[2], sent ? "sent" : "NOT queued");
        }
        memset(s, 0, sizeof *s);
    }
    coop_net_set_bombs(out, COOP_BOMBS);
}

// ---- remote bombs: the others' (per figure)
static struct BombPup {
    uint64_t actor, unit, retry_ns, hide_until_ns, last_ns;
    uint32_t id;
    uint8_t kind;
    float shown[3];
    bool placed;
} bomb_pup[FIGURES][COOP_BOMBS];
static void bomb_drop(Cpu *c, struct BombPup *b) {
    if (obj_actor_alive(b->actor, b->unit, b->id)) despawn_now(c, b->actor);
    b->actor = 0, b->placed = false;
}
static bool bomb_have(void) {  // (the overlay's model for it)
    static int have = -1;
    if (have < 0) {
        have = in_table(gear_names, gear_count, "Dm_CoopW_RemoteBomb") && in_table(gear_names, gear_count, "Dm_CoopW_RemoteBombCube");
        if (!have) LOG("[coop] bombs: no Dm_CoopW_RemoteBomb / _RemoteBombCube in the overlay: the others' bombs are not shown\n");
    }
    return have;
}
// ---- the blast of the other player's bomb (Dm_CoopBoom, SAVAGEWIND_COOP_BOOM=0: off). Ported from SavageWind-Coop's
// pvp.inc (pvp_boom and the blast loop of pvp_bomb_view) and build_overlay.py's make_boom (coop_overlay.c builds the actor: a
// BarrelBomb with no attack sensor, so it hurts and breaks nothing; the damage rules stay coop_pvp.inc's). Look and sound only:
// when the bomb's end arrives (COOP_EV_AREAFX), the actor is made at the blast and set off by a hit written into its
// received-hit record for its first frames, like the reference. NOT SEEN WORKING (the reference never saw it either): the record
// is written only where its receiver has the vtable an enemy's has (else a barrel's memory would be written blindly); one that
// has not gone off after BOOM_GIVE_UP_NS is deleted. The log says which: "blast ... receiver" lines. Inert without the actor in
// the overlay (coop_gear.txt). Not during an event, a menu or a load (runes_may_spawn).
#define BOOM_MAX 4
#define BOOM_KICK_FRAMES 6
#define BOOM_GIVE_UP_NS 2000000000ull
static struct { uint64_t actor, unit, made_ns; uint32_t id; int kick; } booms[BOOM_MAX];
static bool boom_on(void) {  // (off until seen working: a barrel that does not go off would stand there)
    const char *e = getenv("SAVAGEWIND_COOP_BOOM");
    return e && !strcmp(e, "1");
}
static bool boom_have(void) {
    static int have = -1;
    if (have < 0) have = boom_on() && in_table(gear_names, gear_count, "Dm_CoopBoom");
    return have > 0;
}
// The vtable of an enemy's received-hit record, learnt from a live enemy (0: none known now)
static uint64_t boom_receiver_vt(void) {
    for (int i = 0; i < enemy_count; i++) {
        if (!enemies[i].actor || !enemy_alive(&enemies[i])) continue;
        uint64_t r = LD64(enemies[i].actor + ENEMY_RECEIVER);
        if (in_window(r) && in_window(LD64(r))) return LD64(r);
    }
    return 0;
}
static bool boom_kick(uint64_t a) {
    static unsigned said;
    uint64_t vt = boom_receiver_vt(), r = in_window(a + ENEMY_RECEIVER) ? LD64(a + ENEMY_RECEIVER) : 0;
    bool ok = vt && in_window(r) && in_window(r + 0x100) && LD64(r) == vt;
    if (said < 3) said++, LOG("[coop] bombs: blast %llx receiver %llx: %s\n", (unsigned long long)a, (unsigned long long)r,
                              ok ? "the enemy kind, hit written" : "not the enemy kind (or no enemy to compare with): not written");
    if (!ok) return false;
    ST32(r + 0x44, 100), ST32(r + 0x48, 100), ST32(r + 0x50, 0), ST32(r + 0x54, 15);
    ST32(r + 0x5c, 2), ST32(r + 0x6c, 0), ST32(r + 0x7c, 2), ST32(r + 0x8c, 0x10);
    return true;
}
static void boom_show(Cpu *c, const float pos[3], uint64_t now) {
    static uint64_t last_ns;
    if (!boom_have() || !runes_may_spawn(now) || !boom_receiver_vt() || now - last_ns < 200000000ull) return;
    last_ns = now;
    int k = -1;
    for (int i = 0; i < BOOM_MAX && k < 0; i++)
        if (!booms[i].actor) k = i;
    if (k < 0) {
        k = 0;
        if (obj_actor_alive(booms[0].actor, booms[0].unit, booms[0].id)) despawn_now(c, booms[0].actor);
    }
    float at[3] = {pos[0], pos[1] - 0.3f, pos[2]};  // (the barrel's origin is its foot; the bomb's is its centre)
    uint64_t a = spawn_now(c, "Dm_CoopBoom", at);
    if (!a) { RUNES_LOG("[coop] bombs: the game refused to make the blast\n"); return; }
    booms[k].actor = a, booms[k].unit = LD64(a + PROC_UNIT), booms[k].id = LD32(a + PROC_ID);
    booms[k].made_ns = now, booms[k].kick = BOOM_KICK_FRAMES;
    RUNES_LOG("[coop] bombs: blast shown at %.1f %.1f %.1f (%llx)\n", at[0], at[1], at[2], (unsigned long long)a);
}
static void boom_frame(Cpu *c, uint64_t now) {
    for (int i = 0; i < BOOM_MAX; i++) {
        if (!booms[i].actor) continue;
        if (!obj_actor_alive(booms[i].actor, booms[i].unit, booms[i].id)) {
            RUNES_LOG("[coop] bombs: blast %llx gone by itself after %.2f s\n", (unsigned long long)booms[i].actor, (now - booms[i].made_ns) / 1e9);
            booms[i].actor = 0;
            continue;
        }
        bool dud = false;
        if (booms[i].kick > 0) booms[i].kick--, dud = !boom_kick(booms[i].actor);
        if ((dud || now - booms[i].made_ns > BOOM_GIVE_UP_NS) && runes_may_spawn(now)) {
            RUNES_LOG("[coop] bombs: blast %llx did not go off in %.1f s: deleted\n", (unsigned long long)booms[i].actor, (now - booms[i].made_ns) / 1e9);
            despawn_now(c, booms[i].actor);
            booms[i].actor = 0;
        }
    }
}
static void bombs_view_frame(Cpu *c, const float me[3], uint64_t now) {
    boom_frame(c, now);
    if (!runes_may_spawn(now)) return;
    for (int f = 0; f < FIGURES; f++) {
        CoopBomb rb[COOP_BOMBS];
        double age = 99;
        bool show = false;
        if (fig[f].pid >= 0 && fig[f].o.actor) {
            coop_net_view(fig[f].pid);
            show = coop_net_remote_bombs(rb, &age) && age < 1.0;
            coop_net_view(-1);
        }
        for (int i = 0; i < COOP_BOMBS; i++) {
            struct BombPup *b = &bomb_pup[f][i];
            const CoopBomb *r = &rb[i];
            bool want = show && r->kind != COOP_BOMB_NONE && now >= b->hide_until_ns && obj_dist(r->pos, me) < 150.0f && bomb_have();
            if (b->actor && !obj_actor_alive(b->actor, b->unit, b->id)) b->actor = 0, b->placed = false;
            if (b->actor && (!want || b->kind != r->kind)) bomb_drop(c, b);
            if (!want) continue;
            if (!b->actor) {
                if (now < b->retry_ns) continue;
                b->retry_ns = now + 2000000000ull;
                uint64_t a = spawn_now(c, r->kind == COOP_BOMB_CUBE ? "Dm_CoopW_RemoteBombCube" : "Dm_CoopW_RemoteBomb", r->pos);
                if (!a) continue;
                b->actor = a, b->unit = LD64(a + PROC_UNIT), b->id = LD32(a + PROC_ID), b->kind = r->kind;
                b->placed = false, b->last_ns = 0;
            }
            // Where it is now: the newest sample (20 a second) moved on by its velocity, then followed closely
            float lead = (float)age + 1.0f / 60, target[3], m[12];
            if (lead > BOMB_LEAD_MAX_S) lead = BOMB_LEAD_MAX_S;
            for (int k = 0; k < 3; k++) target[k] = r->pos[k] + r->vel[k] * lead;
            double dt = b->last_ns && now > b->last_ns ? (now - b->last_ns) / 1e9 : 1 / 60.0;
            b->last_ns = now;
            float follow = dt * 30 > 1 ? 1 : (float)(dt * 30);
            if (!b->placed || obj_dist(b->shown, target) > 3.0f) memcpy(b->shown, target, 12), b->placed = true;
            else
                for (int k = 0; k < 3; k++) b->shown[k] += (target[k] - b->shown[k]) * follow;
            for (int row = 0; row < 3; row++) {
                for (int k = 0; k < 3; k++) m[row * 4 + k] = r->rot[row * 3 + k];
                m[row * 4 + 3] = b->shown[row];
            }
            memcpy((void *)(uintptr_t)(b->actor + ACTOR_MTX), m, sizeof m);
            memcpy((void *)(uintptr_t)(b->actor + ACTOR_MTX2), m, sizeof m);
        }
    }
}
// (share_frame's event loop, game thread) COOP_EV_AREAFX: true when it was a bomb's blast (handled here); the other kinds
// (arrows, thrown weapons, enemy shots) are not ours
static bool runes_areafx_ev(Cpu *c, const uint8_t *data, int len, int origin) {
    CoopAreaFx e;
    if (len != (int)sizeof e) return false;
    memcpy(&e, data, sizeof e);
    if (!coop_areafx_ok(&e) || e.kind != COOP_AREAFX_BOMB) return false;
    uint64_t now = plat_now_ns();
    if (!runes_bombs_on() || !runes_ready(now)) return true;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || (origin >= 0 && fig[f].pid != origin)) continue;
        for (int i = 0; i < COOP_BOMBS; i++) {  // (its model goes, whatever the next state packet still says)
            struct BombPup *b = &bomb_pup[f][i];
            if (!b->actor || !b->placed || obj_dist(b->shown, e.pos) >= 4.0f) continue;
            b->hide_until_ns = now + 800000000ull;
            if (runes_may_spawn(now)) bomb_drop(c, b);
        }
    }
    {  // the blast itself, if the overlay has it (boom_show): the bomb's owner is in our area and the blast within 150 m of us
        float me[3];
        bool here = false;
        for (int f = 0; f < FIGURES; f++) here |= fig[f].pid >= 0 && fig[f].o.actor && (origin < 0 || fig[f].pid == origin);
        if (here && player_pos(me) && obj_dist(me, e.pos) < 150.0f) boom_show(c, e.pos, now);
    }
    RUNES_LOG("[coop] bombs: player %d's blew up at %.1f %.1f %.1f\n", origin, e.pos[0], e.pos[1], e.pos[2]);
    return true;
}

// ---- the Magnesis beam
static struct { bool showing; uint64_t retry_ns; } beam[FIGURES];
static uint64_t runes_elink_live(uint64_t handle) {  // (a handle carries a generation from the effect pool)
    uint64_t fx = in_window(handle) ? LD64(handle) : 0;
    return in_window(fx) && in_window(fx + 0x194) && LD32(fx + 0x20) == LD32(handle + 8) ? fx : 0;
}
static bool runes_beam_on(void) { static int on = -1; return obj_sw("SAVAGEWIND_COOP_MAGBEAM", &on); }
static uint64_t beam_handle(int f) {
    if (!runes_beam_mem) runes_beam_mem = (uint64_t)(uintptr_t)hle_alloc(0x10 * FIGURES);
    return runes_beam_mem ? runes_beam_mem + 0x10 * (uint64_t)f : 0;
}
// (net_frame, before coop_net_set_local) where our beam ends: into the state we send
static void runes_publish(CoopState *s) {
    if (!runes_beam_on() || !runes_code() || load_on || !s->area) return;
    uint64_t mgr = LD64(G(A_MAGNE_MGR));
    // +0x331: the connection asked for; +0x318: the held object's AI action, set once the burst reached it
    if (!in_window(mgr) || !in_window(mgr + 0x331) || !LD8(mgr + 0x331) || !LD64(mgr + MAGNE_HOLDER)) return;
    uint64_t fx = runes_elink_live(mgr + 0x48);
    if (!fx) return;
    float len = LDF32(fx + 0x110);
    float tip[3] = {LDF32(fx + 0xcc) + LDF32(fx + 0xc8) * len, LDF32(fx + 0xdc) + LDF32(fx + 0xd8) * len,
                    LDF32(fx + 0xec) + LDF32(fx + 0xe8) * len};
    if (!isfinite(tip[0]) || !isfinite(tip[1]) || !isfinite(tip[2]) ||
        coop_magbeam_dist2(tip, s->pos) > COOP_MAGBEAM_RANGE * COOP_MAGBEAM_RANGE)
        return;
    memcpy(s->magbeam_tip, tip, sizeof tip);
    s->flags |= COOP_FLAG_MAGBEAM;
}
static void beam_stop(Cpu *c, int f) {
    if (!beam[f].showing) return;
    uint64_t h = beam_handle(f);
    if (runes_elink_live(h)) {
        Cpu saved = *c;
        c->x[0] = h;
        guest_call(c, G(A_FX_FADE));
        *c = saved;
    }
    memset((void *)(uintptr_t)h, 0, 16);
    beam[f].showing = false;
}
static uint64_t beam_start(Cpu *c, int f) {
    uint64_t world = LD64(G(A_FX_WORLD)), emitter = in_window(world) ? LD64(world + 0x30) : 0, h = beam_handle(f);
    if (!in_window(emitter) || !h) return 0;
    memset((void *)(uintptr_t)h, 0, 16);
    Cpu saved = *c;
    c->x[0] = emitter, c->x[1] = G(A_FX_KEY_MAGNE);
    c->x[8] = h;  // (indirect return)
    guest_call(c, G(A_FX_EMIT));
    *c = saved;
    return runes_elink_live(h);
}
static bool beam_shader_ready(void) {
    uint64_t mgr = LD64(G(A_FX_SHADER_MGR));
    if (!in_window(mgr) || !in_window(mgr + 0x192e0)) return false;
    // (MagneConnect's shader callback reads a shared up vector, zero in a game that has never used Magnesis: world up,
    // only while it is unset)
    uint64_t up = mgr + 0x192d8;
    if (LDF32(up) == 0.0f && LDF32(up + 4) == 0.0f && LDF32(up + 8) == 0.0f) *(float *)(uintptr_t)(up + 4) = 1.0f;
    return true;
}
static void beam_frame(Cpu *c, uint64_t pinfo, int f, uint64_t now) {
    CoopState rs;
    double age = 99;
    bool on = false;
    if (fig[f].pid >= 0 && fig[f].avatar && owned_alive(&fig[f].o, pinfo)) {
        coop_net_view(fig[f].pid);
        on = coop_net_get_remote(&rs, &age) && age < 0.5 && (rs.flags & COOP_FLAG_MAGBEAM) && rs.area == runes_area;
        coop_net_view(-1);
    }
    float m[12];
    if (on) {  // (from the Slate puppet; the bone, while that is not there yet)
        Pup *sl = &fig[f].gear[COOP_GEAR_SLATE];
        if (rs.gear[COOP_GEAR_SLATE].bone == COOP_BONE_WEAPON_L && owned_alive(&sl->o, pinfo))
            memcpy(m, (const void *)(uintptr_t)(sl->o.actor + ACTOR_MTX), sizeof m);
        else
            on = bone_matrix(c, fig[f].o.actor, "Weapon_L", m);
    }
    float x = 0, y = 0, z = 0, len = 0;
    if (on) {
        x = rs.magbeam_tip[0] - m[3], y = rs.magbeam_tip[1] - m[7], z = rs.magbeam_tip[2] - m[11];
        len = sqrtf(x * x + y * y + z * z);
        on = len > 0.05f && len <= COOP_MAGBEAM_RANGE && beam_shader_ready();
    }
    if (!on) { beam_stop(c, f); return; }
    x /= len, y /= len, z /= len;
    float rx = z, ry = 0, rz = -x;  // (a stable right axis, also with the object overhead)
    if (fabsf(y) > 0.99f) rx = 0, ry = -z, rz = y;
    float rl = sqrtf(rx * rx + ry * ry + rz * rz);
    rx /= rl, ry /= rl, rz /= rl;
    float mtx[12] = {rx, y * rz - z * ry, x, m[3], ry, z * rx - x * rz, y, m[7], rz, x * ry - y * rx, z, m[11]};
    uint64_t fx = beam[f].showing ? runes_elink_live(beam_handle(f)) : 0;
    if (!fx) {
        if (now < beam[f].retry_ns) return;
        fx = beam_start(c, f);
        if (!fx) { beam[f].retry_ns = now + 250000000ull; return; }
        beam[f].showing = true;
        RUNES_LOG("[coop] magnesis: player %d's beam shown (%.1f m)\n", fig[f].pid, len);
    }
    // (a world matrix and the effect's X length channel)
    static const float scale[3] = {1, 1, 1};
    float size[2] = {1, len};
    memcpy((void *)(uintptr_t)(fx + 0xb4), scale, sizeof scale);
    memcpy((void *)(uintptr_t)(fx + 0xc0), mtx, sizeof mtx);
    memcpy((void *)(uintptr_t)(fx + 0x10c), size, sizeof size);
    ST32(fx + 0x180, LD32(fx + 0x180) | 0x408);
    uint64_t custom = LD64(fx + 0x190);  // (its fade: starts hidden, 0 is a steady grab)
    if (in_window(custom) && in_window(custom + 0x18)) *(float *)(uintptr_t)(custom + 0x18) = 0.0f;
}

// ---- frame
// Host state only (the actors and effects are gone, or not to be touched). keep: the same area without a load (a moment
// without a world): copies that are still there afterwards stay copies
static void runes_forget(bool keep) {
    if (ice_mine_n || ice_copy_n) RUNES_LOG("[coop] cryonis: %d block actors, %d copies forgotten\n", ice_mine_n, ice_copy_n);
    if (keep && ice_copy_n) memcpy(ice_gone, ice_copy, sizeof *ice_copy * (size_t)ice_copy_n), ice_gone_n = ice_copy_n, ice_gone_ns = plat_now_ns();
    else if (!keep) ice_gone_n = 0;
    ice_mine_n = ice_copy_n = 0;
    memset(ice_wait, 0, sizeof ice_wait);
    memset(bomb_pup, 0, sizeof bomb_pup), memset(beam, 0, sizeof beam);
    memset(&runes_cd, 0, sizeof runes_cd);
    runes_stasis_shown = 0;
    bombs_none();
}

// (rt_coop_frame: no world: loading, or the title screen)
static void runes_not_in_world(void) {
    if (runes_world_since) runes_forget(true);
    runes_world_since = 0;
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void runes_reset(void) {
    ice_mine_n = ice_copy_n = ice_gone_n = 0;
    memset(ice_wait, 0, sizeof ice_wait), memset(bomb_pup, 0, sizeof bomb_pup), memset(beam, 0, sizeof beam);
    memset(&runes_cd, 0, sizeof runes_cd), memset(rune_shots, 0, sizeof rune_shots), memset(booms, 0, sizeof booms);
    runes_stasis_shown = runes_stasis_mem = runes_spawn_mem = runes_beam_mem = 0;
    runes_world_since = runes_hold_until = ice_look_ns = ice_aim_ns = ice_aim_look_ns = 0;
    runes_area = 0, runes_code_ok = -1, runes_said = 0;
}

// Every frame (game thread, with a world up), after objects_frame
static void runes_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    if (!runes_code()) return;
    uint64_t now = plat_now_ns();
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    if (load_on || load_count != runes_loads) {
        if (runes_world_since) runes_forget(false);
        ice_gone_n = 0;
        runes_loads = load_count, runes_world_since = 0;
        return;
    }
    if (here != runes_area) {
        runes_forget(false);
        runes_area = here, runes_world_since = now;
    }
    if (!runes_world_since) runes_world_since = now;
    // (an event that has run for 20 s holds no longer unless it holds our Link too: some run in the background)
    static uint64_t ev_since;
    if (!framepace_in_event()) {
        ev_since = 0;
    } else {
        if (!ev_since) ev_since = now;
        uint64_t pa = LD64(pinfo + PINFO_PLAYER);
        const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
        if (now - ev_since < 20000000000ull || !strncmp(as, "Demo", 4)) runes_hold_until = now + 1500000000ull;
    }
    if (share_paused()) {
        if (runes_hold_until < now + 200000000ull) runes_hold_until = now + 200000000ull;
        return;  // (the game's clock stands: nothing is placed, sent or judged)
    }
    if (now - runes_world_since < OBJ_SETTLE_NS) return;
    bool overworld = !strcmp(area, "MainField");
    struct ObjNear nr;
    obj_near_players(&nr, here, !strncmp(area, "CDungeon", 8), overworld, me);
    if (runes_ice_on()) ice_frame(c, pinfo, me, now, here, &nr);
    if (runes_bombs_on()) bombs_send_frame(pinfo, now, &nr), bombs_view_frame(c, me, now);
    if (runes_beam_on())
        for (int f = 0; f < FIGURES; f++) beam_frame(c, pinfo, f, now);
    runes_cd_frame(c, now);
}
