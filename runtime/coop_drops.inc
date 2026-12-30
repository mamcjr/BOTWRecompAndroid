// Part of runtime/coop.c (included there, same translation unit): dropped and thrown items shared between the players.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/drops.inc. SAVAGEWIND_COOP_DROPS=0 turns it off (the reference's name).
//
// Ported: dropped items (pouch menu "drop", put down from the hands, thrown weapons) shown to the other players as a copy,
// the pick-up race rule (the host keeps the item, the guest gives its one back), the copy moved to where the original came
// to rest, and the rule drops_owns_gain() the pouch diff of coop_share.inc needs. A thrown weapon hitting another player
// (drops_throw_hit / drops_throw_ev) is coop_pvp.inc's (AREAFX kind 3). Not ported: the dev commands.
//
// Game facts (the reference's, live 2026-11-11): an item dropped from the pouch menu is a NEW actor of the item's own
// name (no map HashId) created about 2 m from Link while the menu is still open; the pouch loses it when the menu closes.
// A thrown weapon is the SAME actor Link held. Picking up a lying weapon with empty hands keeps that actor (it goes back
// on his hand bone), otherwise it is deleted. Actor proc ids (+0x60) count up with every creation. A weapon actor's
// durability is the s32 at +0xd4c.
// How it works:
//  - Our pouch is read 4 times a second; an item whose count went down opens a "pending drop" for 3 s. It looks for the
//    actor: same name, no HashId, near our Link, off his bones, newer than the proc ids seen 90 s ago (or the weapon /
//    shield / bow he held). Nothing found (eaten, sold, broken, cooked): no drop. Enemy loot is each game's own: it never
//    decreases our pouch, so it is never a drop; and a pick-up of a shared drop is not an acquisition (drops_owns_gain).
//  - Our held melee weapon flying away from Link (> 1.2 m, > 4 m/s) is followed (thrown) until the pouch confirms it. Not the
//    Master Sword (drop_stays_in_hand). The others see it fly (coop_thrown.inc); it is sent as a drop once that flight is over.
//  - A drop is sent (COOP_EV_DROP) as soon as it is off Link (flag MOVING while it falls) and again when it comes to rest
//    elsewhere (UPDATE); every other player in the same area within DROP_SHARE_M makes a copy with the game's own actor
//    creation (spawn_now).
//  - Picked up = the actor is gone or on Link's bones AND the pouch has more of that name: COOP_EV_DROP_GONE, every other
//    game deletes its copy. The original vanishing by itself deletes the copy; a copy vanishing by itself is forgotten.
//  - Two players picking up within the network delay: the HOST keeps it, the guest gives its one back (the game's own
//    "remove one item": 0x7000d93320 / 0x7000be22a0, run with guest_call).
// Nothing is created or deleted while an event runs, a menu is open or a load goes on (drops_hold): events that arrive
// meanwhile wait in a small queue. A save load or an area change drops every tracked item and the pouch baseline (a load
// changes the whole pouch: it must never read as drops). coop_reset drops everything without touching guest memory.
// Switches (=0 turns off): SAVAGEWIND_COOP_DROPS, _MENUDROP (items dropped while the menu is open), _DROPEARLY (send before
// they rest), _DROPRACE.
//
// Integration (see the report): drops_frame(c) once per frame in net_frame after share_frame; drops_event(...) from
// share_frame's event loop for COOP_EV_DROP / COOP_EV_DROP_GONE; drops_owns_gain() in share's two pouch-gain tests;
// drops_not_in_world() / drops_reset().
#define A_POUCH_REMOVE1 0x7000d93320ull          // (pouch mgr, SafeString *): one of the first non-equipped entry
#define A_POUCH_REMOVE_EQUIPPED 0x7000be22a0ull  // (SafeString *): the equipped entry of the name + equipment refresh
#define DROP_FIX_M 0.6f        // a copy farther than this from the original's resting spot is moved there
#define DROP_UPDATES_MAX 6     // position updates per item
#define DROP_MAX 32
#define DROP_NEAR_M 4.0f       // a dropped item lies this close to our Link (menu drop: 1.7-1.9 m seen)
#define DROP_SHARE_M 60.0f     // shared with a player this close (same area)
#define DROP_PENDING_NS 3000000000ull
#define DROP_WM_AGO 90         // s: a dropped item's actor is newer than the ids seen this long ago
#define DROP_REST_NS 400000000ull
#define DROP_LIFE_OFS 0xd4c    // weapon actor: durability (s32)
#define DROP_HOLD_NS 180000000000ull
#define DROP_HELD_NS 30000000000ull
#define DROP_RACE_NS 3000000000ull
#define DROP_GEAR_NEAR_M 0.6f  // an item this close to one of Link's bones is carried (the reference's GEAR_NEAR_M)
#define DROP_QUEUE 8

struct Drop {
    uint32_t id, pid;
    int32_t life;              // weapons: durability seen last
    int32_t life_want;         // a copy: the original's durability, written for its first frames (-1: none)
    CoopBonus bonus_want;      // ... and its bonus (kind 0: none; coop_bonus.inc)
    unsigned life_frames;
    uint64_t actor, unit;
    bool ours, confirmed, sent, flying, resting, held_last;
    bool menu;                 // ours, found while the pouch menu is open (the pouch confirms it on menu close)
    bool kill_later;           // picked up in the other game while our menu was open: deleted once it closes
    uint64_t kill_ns;
    bool sent_moving;          // sent before it came to rest: one update follows when it rests
    int updates;
    float sent_pos[3];
    int32_t base;              // our pouch count of the name before a pick-up could happen
    uint32_t area;
    float pos[3];
    uint64_t made_ns, moved_ns, gone_ns, frame_ns;
    char name[COOP_DROP_NAME];
};
static struct Drop drops[DROP_MAX];
static int drop_n;
static uint32_t drop_counter;
static Cpu *drops_c;  // for the scans' callbacks (walk_actors passes none)

// A pending drop: an item left our pouch, its actor is looked for. watch: the item seen in Link's hands, checked every
// frame (no actor walk) so a put-down / thrown held item is shared the moment it leaves them.
static struct {
    char name[COOP_DROP_NAME]; int n; uint32_t ref; uint64_t until_ns, first_ns; int logged, said_wait; bool relook;
    uint64_t watch, watch_unit; uint32_t watch_id;
} drop_pending[8];
static int drop_pending_n;
// our recent pick-ups of shared drops (id: the drop's id when we told the other games, 0 = not told / race settled)
static struct { char name[COOP_DROP_NAME]; uint64_t at_ns; uint32_t id; } drop_picked[4];
static struct { uint32_t id; char name[COOP_DROP_NAME]; int32_t base; uint64_t until_ns; bool give; } drop_race[4];
static int drop_race_n;
// events that came while nothing may be created or deleted (an event, a menu): replayed in order once it is over
static struct { uint16_t type; int len; uint8_t data[COOP_EVENT_DATA]; } drop_q[DROP_QUEUE];
static int drop_q_n;
static struct PouchCount drop_pouch[POUCH_MAX];
static int drop_pouch_n = -1;
static uint32_t drop_wm[128];  // max proc id, one sample a second (ring)
static unsigned drop_wm_i;
static uint64_t drop_spawn_fail_ns;  // the game refused a creation: none until then
static struct { uint64_t actor, at_ns; } drop_held_was[8];
static struct { bool was; uint32_t ref; int found, opened; } drop_menu_w;

