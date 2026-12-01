// Part of runtime/coop.c (included there after coop_avatar.inc, same translation unit; uses its avx_event): a player comes and
// goes with the Sheikah Slate's travel effect (the user's idea, 2026-12-01; not in the reference).
//
// The avatar has the player's own effect and sound sets (overlay android-p5-2), so the game's own keys are fired on it:
// "Demo005_1_warp_appear" (the blue threads a traveller forms from, with its sound) when a figure first shows: the player
// joined, came back to our area, or travelled far; "Demo005_0_warp" when it goes (left, or went to another area). A new figure
// waits out of sight until its clothes are there and its player stands still in height (a guest is put beside the host and
// drops onto the ground; at most ENTRY_WAIT_NS); then the effect starts with the body still hidden and the clothes still out of
// sight, and ENTRY_FORM_NS later the player stands there. One that goes (its game said so, or ENTRY_SILENT_S without a word)
// stays ENTRY_GONE_NS for its effect, without its body after ENTRY_GONE_BODY_NS.
// Our own Link gets the arrival effect when it is put beside the host or back beside a player. Nothing plays in the first
// ENTRY_SETTLE_NS after our own load (all of them would "arrive" at once) and nothing farther than ENTRY_NEAR_M.
// Only effects and the figure's own place: no state of the game, nothing on the wire. LARECOMP_COOP_NO_ENTRY=1: off.
#define ENTRY_APPEAR "Demo005_1_warp_appear"
#define ENTRY_VANISH "Demo005_0_warp"
#define ENTRY_PARK_M 60.0f
#define ENTRY_WAIT_NS 6000000000ull
#define ENTRY_STEADY_NS 600000000ull
#define ENTRY_FORM_NS 3000000000ull  // (the threads come down for ~3 s before the body)
#define ENTRY_GONE_NS 800000000ull       // the effect of a leave is ended then, it fades ~1 s more (left alone it went on for ~4 s: the user, 2026-12-01)
#define ENTRY_GONE_BODY_NS 450000000ull  // the body goes this long after it begins
#define ENTRY_SILENT_S 1.2             // nothing heard of a player for this long: it leaves
#define ENTRY_SETTLE_NS 5000000000ull
#define ENTRY_NEAR_M 80.0f
#define ENTRY_JUMP_M 40.0f  // a figure that moves this far between two states has travelled

static struct { uint64_t since_ns, gone_ns, steady_ns, form_ns; bool parked; uint8_t fire; float last[3]; bool have_last; } entry_fig[FIGURES];
static uint64_t entry_gone_h[FIGURES];  // the handle of a leave's effect (guest memory, 0x20 each)
static uint64_t entry_world_ns;  // our world is up since
static bool entry_local;         // our own Link's arrival effect is due

static bool entry_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_NO_ENTRY") == NULL;
    return on;
}
static bool entry_settled(uint64_t now) { return entry_world_ns && now - entry_world_ns > ENTRY_SETTLE_NS; }
static bool entry_near(const float p[3], const float me[3]) {
    float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
    return dx * dx + dy * dy + dz * dz < ENTRY_NEAR_M * ENTRY_NEAR_M;
}
static void entry_forget(int f) { memset(&entry_fig[f], 0, sizeof entry_fig[f]); }
static void entry_reset(void) {
    memset(entry_fig, 0, sizeof entry_fig);
    entry_world_ns = 0, entry_local = false;
}
static void entry_not_in_world(void) {
    entry_reset();
    for (int f = 0; f < FIGURES; f++)
        if (entry_gone_h[f]) memset((void *)(uintptr_t)entry_gone_h[f], 0, 0x20);
}
static void entry_body(Cpu *c, uint64_t actor, bool visible) {  // (every hideable material group of Link's model)
    uint64_t model = in_window(actor) ? LD64(actor + ACTOR_MODEL) : 0;
    if (!in_window(model)) return;
    Cpu saved = *c;
    c->x[0] = LD64(G(A_MATERIAL_GROUPS_ARG)), c->x[1] = model, c->x[2] = 0, c->x[3] = visible;
    guest_call(c, G(A_MATERIAL_GROUPS));
    *c = saved;
}
static void entry_mine(void) { entry_local = true; }  // (coop_looks.inc: our Link was put beside another player)

static void entry_fire(Cpu *c, uint64_t actor, const char *key, const char *who, int pid, uint64_t handle) {
    bool ok = avx_event(c, actor, key, handle ? 1 : 2);
    if (handle) memset((void *)(uintptr_t)handle, 0, 0x20), ok |= avx_event_h(c, actor, key, 0, handle);
    static unsigned said;
    if (said++ < 40) LOG("[coop] entry: %s %d %s%s\n", who, pid, !strcmp(key, ENTRY_APPEAR) ? "arrives" : "leaves", ok ? "" : " (no effect set)");
}

