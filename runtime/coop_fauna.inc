// Part of runtime/coop.c (included there after coop_drops.inc, same translation unit): the small animals (birds, fish,
// insects / frogs / lizards) are the same, and in the same place, for the host and its guests.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/fauna.inc (fauna_frame, the host's sets, the guest's copies, EV 26). Not ported:
// wildlife.inc (the insect roster and the poll events 24 / 25: the reference runs it only while fauna is off, and its
// catch-race rule needs the pouch diff of the reference), critters.inc (the placed critters' event 19: off by default in
// the reference; a placed critter near both players is covered by the PLACED entries of the sets below), the spawner stop
// (fauna_gate: the reference leaves it off, it also starved the guest of animals 45-100 m away), the `coop fauna`
// census, mammals (the reference makes them run-time enemies of its enemy table: not in this tree, see coop_enemies.inc).
//
// What it does. The game's ecosystem makes most small animals at run time around each player; each one sits in the
// placement pool (singleton 0x7001e0c680: 300 records from +0x58, stride 0x38, the actor first), which tells an ecosystem
// animal from a placed one (map HashId, the same on every phone) or a quest / dropped one. While two players are close
// (host and guest within FAUNA_ZONE_ON, off again past FAUNA_ZONE_OFF) the host is the one authority:
//  - the host sends (coop_net_set_fauna_for, 5 a second, one set per world guest) its COOP_FAUNA_MAX nearest small animals
//    within COOP_FAUNA_R of that guest: ecosystem ones by process id, placed ones by HashId;
//  - the guest removes its own ecosystem small animals within COOP_FAUNA_R of itself (its game makes new ones, they are
//    removed again while the zone lasts), makes a copy of each ecosystem animal of the host's set by name where the host
//    has it, and pulls the copies and its own placed animals with the same HashId toward the host's positions (their own
//    AI keeps animating them; only a drift is corrected);
//  - caught (gone right next to a player) or killed (life 0): COOP_EV_FAUNA_GONE, the other game takes its one out too.
// The guest follows the host only when the host is its world partner (coop_net_partner_id() == 0): an extra guest's world
// is its own. More than two players: the host keeps a zone and a set for every world guest; a catch a guest reports is
// passed on by coop_net to the other guests.
//
// Loot of a kill (the rule of the enemies: coop_enemies.inc, coop_drops.inc: loot is each game's own, a shared kill gives
// every player its own drops). A CATCH (insect, frog, lizard, fish in the pouch) is taken out silently in the other game:
// the item went to the one who caught it. A KILL (arrow, bomb, shock: a bird gives meat, a fish a carcass) is applied there
// as the game's own death: the animal's life is written 0, so its own drops appear for that player too; if the animal is
// still there 1.5 s later it is removed silently. The reference removes both silently, so only the killer gets meat:
// SAVAGEWIND_COOP_FAUNALOOT=0 does that.
//
// No function hooks, no code patches: polling and guest calls (the game's actor creation / deletion, the physics body's
// set-transform), the same in Native and Recompiled mode. A save load or an area change drops every pointer
// (coop_switches.inc cop_gate's generation) and touches nothing; an animal in a player's hands or a dropped / thrown item
// of ours is never moved or removed. Values from the network are checked (coop_fauna_ok / coop_fauna_gone_ok in coop_net.c
// for the layout; here the area, the species of the actor found, the zone, a rate limit on the world walks an event can
// cause).
// SAVAGEWIND_COOP_FAUNA=0: off. LARECOMP_COOP_FAUNALOG=1: a status line every 10 s.
// Integration (see the report): fauna_frame(c, pinfo, p) in net_frame after drops_frame; fauna_event(...) from share_frame's
// event loop.
#define FAUNA_ZONE_ON 60.0f
#define FAUNA_ZONE_OFF 80.0f
#define FAUNA_SEND_NS 200000000ull
#define FAUNA_CATCH_M 4.5f
#define FAUNA_COPIES 48
#define FAUNA_PLACED 96
#define FAUNA_ALL 160  // the host's candidates per tick (the pool is 300 records, most of them other things)
#define FAUNA_KILLS 8
#define FAUNA_KILL_NS 1500000000ull
#define FAUNA_SCAN_NS 2000000000ull  // a world walk for placed animals, at most this often
#define FAUNA_EV_PER_TICK 16
#define FAUNA_POOL_SINGLETON 0x7001e0c680ull
#define FAUNA_POOL_SIZE 300
#define FAUNA_POOL_FIRST 0x58
#define FAUNA_POOL_STRIDE 0x38
#define FAUNA_FLED_MPS 3.0f  // faster than this between two sets: fleeing (birds take off, insects dart away)
#define FAUNA_FRESH_NS 8000000000ull

static bool fauna_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_FAUNA");
    return on;
}
static bool fauna_loot_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("SAVAGEWIND_COOP_FAUNALOOT") && !strcmp(getenv("SAVAGEWIND_COOP_FAUNALOOT"), "1");  // (off: a guest could farm meat in every game)
    return on;
}
static bool fauna_log_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_FAUNALOG") && *getenv("LARECOMP_COOP_FAUNALOG") != '0';
    return on;
}