static bool drop_sw(const char *env, int *cache) {  // (on unless =0, read once)
    if (*cache < 0) *cache = !(getenv(env) && !strcmp(getenv(env), "0"));
    return *cache;
}
static bool drops_on(void) { static int on = -1; return drop_sw("SAVAGEWIND_COOP_DROPS", &on); }
static bool drop_menu_on(void) { static int on = -1; return drop_sw("SAVAGEWIND_COOP_MENUDROP", &on); }
static bool drop_early_on(void) { static int on = -1; return drop_sw("SAVAGEWIND_COOP_DROPEARLY", &on); }
static bool drop_race_on(void) { static int on = -1; return drop_sw("SAVAGEWIND_COOP_DROPRACE", &on); }

// No creation / deletion of actors now: a load, an event, a menu, or the world has not settled
static bool drops_hold(void) { return load_on || !share_in_world() || framepace_in_event() || share_paused(); }

static uint64_t drop_pinfo(void) {
    uint64_t p = LD64(G(A_PLAYER_INFO));
    return in_window(p) ? p : 0;
}
static float drop_f32(uint64_t a) {
    float v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static void drop_read_pos(uint64_t a, float p[3]) {
    p[0] = drop_f32(a + ACTOR_MTX + 0x0c), p[1] = drop_f32(a + ACTOR_MTX + 0x1c), p[2] = drop_f32(a + ACTOR_MTX + 0x2c);
}
static bool drop_alive(const struct Drop *d) {
    return in_window(d->actor) && in_window(d->unit) && LD32(d->unit + UNIT_ID) == d->pid &&
           LD64(d->unit + UNIT_ACTOR) == d->actor && LD8(d->actor + PROC_STATE) != 3;
}
static bool drop_actor_alive(uint64_t a, uint64_t unit, uint32_t id) {
    return in_window(a) && in_window(unit) && LD32(unit + UNIT_ID) == id && LD64(unit + UNIT_ACTOR) == a &&
           LD8(a + PROC_STATE) != 3;
}
static int32_t drop_pouch_count(const char *name) {
    for (int i = 0; i < drop_pouch_n; i++)
        if (!strcmp(drop_pouch[i].name, name)) return drop_pouch[i].count;
    return 0;
}
static bool drop_name_ok(const char *n) {
    if (!strncmp(n, "Weapon_", 7)) return true;
    if (!strncmp(n, "Item_", 5)) return strncmp(n, "Item_Cook_", 10) != 0;  // (meals can't be dropped)
    if (!strncmp(n, "Obj_", 4)) return strncmp(n, "Obj_Arrow", 9) && strncmp(n, "Obj_DRStone", 11);  // (shot arrows)
    // materials whose actor name is not Item_*: insects / frogs / lizards, Courser Bee Honey
    if (!strncmp(n, "Animal_Insect_", 14) || !strcmp(n, "BeeHome")) return true;
    return false;
}

// The newest proc id now (every live process: native reads only)
static void drop_idmax_fn(uint64_t a, uint64_t u, const char *nm, void *ctx) {
    (void)a, (void)nm;
    uint32_t id = LD32(u + UNIT_ID);
    if (id > *(uint32_t *)ctx) *(uint32_t *)ctx = id;
}
static uint32_t drop_proc_id_max(void) {
    uint64_t pi = drop_pinfo(), pa = pi ? LD64(pi + PINFO_PLAYER) : 0;
    uint32_t mx = 0;
    proj_ring(pa, drop_idmax_fn, &mx);
    return mx;
}

static void drop_me(float me[3]) {
    uint64_t pi = drop_pinfo();
    if (pi) memcpy(me, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    else memset(me, 0, 12);
}
static float drop_bone_dist(const float p[3]) {
    float m[12] = {1, 0, 0, p[0], 0, 1, 0, p[1], 0, 0, 1, p[2]}, d;
    nearest_bone(m, &d);
    return d;
}
static bool drop_in_hands(uint64_t a) {  // (carried overhead: the player's "grabbed actor" slot)
    uint64_t pi = drop_pinfo(), pa = pi ? LD64(pi + PINFO_PLAYER) : 0;
    return in_window(pa) && LD64(pa + 0x88) == a;
}
static struct Drop *drop_by_actor(uint64_t a) {
    for (int i = 0; i < drop_n; i++)
        if (drops[i].actor == a) return &drops[i];
    return NULL;
}
static struct Drop *drop_by_id(uint32_t id) {
    for (int i = 0; i < drop_n; i++)
        if (drops[i].id == id) return &drops[i];
    return NULL;
}
static struct Drop *drop_new(uint64_t a, const char *name, bool ours, uint64_t now) {
    if (drop_n == DROP_MAX) {  // full: forget the oldest
        int o = 0;
        for (int i = 1; i < drop_n; i++) if (drops[i].made_ns < drops[o].made_ns) o = i;
        drops[o] = drops[--drop_n];
    }
    struct Drop *d = &drops[drop_n++];
    memset(d, 0, sizeof *d);
    d->actor = a, d->unit = LD64(a + PROC_UNIT), d->pid = LD32(a + PROC_ID);
    d->ours = ours, d->made_ns = d->moved_ns = d->frame_ns = now;
    snprintf(d->name, sizeof d->name, "%s", name);
    d->area = local_area();
    drop_read_pos(a, d->pos);
    d->base = drop_pouch_count(name);
    d->life_want = -1;
    if (ours) d->id = COOP_DROP_ID | coop_net_id_tag() | (++drop_counter & 0x03ffffffu);
    return d;
}
static void drop_forget(struct Drop *d) { *d = drops[--drop_n]; }

// The nearest other player in our area (fresh, in the world): its distance to p, -1 if none. Every player counts: the
// event goes to all of them and each one checks its own distance.
static float drop_nearest_player(const float p[3]) {
    uint32_t players = coop_net_players(3.0), area = local_area();
    float best = -1;
    for (int pid = 0; pid < 32; pid++) {
        if (!(players >> pid & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&rs, &age) && age < 3.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == area;
        coop_net_view(-1);
        if (!ok) continue;
        float d = proj_dist3(p, rs.pos);
        if (best < 0 || d < best) best = d;
    }
    return best;
}
static void drop_gone_send(const struct Drop *d, int reason) {
    CoopDropGone g = {d->id, (uint8_t)reason, {0, 0, 0}};
    bool ok = coop_net_send_event(COOP_EV_DROP_GONE, &g, sizeof g);
    LOG("[coop] drops: %s %s (id %08x) %s here: told the other games%s\n", d->ours ? "our" : "the shared", d->name, d->id,
        reason == COOP_DROP_PICKED ? "picked up" : "vanished", ok ? "" : " (NOT sent: no peer or queue full)");
}

// -- pending drops: find the actor of an item that left our pouch
static int drop_find_k;
static float drop_find_me[3];
static uint64_t drop_find_best;
static uint32_t drop_find_best_id;
static bool drop_find_waiting;
static bool drop_find_want(const char *name) {
    for (int k = 0; k < drop_pending_n; k++)
        if (!strcmp(drop_pending[k].name, name)) return true;
    return false;
}
static int drop_find_want_cb(const char *name) { return drop_find_want(name) ? 0 : -1; }
// The gear Link held stays known for DROP_HELD_NS: an equipped sword dropped from the menu (lying 1.5 m away) drops out of
// held[] before the pouch confirms the drop at menu close, and would then be refused as an "older" actor.
static void drop_held_note(uint64_t now) {
    for (int k = 0; k < COOP_GEAR_COUNT; k++) {
        uint64_t a = held[k].actor;
        if (!a || !held[k].name[0]) continue;
        int j = 0, old = 0;
        while (j < 8 && drop_held_was[j].actor != a) {
            if (drop_held_was[j].at_ns < drop_held_was[old].at_ns) old = j;
            j++;
        }
        if (j == 8) j = old;
        drop_held_was[j].actor = a, drop_held_was[j].at_ns = now;
    }
}
static bool drop_was_held(uint64_t a) {
    for (int k = 0; k < COOP_GEAR_COUNT; k++)
        if (held[k].actor == a) return true;
    uint64_t now = plat_now_ns();
    for (int j = 0; j < 8; j++)
        if (a && drop_held_was[j].actor == a && now - drop_held_was[j].at_ns < DROP_HELD_NS) return true;
    return false;
}
static void drop_find_seen(uint64_t a, const char *name) {
    int k = drop_find_k;
    if (strcmp(name, drop_pending[k].name) || drop_by_actor(a)) return;
    float p[3], dx, dz;
    drop_read_pos(a, p);
    dx = p[0] - drop_find_me[0], dz = p[2] - drop_find_me[2];
    uint32_t id = LD32(a + PROC_ID);
    float bd = drop_bone_dist(p);
    const char *why = NULL;
    bool was_held = drop_was_held(a);
    float near_m = was_held ? 20.0f : DROP_NEAR_M;  // (the weapon Link held may have been thrown: up to ~15 m away)
    bool fresh = id > drop_pending[k].ref || was_held;
    bool parked = fabsf(p[0]) < 3.0f && fabsf(p[1]) < 5.0f && fabsf(p[2]) < 3.0f &&
                  drop_find_me[0] * drop_find_me[0] + drop_find_me[2] * drop_find_me[2] > 100.0f * 100.0f;
    if (parked && fresh) why = "waiting at the world origin (menu still open?)", drop_find_waiting = true;
    else if (dx * dx + dz * dz > near_m * near_m || fabsf(p[1] - drop_find_me[1]) > (was_held ? 10.0f : 3.0f))
        why = "too far from us";
    else if (!fresh) why = "older";  // (not what we just dropped)
    else if (bd < 0.45f) {  // (still on Link: equipped / held in the hands)
        why = "on our Link";
        // (equipped gear: a same-named copy sold / broken while this one stays equipped must not hold the search open)
        if (!was_held || plat_now_ns() - drop_pending[k].first_ns < 20000000000ull) drop_find_waiting = true;
    } else if (drop_in_hands(a)) why = "carried", drop_find_waiting = true;
    else if (actor_hash(drops_c, a)) why = "placed on the map";
    if (drop_pending[k].logged < 12 && (!why || strcmp(why, "too far from us") || id > drop_pending[k].ref)) {
        drop_pending[k].logged++;
        LOG("[coop] drops: candidate %s %llx pid %u at %.1f %.1f %.1f (%.1f m from us, %.2f m from a bone): %s\n", name,
            (unsigned long long)a, id, p[0], p[1], p[2], sqrtf(dx * dx + dz * dz), bd, why ? why : "ok");
    }
    // a new item in Link's hands: watched every frame from now on (drops_watch_frame)
    if (why && fresh && (!strcmp(why, "carried") || (!strcmp(why, "on our Link") && !was_held)) &&
        drop_pending[k].watch != a) {
        drop_pending[k].watch = a, drop_pending[k].watch_unit = LD64(a + PROC_UNIT), drop_pending[k].watch_id = id;
        LOG("[coop] drops: %s (pid %u) is in our Link's hands: watching it to share it the moment it leaves them\n", name, id);
    }
    if (why) return;
    if (!drop_find_best || id > drop_find_best_id) drop_find_best = a, drop_find_best_id = id;
}
static void drops_pending_frame(Cpu *c, uint64_t now) {
    uint64_t pi = drop_pinfo(), pa = pi ? LD64(pi + PINFO_PLAYER) : 0;
    for (int k = 0; k < drop_pending_n; k++) {  // a thrown weapon followed already: the pouch confirms it
        for (int i = 0; i < drop_n && drop_pending[k].n > 0; i++) {
            struct Drop *d = &drops[i];
            if (d->ours && !d->confirmed && !strcmp(d->name, drop_pending[k].name)) {
                d->confirmed = true, drop_pending[k].n--;
                LOG("[coop] drops: our thrown %s (id %08x) left the pouch\n", d->name, d->id);
            }
        }
    }
    for (int k = 0; k < drop_pending_n; k++) {
        drop_find_k = k;
        drop_me(drop_find_me);
        while (drop_pending[k].n > 0) {
            drop_find_best = 0, drop_find_best_id = 0, drop_find_waiting = false;
            walk_actors(c, pa, drop_find_want_cb, drop_find_seen);
            if (!drop_find_best) {
                // still in the menu or in Link's hands: wait for it, up to DROP_HOLD_NS
                if (drop_find_waiting && now - drop_pending[k].first_ns < DROP_HOLD_NS &&
                    drop_pending[k].until_ns < now + DROP_PENDING_NS) {
                    if (!drop_pending[k].said_wait++)
                        LOG("[coop] drops: %s is not on the ground yet (menu open / in Link's hands): still waiting\n",
                            drop_pending[k].name);
                    drop_pending[k].until_ns = now + DROP_PENDING_NS;
                }
                break;
            }
            struct Drop *d = drop_new(drop_find_best, drop_pending[k].name, true, now);
            d->confirmed = true;
            drop_pending[k].n--;
            LOG("[coop] drops: we dropped %s (actor %llx, proc id %u > %u, id %08x) at %.1f %.1f %.1f\n", d->name,
                (unsigned long long)d->actor, d->pid, drop_pending[k].ref, d->id, d->pos[0], d->pos[1], d->pos[2]);
        }
        if (drop_pending[k].n <= 0 || now > drop_pending[k].until_ns) {
            if (drop_pending[k].n > 0 && drop_pending[k].relook)  // (not a pouch decrease: nothing lost)
                LOG("[coop] drops: our %s that left Link's hands is not on the ground near us (put away / broke?): "
                    "nothing to share\n", drop_pending[k].name);
            else if (drop_pending[k].n > 0)
                LOG("[coop] drops: %s x%d left the pouch with no item on the ground near us (eaten / sold / broken?)\n",
                    drop_pending[k].name, drop_pending[k].n);
            drop_pending[k--] = drop_pending[--drop_pending_n];
        }
    }
}

// The items seen in our Link's hands for a pending drop: true when one of them left the hands (or vanished: the game may
// swap it for a new actor) this frame. Only the watched actors are read.
static bool drops_watch_frame(void) {
    static uint64_t last_ns;
    uint64_t now = plat_now_ns();
    bool left = false;
    for (int k = 0; k < drop_pending_n; k++) {
        uint64_t a = drop_pending[k].watch;
        if (!a || drop_pending[k].n <= 0) continue;
        bool alive = drop_actor_alive(a, drop_pending[k].watch_unit, drop_pending[k].watch_id);
        float p[3];
        if (alive) drop_read_pos(a, p);
        if (!alive || (drop_bone_dist(p) >= 0.45f && !drop_in_hands(a))) drop_pending[k].watch = 0, left = true;
    }
    if (!left || now - last_ns < 100000000ull) return false;  // (at most 10 searches a second)
    last_ns = now;
    return true;
}

// Items dropped from the pouch menu while it is open (MENUDROP): a new actor of a pouch item's name near our Link, created
// after the menu opened (proc id above the newest one at that moment), or the weapon / shield / bow he held, moved off him.
static float drop_menu_me[3];
static uint32_t drop_menu_ref;
static uint64_t drop_menu_now;
static int drop_menu_added;
static int drop_menu_want(const char *name) {
    if (!drop_name_ok(name)) return -1;
    for (int i = 0; i < drop_pouch_n; i++)
        if (drop_pouch[i].count > 0 && !strcmp(drop_pouch[i].name, name)) return 0;
    return drop_find_want(name) ? 0 : -1;
}
static void drop_menu_seen(uint64_t a, const char *name) {
    if (drop_menu_added >= 4 || drop_by_actor(a)) return;
    float p[3];
    drop_read_pos(a, p);
    float dx = p[0] - drop_menu_me[0], dz = p[2] - drop_menu_me[2];
    // (a "Hold" item waits at the world origin meanwhile: far from us, left out here)
    if (dx * dx + dz * dz > DROP_NEAR_M * DROP_NEAR_M || fabsf(p[1] - drop_menu_me[1]) > 3.0f) return;
    // (a menu drop lies 1-2 m in front of Link; a weapon equipped from the menu may be made at his feet first)
    if (dx * dx + dz * dz < 0.7f * 0.7f) return;
    uint32_t id = LD32(a + PROC_ID);
    bool was_held = drop_was_held(a);
    if (id <= drop_menu_ref && !was_held) return;  // (it lay here before the menu opened)
    float bd = drop_bone_dist(p);
    if (bd < (was_held ? DROP_GEAR_NEAR_M : 0.45f)) return;  // (still on Link)
    if (drop_in_hands(a) || actor_hash(drops_c, a)) return;  // (carried, or placed on the map)
    struct Drop *d = drop_new(a, name, true, drop_menu_now);
    d->menu = true;
    drop_menu_added++;
    LOG("[coop] drops: %s dropped from the menu while it is open (actor %llx, %s, %.1f m from us, %.2f m from a bone) at "
        "%.1f %.1f %.1f: shown to the others now (id %08x)\n", name, (unsigned long long)a,
        was_held ? "the one Link held" : "new", sqrtf(dx * dx + dz * dz), bd, p[0], p[1], p[2], d->id);
}
static void drops_menu_watch(Cpu *c, uint64_t now, bool paused, bool polled) {
    if (!drop_menu_on()) return;
    if (paused && !drop_menu_w.was) {
        drop_menu_w.ref = drop_proc_id_max(), drop_menu_w.found = 0;
        if (drop_menu_w.opened++ < 40)
            LOG("[coop] drops: game paused (menu): watching for items dropped from it (newest proc id %u)\n", drop_menu_w.ref);
    }
    if (!paused && drop_menu_w.was && drop_menu_w.found)
        LOG("[coop] drops: menu closed: %d item(s) dropped from it were shown to the others while it was open\n",
            drop_menu_w.found);
    drop_menu_w.was = paused;
    if (!paused || !polled || drop_pouch_n < 0 || !drop_menu_w.ref) return;
    drop_me(drop_menu_me);
    drop_menu_ref = drop_menu_w.ref, drop_menu_now = now, drop_menu_added = 0;
    uint64_t pi = drop_pinfo();
    walk_actors(c, pi ? LD64(pi + PINFO_PLAYER) : 0, drop_menu_want, drop_menu_seen);
    drop_menu_w.found += drop_menu_added;
}

// Our pouch, 4 times a second: what went down opens a pending drop.
static void drops_pouch_poll(uint64_t now) {
    static struct PouchCount cur[POUCH_MAX];
    static uint64_t wm_ns;
    if (now >= wm_ns) {
        wm_ns = now + 1000000000ull;
        drop_wm[drop_wm_i++ % 128] = drop_proc_id_max();
    }
    int n = pouch_read(cur);
    if (n < 0) return;
    if (drop_pouch_n >= 0) {
        unsigned back = drop_wm_i < DROP_WM_AGO ? drop_wm_i : DROP_WM_AGO;
        uint32_t ref = drop_wm_i ? drop_wm[(drop_wm_i - back) % 128] : 0;
        for (int j = 0; j < drop_pouch_n; j++) {
            if (!drop_name_ok(drop_pouch[j].name)) continue;
            int32_t now_has = 0;
            for (int i = 0; i < n; i++)
                if (!strcmp(cur[i].name, drop_pouch[j].name)) now_has = cur[i].count;
            int lost = drop_pouch[j].count - now_has;
            if (lost < 0) {  // (back in the pouch: held items put away again, a "Hold" cancelled)
                for (int k = 0; k < drop_pending_n; k++)
                    if (!strcmp(drop_pending[k].name, drop_pouch[j].name) && drop_pending[k].n > 0) {
                        drop_pending[k].n += lost;
                        if (drop_pending[k].n < 0) drop_pending[k].n = 0;
                        LOG("[coop] drops: %s back in our pouch (%d -> %d): %d still looked for\n", drop_pouch[j].name,
                            drop_pouch[j].count, now_has, drop_pending[k].n);
                    }
                continue;
            }
            if (lost == 0) continue;
            if (lost > 8) lost = 8;  // (a whole stack sold / cooked: at most a few drops looked for)
            int k = 0;
            while (k < drop_pending_n && strcmp(drop_pending[k].name, drop_pouch[j].name)) k++;
            if (k == drop_pending_n) {
                if (drop_pending_n == 8) continue;
                drop_pending_n++;
                memset(&drop_pending[k], 0, sizeof drop_pending[k]);
                snprintf(drop_pending[k].name, sizeof drop_pending[k].name, "%s", drop_pouch[j].name);
                drop_pending[k].ref = ref, drop_pending[k].first_ns = now;
            }
            drop_pending[k].relook = false;
            drop_pending[k].n += lost;
            drop_pending[k].until_ns = now + DROP_PENDING_NS;
            LOG("[coop] drops: %s x%d left our pouch (%d -> %d): looking for it on the ground\n", drop_pouch[j].name,
                lost, drop_pouch[j].count, now_has);
        }
    }
    memcpy(drop_pouch, cur, sizeof *cur * (size_t)n), drop_pouch_n = n;
}

// The Master Sword: a throw of it is its beam (coop_thrown.inc), the sword itself is back in the hand at once and never a drop
static bool drop_stays_in_hand(const char *name) {
    return !strcmp(name, "Weapon_Sword_070") || !strcmp(name, "Weapon_Sword_080") || !strcmp(name, "Weapon_Sword_081");
}
static void thrown_watch(uint64_t actor, uint64_t now);  // (coop_thrown.inc: its flight shown to the others)
static void thrown_start(uint64_t actor, const char *name, uint32_t id, uint64_t now);
static bool thrown_tracks(uint64_t actor, uint32_t pid);
// Our held melee weapon flying away from us: thrown (followed from this frame on).
static void drops_throw_watch(uint64_t now) {
    static uint64_t last_actor, last_ns, seen_ns;
    static float last_p[3];
    static int fast;
    static Held w;  // (kept a moment after it left our bones: the gear scan may fall between the throw and its 2nd frame)
    const Held *h = &held[COOP_GEAR_WEAPON];
    if (h->name[0] && held_alive(h)) w = *h, seen_ns = now;
    else if (!w.name[0] || now - seen_ns > 600000000ull || !held_alive(&w)) memset(&w, 0, sizeof w);
    h = &w;
    bool off = !w.name[0] || drop_stays_in_hand(w.name);
    thrown_watch(off ? 0 : w.actor, now);
    if (off) { last_actor = 0; return; }
    float p[3], me[3];
    drop_read_pos(h->actor, p);
    drop_me(me);
    me[1] += 1.0f;
    bool have = last_actor == h->actor && now > last_ns;
    float dt = have ? (float)((now - last_ns) / 1e9) : 0, v = have && dt > 0 ? proj_dist3(p, last_p) / dt : 0;
    last_actor = h->actor, last_ns = now, memcpy(last_p, p, 12);
    // two frames in a row at a throw's speed: dropping the equipped sword from the menu moves it from the back to the
    // ground in ONE frame (42.8 m/s seen); a throw flies ~14 m/s
    fast = have && v > 4.0f ? fast + 1 : 0;
    if (fast < 2 || proj_dist3(p, me) < 1.2f) return;
    struct Drop *d = drop_by_actor(h->actor);
    if (!d) {
        d = drop_new(h->actor, h->name, true, now);
        LOG("[coop] drops: our %s flies away (%.1f m/s, %.1f m from us): thrown (id %08x)\n", d->name, v,
            proj_dist3(p, me), d->id);
    }
    d->flying = true;
    thrown_start(h->actor, d->name, d->id, now);
}

// Our copy of the other game's item to where theirs came to rest: its physics body moved with the game's RigidBody
// transform (raw matrix writes do nothing on a physics item; coop_objects.inc's helpers); no body found: made again there.
static bool drop_copy_move(Cpu *c, struct Drop *d, const float to[3], const char *how) {
    float p[3];
    drop_read_pos(d->actor, p);
    uint64_t rb = objects_code() ? obj_actor_rb(d->actor) : 0;
    if (rb) {
        float m[12];
        memcpy(m, (const void *)(uintptr_t)(d->actor + ACTOR_MTX), sizeof m);
        m[3] = to[0], m[7] = to[1] + 0.1f, m[11] = to[2];
        if (LD32(rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, rb, false);  // (a resting item is "fixed": it ignores moves)
        obj_rb_transform(c, rb, m);
        obj_rb_linvel(c, rb, obj_zero);
        LOG("[coop] drops: the shared %s (id %08x) moved %.1f m to where it lies in the other game (%s, physics body)\n",
            d->name, d->id, proj_dist3(p, to), how);
    } else {
        float at[3] = {to[0], to[1] + 0.3f, to[2]};
        uint64_t a = spawn_now(c, d->name, at);
        if (!a) {
            LOG("[coop] drops: the shared %s (id %08x) could not be moved (no body, no new copy)\n", d->name, d->id);
            return false;
        }
        share_despawn(c, d->actor);
        d->actor = a, d->unit = LD64(a + PROC_UNIT), d->pid = LD32(a + PROC_ID), d->life_frames = 0;
        LOG("[coop] drops: the shared %s (id %08x) made again where it lies in the other game (%s, no physics body)\n",
            d->name, d->id, how);
    }
    memcpy(d->pos, to, 12);
    d->moved_ns = plat_now_ns(), d->resting = false;
    return true;
}

// (race) The guest's side: give back one `name` (game thread, nothing paused). True if the pouch lost one.
static bool drop_give_back(Cpu *c, const char *name) {
    uint64_t mgr = LD64(G(A_POUCH_MGR)), s = world_safestring(name);
    if (!in_window(mgr) || !s) return false;
    int32_t had = pouch_count_of(name), now_has;
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = s;
    guest_call(c, G(A_POUCH_REMOVE1));
    *c = saved;
    now_has = pouch_count_of(name);
    const char *how = "an unequipped one";
    if (now_has >= had && !strncmp(name, "Weapon_", 7)) {  // (only the equipped one: picked up with empty hands)
        s = world_safestring(name);
        c->x[0] = s;
        guest_call(c, G(A_POUCH_REMOVE_EQUIPPED));
        *c = saved;
        now_has = pouch_count_of(name);
        how = "the equipped one";
    }
    for (int j = 0; j < drop_pouch_n; j++)  // (not a drop of ours: the pouch poll must not look for its actor)
        if (!strcmp(drop_pouch[j].name, name)) drop_pouch[j].count = now_has;
    // (and not an acquisition either: the share's pouch baseline follows)
    for (int j = 0; j < pouch_prev_n; j++)
        if (!strcmp(pouch_prev[j].name, name)) pouch_prev[j].count = now_has;
    LOG("[coop] drops: picked up in both games at once: gave our %s back (%s): pouch %d -> %d%s\n", name, how, had,
        now_has, now_has < had ? "" : " - NOTHING REMOVED");
    return now_has < had;
}
static void drop_race_add(const struct Drop *d, int32_t base, bool give, uint64_t now) {
    if (drop_race_n == 4) drop_race[0] = drop_race[--drop_race_n];
    drop_race[drop_race_n].id = d->id, drop_race[drop_race_n].base = base, drop_race[drop_race_n].give = give;
    drop_race[drop_race_n].until_ns = now + DROP_RACE_NS;
    snprintf(drop_race[drop_race_n].name, sizeof drop_race[0].name, "%s", d->name);
    drop_race_n++;
}
// (race) every frame: open races settle once our pouch rose (or expire)
static void drops_race_frame(Cpu *c, uint64_t now, bool paused) {
    for (int i = 0; i < drop_race_n; i++) {
        if (now >= drop_race[i].until_ns) {
            LOG("[coop] drops: %s (id %08x): our pouch did not rise - we did not pick it up, no race\n",
                drop_race[i].name, drop_race[i].id);
            drop_race[i--] = drop_race[--drop_race_n];
            continue;
        }
        if (paused || pouch_count_of(drop_race[i].name) <= drop_race[i].base) continue;
        if (drop_race[i].give) {
            drop_give_back(c, drop_race[i].name);
        } else {  // (host: keep it, and tell the others we have it too - they give theirs back)
            struct Drop tmp;
            memset(&tmp, 0, sizeof tmp);
            tmp.id = drop_race[i].id, tmp.ours = false;
            snprintf(tmp.name, sizeof tmp.name, "%s", drop_race[i].name);
            LOG("[coop] drops: %s (id %08x) picked up in both games at once: the host keeps it\n", tmp.name, tmp.id);
            drop_gone_send(&tmp, COOP_DROP_PICKED);
        }
        drop_race[i--] = drop_race[--drop_race_n];
    }
}

// (race a) a pick-up event for an id we picked up ourselves a moment ago, and told: both have it. True: handled.
static bool drop_race_a(Cpu *c, const CoopDropGone *g, uint64_t now) {
    if (g->reason != COOP_DROP_PICKED || !drop_race_on()) return false;
    for (int k = 0; k < 4; k++) {
        if (!drop_picked[k].id || drop_picked[k].id != g->id || now - drop_picked[k].at_ns > DROP_RACE_NS) continue;
        drop_picked[k].id = 0;
        if (coop_net_is_host())
            LOG("[coop] drops: %s (id %08x) picked up in both games at once: the host keeps it (the others give theirs "
                "back)\n", drop_picked[k].name, g->id);
        else if (!share_paused()) drop_give_back(c, drop_picked[k].name);
        else {  // (menu open: given back once it closes)
            struct Drop tmp;
            memset(&tmp, 0, sizeof tmp);
            tmp.id = g->id;
            snprintf(tmp.name, sizeof tmp.name, "%s", drop_picked[k].name);
            drop_race_add(&tmp, pouch_count_of(tmp.name) - 1, true, now);
        }
        return true;
    }
    return false;
}

// The other games' drop / pick-up (game thread, from share_frame's event loop; we are in the world).
static void drops_event(Cpu *c, uint16_t type, const uint8_t *data, int len) {
    uint64_t now = plat_now_ns();
    if (type != COOP_EV_DROP && type != COOP_EV_DROP_GONE) return;
    if (!drops_on() || data == NULL || len < 0 || len > COOP_EVENT_DATA) return;
    if (type == COOP_EV_DROP_GONE) {
        if (len != (int)sizeof(CoopDropGone)) return;
        CoopDropGone g;
        memcpy(&g, data, sizeof g);
        if (!coop_drop_gone_ok(&g)) { LOG("[coop] drops: an invalid pick-up event dropped\n"); return; }
        if (drop_race_a(c, &g, now)) return;  // (nothing is created or deleted by it)
        if (drops_hold()) goto queue;
        struct Drop *d = drop_by_id(g.id);
        if (!d) { LOG("[coop] drops: the other game's item %08x is gone there (not here)\n", g.id); return; }
        bool alive = drop_alive(d), del = false;
        float pd = alive ? drop_bone_dist(d->pos) : 99;
        // (already on our own Link's body: we picked it up at the same moment - keep ours, the network was too slow)
        if (alive && pd >= DROP_GEAR_NEAR_M) del = share_despawn(c, d->actor);
        // (race b) on our Link, or gone here right by us: if our pouch rises now, we picked it up too
        float me[3];
        drop_me(me);
        if (g.reason == COOP_DROP_PICKED && drop_race_on() && (!alive || pd < DROP_GEAR_NEAR_M) &&
            proj_dist3(d->pos, me) < 4.0f) {
            drop_race_add(d, d->base, !coop_net_is_host(), now);
            LOG("[coop] drops: %s (id %08x) picked up there while ours is %s: watching our pouch (%d) for a double pick-up\n",
                d->name, d->id, alive ? "on our Link" : "gone here", d->base);
        }
        LOG("[coop] drops: %s %s (id %08x) %s in the other game: %s\n", d->ours ? "our" : "the shared", d->name, d->id,
            g.reason == COOP_DROP_PICKED ? "picked up" : "vanished",
            del ? "deleted here" : !alive ? "already gone here" : pd < DROP_GEAR_NEAR_M ? "we hold it too (both picked it up)" : "delete refused");
        drop_forget(d);
        return;
    }
    if (len != (int)sizeof(CoopDrop)) return;
    CoopDrop e;
    memcpy(&e, data, sizeof e);
    if (!coop_drop_ok(&e) || !drop_name_ok(e.name)) { LOG("[coop] drops: an invalid drop event dropped\n"); return; }
    if (drops_hold()) goto queue;
    struct Drop *have = drop_by_id(e.id);
    if (have) {  // the item came to rest there (UPDATE): our copy goes there if it lies elsewhere
        if (!(e.flags & COOP_DROP_F_UPDATE) || have->ours) return;
        if (!drop_alive(have)) { LOG("[coop] drops: update for the shared %s (id %08x): our copy is gone\n", have->name, have->id); return; }
        float p[3];
        drop_read_pos(have->actor, p);
        float off = proj_dist3(p, e.pos);
        if (drop_bone_dist(p) < DROP_GEAR_NEAR_M)
            LOG("[coop] drops: update for the shared %s (id %08x): our Link holds it, left alone\n", have->name, have->id);
        else if (off <= DROP_FIX_M)
            LOG("[coop] drops: the shared %s (id %08x) came to rest there %.2f m from our copy: already in place\n",
                have->name, have->id, off);
        else
            drop_copy_move(c, have, e.pos, "came to rest there");
        return;
    }
    if (e.flags & COOP_DROP_F_UPDATE) {  // (no copy: never made here, or already picked up - never made again: no duplicate)
        LOG("[coop] drops: update for the other player's %s (id %08x): no copy of it here, ignored\n", e.name, e.id);
        return;
    }
    float me[3];
    drop_me(me);
    float dist = proj_dist3(me, e.pos);
    if (e.area != local_area() || dist > DROP_SHARE_M + 10.0f) {
        LOG("[coop] drops: the other player dropped %s (id %08x) - not here (%.0f m away%s)\n", e.name, e.id, dist,
            e.area == local_area() ? "" : ", another area");
        return;
    }
    if (!share_item_ok(e.name)) {
        static unsigned said;
        if (said++ < 60)
            LOG("[coop] drops: the other player dropped %s (id %08x): not an item this game can make (no puppet of it in our overlay / "
                "not a kind that is shared): not shown\n", e.name, e.id);
        return;
    }
    if (now < drop_spawn_fail_ns) goto queue;  // (the game refused a creation a moment ago)
    float at[3] = {e.pos[0], e.pos[1] + 0.3f, e.pos[2]};
    uint64_t a = spawn_now(c, e.name, at);
    if (!a) {
        drop_spawn_fail_ns = now + 5000000000ull;
        LOG("[coop] drops: the other player dropped %s: the game refused to make it here\n", e.name);
        return;
    }
    drop_spawn_fail_ns = now + 100000000ull;  // (at most ten a second, whatever the others send; the rest waits)
    struct Drop *x = drop_new(a, e.name, false, now);
    x->id = e.id, x->confirmed = x->sent = true;
    if (!strncmp(e.name, "Weapon_", 7) && e.life >= 0) x->life_want = e.life;
    CoopBonus bonus[COOP_BONUS_MAX];
    if (bonus_take(e.name, sizeof e.name, bonus)) x->bonus_want = bonus[0];
    LOG("[coop] drops: the other player dropped %s (id %08x, durability %d%s): made here at %.1f %.1f %.1f (actor %llx, "
        "%.0f m from us)\n", e.name, e.id, e.life,
        e.flags & COOP_DROP_F_MOVING ? ", still falling there" : "", at[0], at[1], at[2], (unsigned long long)a, dist);
    return;
queue:  // (nothing may be created / deleted now: replayed by drops_frame, oldest dropped when full)
    if (drop_q_n == DROP_QUEUE) memmove(&drop_q[0], &drop_q[1], sizeof drop_q[0] * (DROP_QUEUE - 1)), drop_q_n--;
    drop_q[drop_q_n].type = type, drop_q[drop_q_n].len = len;
    memcpy(drop_q[drop_q_n].data, data, (size_t)len);
    drop_q_n++;
}

// Did a pick-up of a shared drop just bring this into our pouch? coop_share.inc's pouch diff then leaves it alone (the
// reference's rule: a pick-up of a shared drop is not an acquisition of ours, or it is sent again - the echo duplication).
static bool drops_owns_gain(const char *name, uint64_t now) {
    for (int i = 0; i < 4; i++)
        if (drop_picked[i].at_ns && now - drop_picked[i].at_ns < 3000000000ull && !strcmp(drop_picked[i].name, name))
            return true;
    if (!drop_n) return false;
    float me[3];
    drop_me(me);
    for (int i = 0; i < drop_n; i++)
        if (!strcmp(drops[i].name, name) && proj_dist3(drops[i].pos, me) < DROP_NEAR_M) return true;
    return false;
}

static bool drop_holding(uint64_t pa) {  // (our Link carries something: a Grab* AS on any layer)
    for (int s = 0; s < COOP_AS_SLOTS; s++)
        for (int l = 0; l < COOP_AS_LAYERS; l++)
            if (strstr(as_layer_name(as_layer_rec(pa, s, l)), "Grab")) return true;
    return false;
}

static void drops_forget_all(void) {
    drop_n = drop_pending_n = drop_race_n = drop_q_n = 0;
    drop_pouch_n = -1;
    memset(drop_held_was, 0, sizeof drop_held_was), memset(drop_picked, 0, sizeof drop_picked);
    memset(&drop_menu_w, 0, sizeof drop_menu_w);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void drops_not_in_world(void) { drops_forget_all(); }
// (coop_reset: the game rebooted: only host state)
static void drops_reset(void) {
    drops_forget_all();
    drop_wm_i = 0, drop_spawn_fail_ns = 0, drop_counter = 0;
    memset(drop_wm, 0, sizeof drop_wm);
}

// Every frame (game thread, world up)
static void drops_frame(Cpu *c) {
    static uint32_t area_was, loads_seen;
    static uint64_t poll_ns, q_ns;
    uint64_t now = plat_now_ns();
    drops_c = c;
    uint32_t here = !load_on && share_in_world() ? local_area() : 0;
    bool reset = load_count != loads_seen;
    loads_seen = load_count;
    if (!drops_on() || !here || here != area_was || reset) {  // (a load / area change: the actors and the pouch are new)
        if (drop_n || drop_pending_n) LOG("[coop] drops: %d tracked items forgotten (area change / load)\n", drop_n);
        drops_forget_all();
        area_was = here;
        return;
    }
    bool hold = drops_hold(), paused = share_paused();
    if (drop_q_n && !hold && now >= q_ns) {  // (events that came while nothing could be created: one a frame, 150 ms apart)
        q_ns = now + 150000000ull;
        uint16_t type = drop_q[0].type;
        int len = drop_q[0].len;
        uint8_t data[COOP_EVENT_DATA];
        memcpy(data, drop_q[0].data, sizeof data);
        memmove(&drop_q[0], &drop_q[1], sizeof drop_q[0] * (size_t)(drop_q_n - 1)), drop_q_n--;
        drops_event(c, type, data, len);
    }
    drops_throw_watch(now);
    drop_held_note(now);
    bool polled = false;
    drops_race_frame(c, now, paused);
    if (now >= poll_ns) {
        poll_ns = now + 250000000ull;
        drops_pouch_poll(now);
        if (drop_pending_n) drops_pending_frame(c, now);
        polled = true;
    }
    drops_menu_watch(c, now, paused, polled);
    if (!polled && drops_watch_frame()) {  // an item left Link's hands this frame: look for it now
        LOG("[coop] drops: an item we held left Link's hands: looking for it now\n");
        drops_pending_frame(c, now);
    }
    float me[3];
    int holding = -1;  // (our Link holds something in his hands: asked once per frame, only when needed)
    drop_me(me);
    uint64_t pi = drop_pinfo(), pa = pi ? LD64(pi + PINFO_PLAYER) : 0;
    for (int i = 0; i < drop_n; i++) {
        struct Drop *d = &drops[i];
        bool alive = drop_alive(d);
        float p[3], prev[3];
        memcpy(prev, d->pos, 12);
        if (alive) drop_read_pos(d->actor, p);
        else memcpy(p, d->pos, 12);
        float dt = (float)((now - d->frame_ns) / 1e9), v = alive && dt > 0 ? proj_dist3(p, prev) / dt : 0;
        d->frame_ns = now;
        if (d->kill_later && !paused && !d->kill_ns) d->kill_ns = now + 500000000ull;  // (placed by the game first)
        if (d->kill_later && d->kill_ns && now >= d->kill_ns) {  // taken by the other player while our menu was open
            bool del = alive && !hold && share_despawn(c, d->actor);
            if (alive && !del && hold) { d->kill_ns = now + 500000000ull; continue; }
            LOG("[coop] drops: our %s (id %08x), picked up in the other game, %s after our menu closed\n", d->name,
                d->id, del ? "deleted here" : alive ? "could not be deleted" : "already gone");
            drop_forget(d), i--;
            continue;
        }
        if (d->kill_later) continue;
        if (alive) {
            memcpy(d->pos, p, 12);
            if (v > 0.3f) d->moved_ns = now, d->resting = false;
            else if (now - d->moved_ns > DROP_REST_NS) d->resting = true, d->flying = false;
        }
        float bone_d = alive ? drop_bone_dist(p) : 99, my_d = proj_dist3(p, me);
        int32_t has = drop_pouch_count(d->name);
        if (my_d > 3.0f) d->base = has;
        else if (has < d->base) d->base = has;
        // Picked up: gone, or on our Link's bones (a weapon picked up with empty hands stays the same actor), and the
        // pouch has more of it. (On our bones without a pouch gain: Link only stands over it, or caught a boomerang.)
        bool on_us = alive && bone_d < DROP_GEAR_NEAR_M;
        // Items held in the hands after "Hold" in the menu sit over Link's head, maybe farther than that from the bones we
        // track: while Link holds something, an item of ours within 1.6 m of his chest (above the hips) counts as held.
        float chest[3] = {me[0], me[1] + 1.0f, me[2]};
        if (alive && d->ours && !d->sent && !on_us && proj_dist3(p, chest) < 1.6f &&
            (!drop_early_on() || p[1] > me[1] + 0.5f)) {
            if (holding < 0) holding = pa && drop_holding(pa);
            if (holding) on_us = true;
        }
        if (alive) d->held_last = on_us || drop_in_hands(d->actor);
        // A copy's durability: written for its first 60 frames (the actor's first update sets the item's default).
        if (alive && d->life_want >= 0 && d->life_frames < 60) {
            ST32(d->actor + DROP_LIFE_OFS, (uint32_t)d->life_want);
            if (d->bonus_want.kind) bonus_actor_set(d->actor, &d->bonus_want);
            if (++d->life_frames == 60)
                LOG("[coop] drops: copy of %s: durability %d after 60 frames (wanted %d), bonus %08x\n", d->name,
                    (int)LD32(d->actor + DROP_LIFE_OFS), d->life_want, LD32(d->actor + ACTOR_BONUS_KIND));
        }
        if (alive && !strncmp(d->name, "Weapon_", 7)) d->life = (int32_t)LD32(d->actor + DROP_LIFE_OFS);
        if (!alive || on_us) {
            int32_t now_has = pouch_count_of(d->name);
            if (now_has > d->base && my_d < 4.0f) {
                if (d->sent) drop_gone_send(d, COOP_DROP_PICKED);
                else LOG("[coop] drops: we picked up our %s again (id %08x, never shared)\n", d->name, d->id);
                LOG("[coop] drops: picked up %s: pouch %d -> %d (its durability was %d)\n", d->name, d->base, now_has,
                    d->life);
                int k = 0;
                for (int j = 1; j < 4; j++) if (drop_picked[j].at_ns < drop_picked[k].at_ns) k = j;
                snprintf(drop_picked[k].name, sizeof drop_picked[k].name, "%s", d->name), drop_picked[k].at_ns = now;
                drop_picked[k].id = d->sent ? d->id : 0;
                drop_forget(d), i--;
                continue;
            }
        }
        if (!alive) {
            if (!d->gone_ns) d->gone_ns = now;
            if (now - d->gone_ns < 1000000000ull) continue;  // (the pouch may change a moment later)
            // a thrown weapon of ours that vanished in flight broke / was put away: no other actor to look for
            if (d->ours && !d->sent && d->flying) {
                LOG("[coop] drops: our thrown %s (id %08x) vanished in flight (broke / put away?): nothing to share\n",
                    d->name, d->id);
                drop_forget(d), i--;
                continue;
            }
            // An item of ours that vanished from Link's hands, not into the pouch: the game may have swapped it for a
            // new actor when it was put down / thrown ("Hold" from the menu): look for that one.
            if (d->ours && !d->sent && d->held_last && drop_pending_n < 8 && !drop_find_want(d->name)) {
                int k = drop_pending_n++;
                memset(&drop_pending[k], 0, sizeof drop_pending[k]);
                snprintf(drop_pending[k].name, sizeof drop_pending[k].name, "%s", d->name);
                drop_pending[k].n = 1, drop_pending[k].ref = d->pid, drop_pending[k].relook = true;
                drop_pending[k].first_ns = now, drop_pending[k].until_ns = now + DROP_PENDING_NS;
                LOG("[coop] drops: our %s (id %08x) left Link's hands as another actor? looking for it\n", d->name, d->id);
                drop_forget(d), i--;
                continue;
            }
            if (d->ours && d->sent) drop_gone_send(d, COOP_DROP_VANISHED);
            else LOG("[coop] drops: %s %s (id %08x) gone here by itself\n", d->ours ? "our" : "the shared", d->name, d->id);
            drop_forget(d), i--;
            continue;
        }
        d->gone_ns = 0;
        // dropped from the menu: the pouch confirms it when the menu closes; the 8 s below count from then
        if (d->ours && !d->confirmed && d->menu && paused) d->made_ns = now;
        // A throw the pouch never confirmed (a boomerang caught again?): forgotten after 8 s.
        if (d->ours && !d->confirmed && now - d->made_ns > 8000000000ull) {
            LOG("[coop] drops: our %s (id %08x) never left the pouch: not a drop\n", d->name, d->id);
            if (d->sent) drop_gone_send(d, COOP_DROP_VANISHED);  // (shown early - the others delete their copy)
            drop_forget(d), i--;
            continue;
        }
        if (on_us) continue;
        // Sent as soon as it is off our Link (a menu drop even before the pouch confirms it); when it then comes to rest
        // (or rests again somewhere else) its spot follows (UPDATE). Without DROPEARLY: at rest only.
        bool early = drop_early_on();
        float off_m = early && p[1] < me[1] + 0.6f ? DROP_GEAR_NEAR_M : 0.8f;  // (on the ground at Link's feet: not on him)
        // (a thrown weapon the others see flying: told once it lies, or two copies would be seen)
        bool may = d->ours && !thrown_tracks(d->actor, d->pid) && (d->confirmed || (early && d->menu)) && (d->resting || early) && bone_d > off_m;
        bool send_new = may && !d->sent, send_upd = false;
        if (may && d->sent && early && d->resting && !paused && d->updates < DROP_UPDATES_MAX)
            send_upd = d->sent_moving || proj_dist3(d->sent_pos, p) > 1.0f;
        if (!send_new && !send_upd) continue;
        float pd = drop_nearest_player(p);
        if (pd < 0 || pd >= DROP_SHARE_M) continue;
        CoopDrop e;
        memset(&e, 0, sizeof e);
        e.id = d->id, e.area = d->area;
        memcpy(e.pos, p, 12);
        const float *m = (const float *)(uintptr_t)(d->actor + ACTOR_MTX);
        e.yaw = atan2f(m[2], m[10]) * 180.0f / 3.14159265f;
        if (!isfinite(e.yaw)) e.yaw = 0;
        e.life = !strncmp(d->name, "Weapon_", 7) ? (int32_t)LD32(d->actor + DROP_LIFE_OFS) : -1;
        if (e.life < -1 || e.life > 10000000) e.life = -1;
        e.flags = send_upd ? COOP_DROP_F_UPDATE : d->resting && !paused ? 0 : COOP_DROP_F_MOVING;
        snprintf(e.name, sizeof e.name, "%s", d->name);
        CoopBonus bonus;
        if (bonus_actor_get(d->actor, d->name, &bonus)) coop_bonus_pack(e.name, sizeof e.name, &bonus, 1);
        bool ok = coop_drop_ok(&e) && coop_net_send_event(COOP_EV_DROP, &e, sizeof e);
        if (ok) {
            if (send_upd) d->updates++;
            d->sent = true, d->sent_moving = (e.flags & COOP_DROP_F_MOVING) != 0;
            memcpy(d->sent_pos, p, 12);
        }
        if (send_upd)
            LOG("[coop] drops: our %s (id %08x) came to rest at %.1f %.1f %.1f: %s\n", d->name, d->id, p[0], p[1], p[2],
                ok ? "told them (update)" : "update NOT sent (queue full)");
        else
            LOG("[coop] drops: our %s (id %08x, durability %d) %s at %.1f %.1f %.1f, %.0f m from the nearest player: %s\n",
                d->name, d->id, e.life,
                d->menu && paused ? "dropped from the menu (still open), hangs" : e.flags ? "left our Link, now" : "lies",
                p[0], p[1], p[2], pd, ok ? "told them" : "NOT sent (queue full)");
    }
}