// Once a frame, before the figures
static void entry_frame(Cpu *c, uint64_t pa) {
    uint64_t now = plat_now_ns();
    if (!entry_world_ns) entry_world_ns = now;
    if (entry_local && in_window(pa) && !load_on) {
        entry_local = false;
        if (entry_on()) entry_fire(c, pa, ENTRY_APPEAR, "our Link, player", coop_net_my_id(), 0);
    }
}
// Figure f's actor was just made
static void entry_new(int f, const float pos[3], const float me[3]) {
    uint64_t now = plat_now_ns();
    entry_forget(f);
    if (!entry_on() || !fig[f].avatar || !entry_settled(now) || !entry_near(pos, me)) return;
    entry_fig[f].since_ns = now, entry_fig[f].parked = true;
}
// Every frame for a figure that is here: vp is where it will be drawn (lowered while it waits for its clothes)
static void entry_place(int f, const CoopState *r, float vp[3], uint64_t pinfo, const float me[3]) {
    if (!entry_on()) return;
    uint64_t now = plat_now_ns();
    if (entry_fig[f].gone_ns) entry_fig[f].gone_ns = 0, entry_fig[f].form_ns = now > ENTRY_FORM_NS ? now - ENTRY_FORM_NS : 1;  // (it is back: shown again)
    if (entry_fig[f].parked) {
        if (!entry_fig[f].have_last || fabsf(r->pos[1] - entry_fig[f].last[1]) > 0.02f) entry_fig[f].steady_ns = now;
        bool ready = now - entry_fig[f].since_ns > 300000000ull && now - entry_fig[f].steady_ns > ENTRY_STEADY_NS;
        for (int i = 0; i < COOP_ARMOR_SLOTS && ready; i++) ready = owned_alive(&fig[f].pup[i].o, pinfo) && fig[f].pup[i].frames >= 3;
        if (ready || now - entry_fig[f].since_ns > ENTRY_WAIT_NS) entry_fig[f].parked = false, entry_fig[f].fire = 1, entry_fig[f].form_ns = now;
    }
    if (entry_fig[f].have_last && !entry_fig[f].parked && entry_settled(now) && entry_near(r->pos, me)) {
        float dx = r->pos[0] - entry_fig[f].last[0], dy = r->pos[1] - entry_fig[f].last[1], dz = r->pos[2] - entry_fig[f].last[2];
        if (dx * dx + dy * dy + dz * dz > ENTRY_JUMP_M * ENTRY_JUMP_M) entry_fig[f].fire = 3;
    }
    memcpy(entry_fig[f].last, r->pos, 12), entry_fig[f].have_last = true;
    if (entry_fig[f].parked) vp[1] -= ENTRY_PARK_M;
}
static void entry_lower(uint64_t a) {
    ((float *)(uintptr_t)(a + ACTOR_MTX))[7] -= ENTRY_PARK_M;
    ((float *)(uintptr_t)(a + ACTOR_MTX2))[7] -= ENTRY_PARK_M;
}
// After the figure, its clothes and gear were placed and animated
static void entry_effect(Cpu *c, int f, uint64_t pinfo) {
    if (!fig[f].o.actor) return;
    if (entry_fig[f].fire && !--entry_fig[f].fire) entry_fire(c, fig[f].o.actor, ENTRY_APPEAR, "player", fig[f].pid, 0);
    if (!entry_fig[f].form_ns) return;
    bool forming = plat_now_ns() - entry_fig[f].form_ns < ENTRY_FORM_NS;
    entry_body(c, fig[f].o.actor, !forming);
    if (!forming) {
        entry_fig[f].form_ns = 0;
        outfit_apply(c, f);  // (what the clothes cover is hidden again)
        return;
    }
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
        if (owned_alive(&fig[f].pup[i].o, pinfo)) entry_lower(fig[f].pup[i].o.actor);
    for (int k = 0; k < COOP_GEAR_COUNT; k++)
        if (owned_alive(&fig[f].gear[k].o, pinfo)) entry_lower(fig[f].gear[k].o.actor);
}
static void entry_sink(uint64_t a, float ground) {  // (nobody places it any more: to one depth, once)
    ((float *)(uintptr_t)(a + ACTOR_MTX))[7] = ground - ENTRY_PARK_M;
    ((float *)(uintptr_t)(a + ACTOR_MTX2))[7] = ground - ENTRY_PARK_M;
}
// Figure f's player is not here any more: true while the figure stays for its effect
static bool entry_leaving(Cpu *c, int f, uint64_t pinfo, const float me[3]) {
    uint64_t now = plat_now_ns();
    if (!entry_on() || !fig[f].avatar || load_on || revive_holding() || framepace_in_event() || !owned_alive(&fig[f].o, pinfo)) return false;
    if (!entry_fig[f].gone_ns) {
        if (entry_fig[f].parked || !entry_settled(now) || !entry_near(fig[f].pos, me)) return false;
        entry_fig[f].gone_ns = now;
        if (!entry_gone_h[f]) entry_gone_h[f] = (uint64_t)(uintptr_t)hle_alloc(0x20);
        entry_fire(c, fig[f].o.actor, ENTRY_VANISH, "player", fig[f].pid, entry_gone_h[f]);
    }
    if (now - entry_fig[f].gone_ns > ENTRY_GONE_BODY_NS) {
        entry_body(c, fig[f].o.actor, false);
        for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
            if (owned_alive(&fig[f].pup[i].o, pinfo)) entry_sink(fig[f].pup[i].o.actor, fig[f].pos[1]);
        for (int k = 0; k < COOP_GEAR_COUNT; k++)
            if (owned_alive(&fig[f].gear[k].o, pinfo)) entry_sink(fig[f].gear[k].o.actor, fig[f].pos[1]);
    }
    if (now - entry_fig[f].gone_ns < ENTRY_GONE_NS) return true;
    avx_kill(c, entry_gone_h[f]);
    return false;
}