typedef struct { uint64_t actor, unit; uint32_t unit_id, hash; } FaunaK;  // an animal and what proves it is still that one
typedef struct { FaunaK k; uint32_t id; uint8_t species, flags; float pos[3]; int32_t life; } FaunaListed;
typedef struct { FaunaK k; uint8_t species; } FaunaPlaced;
typedef struct { FaunaK k; uint32_t id; uint8_t species, flags; float pos[3]; float d; } FaunaCand;
typedef struct {
    bool zone;  // this guest is in the zone
    float center[3];
    FaunaListed listed[COOP_FAUNA_MAX];  // the set last sent to it
    int listed_n;
    unsigned sent, fled;
    uint64_t set_ns;
} FaunaGuest;

static uint32_t fauna_gen;       // cop_g.gen last seen: another one = the actors are gone
static float fauna_me_p[3];      // our Link, set by fauna_frame
static uint64_t fauna_pa;        // our player's actor (the world walks start from it)
static Cpu *fauna_cb_c;          // for the walk's callbacks (walk_actors passes none)
static uint64_t fauna_walk_ns;   // the last world walk an event caused
static struct {
    uint64_t actor;
    FaunaK k;
    uint64_t until;
} fauna_kills[FAUNA_KILLS];  // animals whose life we wrote 0: removed silently if they are still there at `until`

static struct {
    bool zone;  // any guest in the zone
    uint64_t next_ns, placed_ns, log_ns;
    FaunaPlaced placed[FAUNA_PLACED];
    int placed_n;
    FaunaCand all[FAUNA_ALL];
    int all_n;
    FaunaGuest g[COOP_MAX_PLAYERS];
    struct { uint64_t actor; uint32_t unit_id; } deleted[16];  // removed for a guest: their going is no catch here
    int deleted_next;
    struct { uint32_t id; uint8_t flags; uint64_t until; } applied[16];  // kills applied for a guest: not sent back
    int applied_next;
} fh;

struct FaunaCopy {
    uint32_t id;
    uint8_t species, flags, missing;
    bool spawned, gone, fled;
    FaunaK k;
    float target[3], vel[3], last[3], yaw, dist_me;
    int32_t life;
    uint64_t target_ns, born_ns;
};
static struct {
    bool active;
    uint32_t seq;
    uint64_t suppress_ns, log_ns, placed_ns, check_ns;
    struct FaunaCopy copies[FAUNA_COPIES];
    FaunaPlaced placed[FAUNA_PLACED];
    int placed_n;
    struct { uint32_t id; uint8_t flags; uint64_t until; } tomb[64];  // gone elsewhere: not made again for a minute
    int tomb_next;
    unsigned suppressed, created, retired, refused, vanished;
    struct { uint32_t id; uint8_t fails; uint64_t until; } backoff[32];  // copies that keep going away
    int backoff_next;
    struct { uint8_t fails; uint64_t last, until; } kind[64];  // species whose fresh copies the game removes
} fg;

// ---- small helpers
static float fauna_f32(uint64_t a) {
    float v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static float fauna_d(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
// The actor's matrix position (its feet) and its distance from `from`; 1e9 when the position is not a number
static float fauna_dist(uint64_t a, const float from[3], float p[3]) {
    p[0] = fauna_f32(a + ACTOR_MTX + 0x0c), p[1] = fauna_f32(a + ACTOR_MTX + 0x1c), p[2] = fauna_f32(a + ACTOR_MTX + 0x2c);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) return 1e9f;
    return fauna_d(p, from);
}
static FaunaK fauna_handle(uint64_t a) {
    return (FaunaK){.actor = a, .unit = LD64(a + PROC_UNIT), .unit_id = LD32(a + PROC_ID)};
}
static bool fauna_alive(const FaunaK *k) {
    if (!in_window(k->actor) || !in_window(k->unit)) return false;
    return LD32(k->unit + UNIT_ID) == k->unit_id && LD64(k->unit + UNIT_ACTOR) == k->actor && LD8(k->actor + PROC_STATE) != 3;
}
static bool fauna_free(uint64_t a) {  // not in our hands, not a dropped / thrown item of ours
    return !drop_in_hands(a) && !drop_by_actor(a) && !drop_was_held(a);
}
static int16_t fauna_yaw(uint64_t a) {
    float y = atan2f(fauna_f32(a + ACTOR_MTX + 8), fauna_f32(a + ACTOR_MTX + 40));
    if (!isfinite(y)) return 0;
    return (int16_t)lrintf(y * (32767.0f / 3.14159265f));
}
static int fauna_species_of(uint64_t a) {  // an actor's species in the shared list (0: not one)
    char name[64];
    if (!in_window(a) || !in_window(a + 0x1c + 63)) return 0;
    memcpy(name, (const void *)(uintptr_t)(a + 0x1c), 63), name[63] = 0;
    return coop_fauna_species(name);
}
// An actor's two matrices put at p, facing q (a quaternion x y z w); also used by coop_npc.inc
static void fauna_put_mtx(uint64_t a, const float p[3], const float q[4]) {
    float m[12];
    obj_quat_mtx(q, p, m);
    memcpy((void *)(uintptr_t)(a + ACTOR_MTX), m, sizeof m);
    memcpy((void *)(uintptr_t)(a + ACTOR_MTX2), m, sizeof m);
}
// An animal's physics body (the enemy path, then the generic one: a body within 5 m of the actor), or 0
static uint64_t fauna_body(uint64_t a) {
    uint64_t b = enemy_body(a);
    if (b) return b;
    uint64_t p = LD64(a + 0x190);
    b = in_window(p) ? LD64(p + 0x78) : 0;
    return body_ok(a, b) ? b : 0;
}
// Moves an animal to `to`, facing yaw (radians): the physics body when it has a free one, else both actor matrices.
static void fauna_move(Cpu *c, uint64_t a, const float to[3], float yaw) {
    float q[4] = {0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f)};
    uint64_t body = fauna_body(a), rb = body ? LD64(body + 0x18) : 0;
    if (rb && objects_code() && in_window(rb) && LD64(rb + 0x78) == body && !(LD32(rb + RB_FLAGS) & 1) &&
        !(LD32(rb + RB_FLAGS) & RB_FIX_ANY) && in_window(LD64(rb + 0xb8))) {
        float cur[3], p[3], m[12];
        drop_read_pos(a, cur);
        for (int j = 0; j < 3; j++) p[j] = to[j] + fauna_f32(body + 0x1a0 + j * 4) - cur[j];  // (actor-to-body offset)
        obj_quat_mtx(q, p, m);
        obj_rb_transform(c, rb, m);
    } else {
        fauna_put_mtx(a, to, q);
    }
}

// ---- the placement pool
static uint64_t fauna_pool(void) {
    uint64_t m = LD64(G(FAUNA_POOL_SINGLETON));
    return in_window(m) && in_window(m + FAUNA_POOL_FIRST + (uint64_t)FAUNA_POOL_SIZE * FAUNA_POOL_STRIDE) ? m : 0;
}
static uint64_t fauna_slot(uint64_t mgr, int i) { return LD64(mgr + FAUNA_POOL_FIRST + (uint64_t)i * FAUNA_POOL_STRIDE); }
static bool fauna_ecosystem(uint64_t actor) {
    uint64_t mgr = fauna_pool();
    for (int i = 0; mgr && i < FAUNA_POOL_SIZE; i++)
        if (fauna_slot(mgr, i) == actor) return true;
    return false;
}
// Pool record i: a live small animal of a shared species (its species, handle in *k), else 0
static int fauna_pool_animal(uint64_t mgr, int i, FaunaK *k) {
    uint64_t a = fauna_slot(mgr, i);
    if (!in_window(a)) return 0;
    *k = fauna_handle(a);
    if (!k->unit_id || !fauna_alive(k)) return 0;
    return fauna_species_of(a);
}

static int fauna_want(const char *name) { return coop_fauna_species(name) > 0 ? 0 : -1; }

// A taken-out animal: a catch silently; a kill as the game's own death (the rule of the enemies' loot, see the header)
static bool fauna_take_out(Cpu *c, uint64_t a, uint8_t why, uint64_t now) {
    if (why == COOP_FAUNA_KILLED && fauna_loot_on()) {
        FaunaK k = fauna_handle(a);
        if (!fauna_alive(&k)) return false;
        for (int i = 0; i < FAUNA_KILLS; i++)
            if (!fauna_kills[i].actor) {
                ST32(a + ENEMY_LIFE, 0);
                fauna_kills[i].actor = a, fauna_kills[i].k = k, fauna_kills[i].until = now + FAUNA_KILL_NS;
                return true;
            }
    }
    return share_despawn(c, a);
}
static void fauna_kills_frame(Cpu *c, uint64_t now) {
    for (int i = 0; i < FAUNA_KILLS; i++) {
        if (!fauna_kills[i].actor) continue;
        if (!fauna_alive(&fauna_kills[i].k)) fauna_kills[i].actor = 0;  // (it died its own way)
        else if (now >= fauna_kills[i].until) {
            if (fauna_free(fauna_kills[i].actor)) share_despawn(c, fauna_kills[i].actor);
            fauna_kills[i].actor = 0;
        }
    }
}

static void fauna_send_gone(uint32_t id, uint8_t species, uint8_t flags, uint8_t why, const float pos[3], uint32_t area,
                            const char *who) {
    CoopFaunaGone g = {.area = area, .id = id, .species = species, .flags = flags, .why = why};
    memcpy(g.pos, pos, sizeof g.pos);
    bool ok = coop_fauna_gone_ok(&g) && coop_net_send_event(COOP_EV_FAUNA_GONE, &g, sizeof g);
    LOG("[coop] fauna: %s %s %s %08x at %.1f %.1f %.1f: %s\n", who, why == COOP_FAUNA_KILLED ? "killed" : "caught",
        coop_fauna_name(species), id, pos[0], pos[1], pos[2], ok ? "sent" : "NOT sent");
}

// ---- host
static float fauna_near_guest(const float p[3]) {  // distance to the nearest guest in the zone
    float best = 1e30f;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)
        if (fh.g[g].zone) {
            float d = fauna_d(p, fh.g[g].center);
            if (d < best) best = d;
        }
    return best;
}
static void fauna_host_placed_seen(uint64_t a, const char *name) {
    float p[3];
    if (fh.placed_n >= FAUNA_PLACED) return;
    fauna_dist(a, fauna_me_p, p);
    if (fauna_near_guest(p) > COOP_FAUNA_R + 8) return;
    FaunaK k = fauna_handle(a);
    for (int i = 0; i < fh.placed_n; i++)
        if (fh.placed[i].k.actor == a && fh.placed[i].k.unit_id == k.unit_id) return;
    if (fauna_ecosystem(a)) return;
    k.hash = actor_hash(fauna_cb_c, a);
    if (!k.hash) return;  // (made at run time, not in the pool: a quest animal or the like)
    fh.placed[fh.placed_n].k = k, fh.placed[fh.placed_n].species = (uint8_t)coop_fauna_species(name);
    fh.placed_n++;
}
static bool fauna_was_deleted(const FaunaK *k) {
    for (int i = 0; i < 16; i++)
        if (fh.deleted[i].actor == k->actor && fh.deleted[i].unit_id == k->unit_id) return true;
    return false;
}
static bool fauna_was_applied(uint32_t id, uint8_t flags, uint64_t now) {
    for (int i = 0; i < 16; i++)
        if (fh.applied[i].id == id && fh.applied[i].flags == flags && now < fh.applied[i].until) return true;
    return false;
}
// The host's candidates for every guest in the zone (once per tick): pool animals and placed ones near a zone's centre
static void fauna_host_collect(uint64_t now) {
    (void)now;
    fh.all_n = 0;
    uint64_t mgr = fauna_pool();
    int total = mgr ? FAUNA_POOL_SIZE : 0;
    for (int i = 0; i < total + fh.placed_n && fh.all_n < FAUNA_ALL; i++) {
        FaunaK k;
        uint8_t species, flags = 0;
        uint32_t id;
        if (i < total) {
            int s = fauna_pool_animal(mgr, i, &k);
            if (!s) continue;
            species = (uint8_t)s, id = k.unit_id;
        } else {
            k = fh.placed[i - total].k, species = fh.placed[i - total].species, id = k.hash, flags = COOP_FAUNA_PLACED;
            if (!fauna_alive(&k)) continue;
        }
        float p[3];
        if (!id || !(fauna_dist(k.actor, fauna_me_p, p) < 1e8f) || fauna_near_guest(p) > COOP_FAUNA_R - 0.5f ||
            !fauna_free(k.actor))
            continue;
        FaunaCand *o = &fh.all[fh.all_n++];
        o->k = k, o->id = id, o->species = species, o->flags = flags;
        memcpy(o->pos, p, sizeof p);
    }
}
// Guest gid's set: the host's COOP_FAUNA_MAX nearest small animals within COOP_FAUNA_R of it.
static void fauna_host_set_for(int gid, uint32_t here, uint64_t now) {
    FaunaGuest *gs = &fh.g[gid];
    float dt = gs->set_ns ? (float)((now - gs->set_ns) / 1e9) : 0;
    gs->set_ns = now;
    CoopFauna f = {.area = here};
    memcpy(f.center, gs->center, sizeof f.center);
    FaunaCand cand[COOP_FAUNA_MAX];
    int n = 0;
    for (int i = 0; i < fh.all_n; i++) {
        float d = fauna_d(fh.all[i].pos, gs->center);
        if (!(d <= COOP_FAUNA_R - 0.5f)) continue;
        int at = n < COOP_FAUNA_MAX ? n : COOP_FAUNA_MAX;
        while (at > 0 && cand[at - 1].d > d) at--;
        if (at >= COOP_FAUNA_MAX) continue;
        int last = n < COOP_FAUNA_MAX ? n : COOP_FAUNA_MAX - 1;
        memmove(&cand[at + 1], &cand[at], (size_t)(last - at) * sizeof cand[0]);
        cand[at] = fh.all[i], cand[at].d = d;
        if (n < COOP_FAUNA_MAX) n++;
    }
    uint8_t fled[COOP_FAUNA_MAX] = {0};
    for (int i = 0; i < n && dt > 0.05f && dt < 1.0f; i++)
        for (int j = 0; j < gs->listed_n; j++)
            if (gs->listed[j].id == cand[i].id && gs->listed[j].flags == cand[i].flags) {
                if (fauna_d(gs->listed[j].pos, cand[i].pos) > FAUNA_FLED_MPS * dt) fled[i] = COOP_FAUNA_FLED, gs->fled++;
                break;
            }
    gs->listed_n = 0;
    for (int i = 0; i < n; i++) {
        f.a[i] = (CoopFaunaAnimal){.id = cand[i].id, .species = cand[i].species, .flags = (uint8_t)(cand[i].flags | fled[i]),
                                   .yaw = fauna_yaw(cand[i].k.actor)};
        memcpy(f.a[i].pos, cand[i].pos, sizeof f.a[i].pos);
        FaunaListed *l = &gs->listed[gs->listed_n++];
        l->k = cand[i].k, l->id = cand[i].id, l->species = cand[i].species, l->flags = cand[i].flags;
        memcpy(l->pos, cand[i].pos, sizeof l->pos);
        l->life = (int32_t)LD32(cand[i].k.actor + ENEMY_LIFE);
    }
    f.count = (uint8_t)n;
    if (!coop_fauna_ok(&f)) return;
    coop_net_set_fauna_for(gid, &f);
    if (fauna_log_on() && !(gs->sent++ % 50))
        LOG("[coop] fauna: host set %u for guest %d: %d small animals near it (pool + %d placed watched), %u fled\n", gs->sent,
            gid, n, fh.placed_n, gs->fled);
}
static void fauna_host_frame(Cpu *c, uint64_t now, uint32_t here) {
    if (now < fh.next_ns) return;
    fh.next_ns = now + FAUNA_SEND_NS;
    uint32_t worlds = coop_net_world_players(1.0) & ~1u;
    bool any = false;
    // Caught / killed here since the last sets (gone next to our Link, or life 0): one event per animal.
    uint32_t told[COOP_FAUNA_MAX * 2];
    int told_n = 0, evs = 0;
    for (int gid = 1; gid < COOP_MAX_PLAYERS; gid++) {
        FaunaGuest *gs = &fh.g[gid];
        CoopState rs;
        double age = 99;
        bool peer = false;
        if (worlds & (1u << gid)) {
            coop_net_view(gid);
            peer = coop_net_get_remote(&rs, &age) && age < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here &&
                   isfinite(rs.pos[0]) && isfinite(rs.pos[1]) && isfinite(rs.pos[2]);
            coop_net_view(-1);
        }
        float apart = peer ? fauna_d(fauna_me_p, rs.pos) : 1e9f;
        bool zone = peer && apart <= (gs->zone ? FAUNA_ZONE_OFF : FAUNA_ZONE_ON);
        if (zone != gs->zone) {
            LOG("[coop] fauna: host zone %s for guest %d (%.0f m apart)\n", zone ? "on: our small animals are its" : "off", gid,
                peer ? apart : -1.0f);
            gs->zone = zone, gs->listed_n = 0;
        }
        if (!zone) continue;
        any = true;
        for (int i = 0; i < gs->listed_n; i++) {
            FaunaListed *l = &gs->listed[i];
            bool dup = false;
            for (int j = 0; j < told_n && !dup; j++) dup = told[j] == l->id;
            if (dup || fauna_was_applied(l->id, l->flags, now)) continue;
            bool alive = fauna_alive(&l->k);
            int32_t life = alive ? (int32_t)LD32(l->k.actor + ENEMY_LIFE) : 0;
            uint8_t why = !alive && !fauna_was_deleted(&l->k) && fauna_d(l->pos, fauna_me_p) <= FAUNA_CATCH_M ? COOP_FAUNA_CAUGHT
                          : alive && l->life > 0 && life <= 0                                                 ? COOP_FAUNA_KILLED
                                                                                                              : 0;
            if (!why || evs >= FAUNA_EV_PER_TICK) continue;
            fauna_send_gone(l->id, l->species, l->flags, why, l->pos, here, "host");
            evs++;
            if (told_n < (int)(sizeof told / sizeof *told)) told[told_n++] = l->id;
        }
        memcpy(gs->center, rs.pos, sizeof gs->center);
    }
    if (any != fh.zone) fh.zone = any, fh.placed_n = 0, fh.placed_ns = 0;
    if (!any) return;
    if (now - fh.placed_ns > FAUNA_SCAN_NS) {  // placed small animals near the guests
        fh.placed_ns = now;
        int keep = 0;
        for (int i = 0; i < fh.placed_n; i++)
            if (fauna_alive(&fh.placed[i].k)) fh.placed[keep++] = fh.placed[i];
        fh.placed_n = keep;
        fauna_cb_c = c;
        walk_actors(c, fauna_pa, fauna_want, fauna_host_placed_seen);
    }
    fauna_host_collect(now);
    for (int gid = 1; gid < COOP_MAX_PLAYERS; gid++)
        if (fh.g[gid].zone) fauna_host_set_for(gid, here, now);
}

// ---- guest
static bool fauna_tombed(uint32_t id, uint8_t flags, uint64_t now) {
    for (int i = 0; i < 64; i++)
        if (fg.tomb[i].id == id && fg.tomb[i].flags == flags && now < fg.tomb[i].until) return true;
    return false;
}
static void fauna_tomb(uint32_t id, uint8_t flags, uint64_t now) {
    fg.tomb[fg.tomb_next].id = id, fg.tomb[fg.tomb_next].flags = flags, fg.tomb[fg.tomb_next].until = now + 60000000000ull;
    fg.tomb_next = (fg.tomb_next + 1) % 64;
}
static void fauna_retire(Cpu *c, struct FaunaCopy *f) {
    if (f->spawned && fauna_alive(&f->k) && fauna_free(f->k.actor)) share_despawn(c, f->k.actor);
    if (f->id) fg.retired++;
    memset(f, 0, sizeof *f);
}
static void fauna_guest_placed_seen(uint64_t a, const char *name) {
    (void)name;
    float p[3];
    if (fg.placed_n >= FAUNA_PLACED || fauna_dist(a, fauna_me_p, p) > COOP_FAUNA_R + 12) return;
    FaunaK k = fauna_handle(a);
    for (int i = 0; i < fg.placed_n; i++)
        if (fg.placed[i].k.actor == a && fg.placed[i].k.unit_id == k.unit_id) return;
    for (int i = 0; i < FAUNA_COPIES; i++)
        if (fg.copies[i].id && fg.copies[i].spawned && fg.copies[i].k.actor == a) return;  // (our copy)
    if (fauna_ecosystem(a)) return;
    k.hash = actor_hash(fauna_cb_c, a);
    if (k.hash) fg.placed[fg.placed_n++].k = k;
}
static uint64_t fauna_guest_placed(uint32_t hash) {
    for (int i = 0; i < fg.placed_n; i++)
        if (fg.placed[i].k.hash == hash && fauna_alive(&fg.placed[i].k)) return fg.placed[i].k.actor;
    return 0;
}
// A copy (or our placed one) gone next to our Link or with life 0: caught / killed here, sent once (true).
static bool fauna_check_gone(struct FaunaCopy *cp, uint64_t now, uint32_t area) {
    if (cp->gone) return true;
    bool alive = fauna_alive(&cp->k);
    int32_t life = alive ? (int32_t)LD32(cp->k.actor + ENEMY_LIFE) : 0;
    uint8_t why = 0;
    if (!alive && cp->dist_me <= FAUNA_CATCH_M) why = COOP_FAUNA_CAUGHT;
    else if (alive && cp->life > 0 && life <= 0) why = COOP_FAUNA_KILLED;
    if (alive) cp->life = life;
    if (!why) return false;
    fauna_send_gone(cp->id, cp->species, cp->flags, why, cp->last, area, "guest");
    fauna_tomb(cp->id, cp->flags, now);
    cp->gone = true;
    return true;
}
// A copy that went away by itself (not caught): logged; one that keeps going is not made again for a while. The game
// removes a fresh copy of a species that is out of its time of day / weather (ActorInfo invalidTimes / invalidWeathers:
// fireflies outside the night, birds at night) while the host can still have such animals (made before the hour changed):
// two fresh copies of a species gone within 8 s each, and that species is not copied for 60 s.
static bool fauna_backed_off(uint32_t id, uint8_t species, uint64_t now) {
    if (species < 64 && now < fg.kind[species].until) return true;
    for (int i = 0; i < 32; i++)
        if (fg.backoff[i].id == id) return now < fg.backoff[i].until;
    return false;
}
static void fauna_vanished(struct FaunaCopy *cp, uint64_t now) {
    if (!cp->spawned) return;
    fg.vanished++;
    int b = -1;
    for (int i = 0; i < 32 && b < 0; i++)
        if (fg.backoff[i].id == cp->id) b = i;
    if (b < 0) {
        b = fg.backoff_next, fg.backoff_next = (fg.backoff_next + 1) % 32;
        fg.backoff[b].id = cp->id, fg.backoff[b].fails = 0;
    }
    uint8_t fails = ++fg.backoff[b].fails;
    bool kind_off = false;
    if (cp->species < 64 && now - cp->born_ns < FAUNA_FRESH_NS) {
        __typeof__(fg.kind[0]) *k = &fg.kind[cp->species];
        if (now - k->last > 60000000000ull) k->fails = 0;
        k->last = now;
        if (++k->fails >= 2) k->until = now + 60000000000ull, k->fails = 0, kind_off = true;
    }
    fg.backoff[b].until = fails >= 2 ? now + (fails >= 4 ? 60000000000ull : 15000000000ull) : 0;
    if (fg.vanished <= 30)
        LOG("[coop] fauna: copy %s %08x went away by itself after %.1f s, %.1f m from us (%u times)%s\n",
            coop_fauna_name(cp->species), cp->id, (double)(now - cp->born_ns) / 1e9, cp->dist_me, fails,
            kind_off ? ": this kind is not copied for 60 s (out of its time/weather here?)"
            : fails >= 2 ? ": not made again for a while" : "");
}
static void fauna_guest_off(Cpu *c, const char *why) {
    if (!fg.active) return;
    for (int i = 0; i < FAUNA_COPIES; i++)
        if (fg.copies[i].id) fauna_retire(c, &fg.copies[i]);
    LOG("[coop] fauna: guest zone off (%s): %u copies made, %u retired, %u own animals removed\n", why, fg.created, fg.retired,
        fg.suppressed);
    fg.active = false, fg.seq = 0, fg.placed_n = 0;
}
static void fauna_guest_frame(Cpu *c, uint64_t now, uint32_t area, const float me[3]) {
    CoopFauna f;
    double age = 99;
    uint32_t seq = 0;
    bool got = coop_net_remote_fauna(&f, &age, &seq);
    bool active = got && age < 1.5 && f.area == area && fauna_d(f.center, me) < 30;
    if (!active) {
        if (fg.active) fauna_guest_off(c, !got || age >= 1.5 ? "no host set" : f.area != area ? "other area" : "moved");
        return;
    }
    if (!fg.active) {
        LOG("[coop] fauna: guest zone on: the host's small animals are shown here, ours near us removed\n");
        fg.active = true, fg.created = fg.retired = fg.suppressed = fg.refused = 0;
        fg.log_ns = now;
    }
    bool hold = drops_hold();  // (an event, a menu, a load: nothing is made or removed now, the copies are still followed)
    if (seq != fg.seq) {       // a new host set
        fg.seq = seq;
        if (now - fg.placed_ns > FAUNA_SCAN_NS && !hold) {
            fg.placed_ns = now;
            int keep = 0;
            for (int i = 0; i < fg.placed_n; i++)
                if (fauna_alive(&fg.placed[i].k)) fg.placed[keep++] = fg.placed[i];
            fg.placed_n = keep;
            fauna_cb_c = c;
            walk_actors(c, fauna_pa, fauna_want, fauna_guest_placed_seen);
        }
        bool seen[FAUNA_COPIES] = {0};
        int made = 0;
        for (int i = 0; i < f.count; i++) {
            const CoopFaunaAnimal *a = &f.a[i];
            uint8_t af = a->flags & COOP_FAUNA_PLACED;  // (FLED is not part of who it is)
            if (fauna_tombed(a->id, af, now)) continue;
            struct FaunaCopy *cp = NULL, *free_slot = NULL;
            for (int j = 0; j < FAUNA_COPIES; j++) {
                if (fg.copies[j].id == a->id && fg.copies[j].flags == af) {
                    cp = &fg.copies[j], seen[j] = true;
                    break;
                }
                if (!fg.copies[j].id && !free_slot) free_slot = &fg.copies[j];
            }
            float yaw = a->yaw * (3.14159265f / 32767.0f);
            if (cp && fauna_check_gone(cp, now, area)) continue;
            if (cp && !fauna_alive(&cp->k)) {  // (ours went away without a catch: made / found again below)
                seen[cp - fg.copies] = false;
                fauna_vanished(cp, now);
                memset(cp, 0, sizeof *cp);
                free_slot = cp, cp = NULL;
            }
            if (!cp) {
                if (!free_slot) continue;
                uint64_t actor = 0;
                bool spawned = false;
                if (a->flags & COOP_FAUNA_PLACED) {
                    actor = fauna_guest_placed(a->id);
                } else if (made < 3 && !hold && spawn_turn() && !fauna_backed_off(a->id, a->species, now)) {
                    actor = spawn_now(c, coop_fauna_name(a->species), a->pos);
                    made++, spawned = true;
                    if (actor) fg.created++;
                    else fg.refused++;
                }
                if (!actor) continue;
                cp = free_slot;
                memset(cp, 0, sizeof *cp);
                cp->id = a->id, cp->species = a->species, cp->flags = af, cp->spawned = spawned;
                cp->k = fauna_handle(actor);
                if (a->flags & COOP_FAUNA_PLACED) cp->k.hash = a->id;
                cp->life = (int32_t)LD32(actor + ENEMY_LIFE);
                cp->dist_me = 999;  // (until the first follow step)
                memcpy(cp->target, a->pos, sizeof cp->target);
                cp->target_ns = cp->born_ns = now;
                seen[cp - fg.copies] = true;
            } else {
                float dt = (float)((now - cp->target_ns) / 1e9);
                for (int k = 0; k < 3; k++) {
                    float v = dt > 0.05f && dt < 1.0f ? (a->pos[k] - cp->target[k]) / dt : 0;
                    cp->vel[k] = v > 20 ? 20 : v < -20 ? -20 : v;
                }
                memcpy(cp->target, a->pos, sizeof cp->target);
                cp->target_ns = now;
            }
            cp->yaw = yaw, cp->missing = 0, cp->fled = (a->flags & COOP_FAUNA_FLED) != 0;
        }
        for (int j = 0; j < FAUNA_COPIES; j++) {  // gone from the host's set (gone there, or out of range)
            struct FaunaCopy *cp = &fg.copies[j];
            if (!cp->id || seen[j]) continue;
            if (cp->gone || ++cp->missing >= 3) fauna_retire(c, cp);
        }
    }
    // Our own ecosystem small animals near us: the host's are shown instead (twice a second).
    if (now - fg.suppress_ns > 500000000ull && !hold) {
        fg.suppress_ns = now;
        uint64_t mgr = fauna_pool();
        for (int i = 0; mgr && i < FAUNA_POOL_SIZE; i++) {
            FaunaK k;
            float p[3];
            if (!fauna_pool_animal(mgr, i, &k) || fauna_dist(k.actor, me, p) > COOP_FAUNA_R || !fauna_free(k.actor)) continue;
            bool copy = false;
            for (int j = 0; j < FAUNA_COPIES && !copy; j++) copy = fg.copies[j].id && fg.copies[j].k.actor == k.actor;
            if (!copy && share_despawn(c, k.actor)) fg.suppressed++;
        }
    }
    // Caught / killed here (every 100 ms): a copy gone next to our Link, or its life 0. Then each copy follows: where the
    // host's animal should be now; a drift beyond the kind's slack is pulled in (snapped when far).
    bool check = now - fg.check_ns > 100000000ull;
    if (check) fg.check_ns = now;
    for (int j = 0; j < FAUNA_COPIES; j++) {
        struct FaunaCopy *cp = &fg.copies[j];
        if (!cp->id || cp->gone || (check && fauna_check_gone(cp, now, area))) continue;
        if (!fauna_alive(&cp->k)) continue;
        float cur[3];
        cp->dist_me = fauna_dist(cp->k.actor, me, cur);
        if (cp->dist_me > 1e8f) continue;
        memcpy(cp->last, cur, sizeof cur);
        if (!fauna_free(cp->k.actor)) continue;
        float lead = (float)((now - cp->target_ns) / 1e9);
        if (lead > 0.4f) lead = 0.4f;
        float to[3];
        for (int k = 0; k < 3; k++) to[k] = cp->target[k] + cp->vel[k] * lead;
        const char *nm = coop_fauna_name(cp->species);
        float slack = !strncmp(nm, "Animal_Insect_", 14) || !strncmp(nm, "Animal_Fish_", 12) ? 1.0f : 2.0f;
        if (cp->fled) slack = 0.5f;
        float d = fauna_d(cur, to);
        if (d <= slack) continue;
        float step = d > 12 ? 1.0f : cp->fled ? 0.5f : 0.2f;
        float p[3];
        for (int k = 0; k < 3; k++) p[k] = cur[k] + (to[k] - cur[k]) * step;
        fauna_move(c, cp->k.actor, p, cp->yaw);
    }
    if (fauna_log_on() && now - fg.log_ns > 10000000000ull) {
        fg.log_ns = now;
        int live = 0;
        for (int j = 0; j < FAUNA_COPIES; j++) live += fg.copies[j].id && fauna_alive(&fg.copies[j].k);
        LOG("[coop] fauna: guest: host lists %d, %d followed here (%u made, %u refused, %u retired), %u own removed\n",
            f.count, live, fg.created, fg.refused, fg.retired, fg.suppressed);
    }
}

// ---- EV 26 (COOP_EV_FAUNA_GONE) from the other game (coop_share.inc's event loop, game thread)
static struct { uint64_t actor; uint32_t hash; } fauna_hit;
static void fauna_find_seen(uint64_t a, const char *name) {
    (void)name;
    if (!fauna_hit.actor && actor_hash(fauna_cb_c, a) == fauna_hit.hash) fauna_hit.actor = a;
}
// A placed animal by HashId: the lists first, then (at most twice a second) a walk of the world
static uint64_t fauna_find_placed(Cpu *c, uint32_t hash, uint64_t now) {
    if (coop_net_is_host()) {
        for (int i = 0; i < fh.placed_n; i++)
            if (fh.placed[i].k.hash == hash && fauna_alive(&fh.placed[i].k)) return fh.placed[i].k.actor;
    } else {
        uint64_t a = fauna_guest_placed(hash);
        if (a) return a;
    }
    if (now - fauna_walk_ns < 500000000ull) return 0;
    fauna_walk_ns = now;
    fauna_hit.actor = 0, fauna_hit.hash = hash, fauna_cb_c = c;
    walk_actors(c, fauna_pa, fauna_want, fauna_find_seen);
    return fauna_hit.actor;
}
static void fauna_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    if (type != COOP_EV_FAUNA_GONE || !fauna_on() || len != (int)sizeof(CoopFaunaGone) || !share_in_world() || load_on ||
        !cop_g.ok || !enemies_ready())
        return;
    CoopFaunaGone g;
    memcpy(&g, data, sizeof g);
    if (!coop_fauna_gone_ok(&g) || g.area != local_area()) return;
    const char *name = coop_fauna_name(g.species);
    uint64_t now = plat_now_ns(), a = 0;
    if (coop_net_is_host()) {
        if (origin <= 0 || origin >= COOP_MAX_PLAYERS || !fh.g[origin].zone) return;  // (a guest in the zone)
        for (int gid = 1; gid < COOP_MAX_PLAYERS && !a; gid++)
            for (int i = 0; i < fh.g[gid].listed_n && !a; i++) {
                FaunaListed *l = &fh.g[gid].listed[i];
                if (l->id == g.id && l->flags == g.flags && fauna_alive(&l->k)) a = l->k.actor;
            }
        if (!a && !(g.flags & COOP_FAUNA_PLACED)) {
            uint64_t mgr = fauna_pool();
            for (int i = 0; mgr && i < FAUNA_POOL_SIZE && !a; i++) {
                FaunaK k;
                if (fauna_pool_animal(mgr, i, &k) == g.species && k.unit_id == g.id) a = k.actor;
            }
        }
        if (!a && (g.flags & COOP_FAUNA_PLACED)) a = fauna_find_placed(c, g.id, now);
        if (a && fauna_species_of(a) != g.species) a = 0;
        if (a) {
            fh.deleted[fh.deleted_next].actor = a, fh.deleted[fh.deleted_next].unit_id = LD32(a + PROC_ID);
            fh.deleted_next = (fh.deleted_next + 1) % 16;
            fh.applied[fh.applied_next].id = g.id, fh.applied[fh.applied_next].flags = g.flags;
            fh.applied[fh.applied_next].until = now + 5000000000ull;
            fh.applied_next = (fh.applied_next + 1) % 16;
        }
    } else {  // (from the host, or another guest's catch the host passes on: ids are the host's either way)
        if (origin < 0 || origin >= COOP_MAX_PLAYERS || coop_net_partner_id() != 0) return;
        fauna_tomb(g.id, g.flags, now);
        for (int j = 0; j < FAUNA_COPIES; j++) {
            struct FaunaCopy *cp = &fg.copies[j];
            if (cp->id != g.id || cp->flags != g.flags) continue;
            if (fauna_alive(&cp->k)) a = cp->k.actor;
            memset(cp, 0, sizeof *cp);
        }
        if (!a && (g.flags & COOP_FAUNA_PLACED)) a = fauna_find_placed(c, g.id, now);
        if (a && fauna_species_of(a) != g.species) a = 0;
    }
    bool gone = a && fauna_free(a) && fauna_take_out(c, a, g.why, now);
    LOG("[coop] fauna: %s %08x %s by the other player: %s here\n", name, g.id, g.why == COOP_FAUNA_KILLED ? "killed" : "caught",
        gone ? "taken out" : a ? "removal FAILED" : "not found");
}

// ---- every frame (net_frame, game thread)
static void fauna_forget(void) {  // the actors are gone (a load, an area change, the title screen): nothing is touched
    memset(&fh, 0, sizeof fh);
    memset(&fg, 0, sizeof fg);
    memset(fauna_kills, 0, sizeof fauna_kills);
}
static void fauna_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    if (!fauna_on() || !enemies_ready() || !objects_code()) return;
    uint64_t now = plat_now_ns();
    uint32_t here = 0;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != fauna_gen) fauna_gen = cop_g.gen, fauna_forget();
    if (!ok || load_on) return;
    memcpy(fauna_me_p, me, sizeof fauna_me_p);
    fauna_pa = LD64(pinfo + PINFO_PLAYER);
    fauna_kills_frame(c, now);
    if (coop_net_is_host()) fauna_host_frame(c, now, here);
    else if (coop_net_partner_id() == 0) fauna_guest_frame(c, now, here, me);
    else fauna_guest_off(c, "not the world partner");
}

RT_ON_RESET(coop_fauna_reset) {
    fauna_forget();
    fauna_gen = 0;
    fauna_walk_ns = 0;
}
