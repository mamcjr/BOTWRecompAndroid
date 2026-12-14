// Part of runtime/coop.c (included there, same translation unit; after coop_enemies.inc, coop_foes.inc and coop_drops.inc):
// what an enemy holds, the same in every game (WEAPONSYNC), and where a weapon that fell out of its hand lies (EWLOOSE).
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/enemyweapon.inc (Co-op 0.6.3.2, PC protocol 126). The wire is coop_net.h's
// COOP_EV_ENEMY_WEAPON (47) and COOP_EV_ENEMY_WEAPON_REST (55): the same numbers and layouts as the PC's.
//
// Why: each game runs its own pickups; a Bokoblin that took a bow off a log in one game fought with "NoWeaponAttack" in the
// other once it changed hands. And a weapon can fall out of an enemy's hand while its slot still names it (the game keeps
// the link while it lies there): each game's physics then puts it somewhere else.
// Facts (1.9.0; the reference's probe and Ghidra):
//  - an enemy's equipment list: a pointer at actor+0xc40 to links {proc unit, id} of 0x10 bytes, one per slot (count at
//    +0xc38). Slot 0 is the weapon in hand (a sword or a bow), slot 1 the shield.
//  - the map's EquipItem1..6 are made with 0x700121c960(name, actor matrix (actor+0x398), heap, w3 0/1, 0, w5 -1, x6 params
//    or 0, s0 = float at actor+0x418) - it returns the actor - and equipped with vtable slot 0x520 (0x700057d864 in every
//    enemy vtable seen: attach, then the link written to the list above).
// WEAPONSYNC: the game that runs an enemy (e->mine, not following) sends what slots 0-1 hold when it changes ("" when the
// weapon it had sent was dropped) and again when the other game newly has it loaded (COOP_ENEMY_LOADED). The other game gives
// its following copy the same weapon the way the map's equipment is given: its own weapon in that slot deleted first (a
// frame apart), then the named one made and equipped. A dropped weapon is deleted from the copy only when it is the one last
// received for that slot. The game that runs an enemy also gives it a weapon received for an empty slot after its own last
// send (ours wins otherwise: the enemy took a weapon in the other game while it was not loaded here). Events for an enemy not
// attached yet wait in a small list. CAMPCRASH: a weapon is given only to an enemy that is alive, set up (life > 1 or a
// body) and has the params (+0x570) and the equipment list - the equip call crashed the host on an enemy still in the game's
// dormant first step.
// EWLOOSE: the game that runs the enemy sends where its loose slot-0 weapon lies once it is still (0.5 s; again when it
// moved 0.3 m) and when it is back in the hand (REST). A held weapon sits on the hand bone (Weapon_R / Weapon_L); over 0.5 m
// from both it is loose. The other game puts its own loose copy there (RigidBody setTransform); when its copy's weapon lies
// loose but the owner's is held (or nothing was said), the copy's weapon is carried on its hand bone every frame
// (ew_hold_frame; equipping it again binds twice and crashed the game at the next knock-out). The game may unlink a carried
// weapon: the orphan is deleted (or put where the owner's lies) and, with the copy's slot empty for 1 s while the owner's
// holds one, WEAPONSYNC gives it anew.
// WEAPONTAKE: a sent weapon that the enemy picked up off a stand, a log or the ground carries `taken` (the placed weapon's
// map HashId). The other game removes its own placed one (ew_gone, scanned once a second; also when that area loads later)
// unless one of its enemies holds it. Its "MainField_<name>_<HashId>" flag is turned on first and kept in coop_share.inc's
// applied[] so it is not sent back as our pick-up (the reference's split: the other game then removed the weapon in its
// enemy's hand, both copies unarmed). The reference's removal is 0x7001524598 (the natural death); here it is the game's own
// delete, as our share removes a placed weapon the other player picked up: the flag keeps it from being made again.
// Limits: run-time enemies and animals are left alone (the reference also gave its extra enemies weapons: not here). Slots
// 2-5 are not synced. An owner's enemy that drops while the copy keeps it
// in its hand: the copy keeps it. The reference's dev parts (ewnear, ewtrace, ewdormant, EWREARM modes 1 / 2, lo_new) are left out.
// Nothing is created or deleted while a load, an event or a menu is on (drops_hold).
// Switches (=1 turns off): LARECOMP_COOP_NO_WEAPONSYNC (both sides: nothing sent, received weapons ignored),
// LARECOMP_COOP_NO_WEAPONTAKE (the placed weapon's id is neither sent nor removed when received; the owner's-slot-empty
// take-over is off),
// LARECOMP_COOP_NO_EWLOOSE, LARECOMP_COOP_NO_EWREADY (no readiness check: only to reproduce the crash).
#define EW_SLOTS 2
#define EW_LIST 0xc40
#define EW_LIST_N 0xc38
#define EW_CREATE_ARG 0x418
#define EW_VT_EQUIP 0x520
#define A_CREATE_WEAPON 0x700121c960ull
#define A_EQUIP_WEAPON 0x700057d864ull
#define A_RB_SET_ANGVEL 0x70012d32a8ull  // f(rb, const float v[3])
#define EW_SCAN_NS 250000000ull
#define EW_RETRY_NS 2000000000ull
#define EW_DELETE_WAIT_NS 300000000ull
#define EW_TRIES 3
static bool weaponsync_on(void) { static int off = -1; return !env_off_once("LARECOMP_COOP_NO_WEAPONSYNC", &off); }
static bool weapontake_on(void) { static int off = -1; return !env_off_once("LARECOMP_COOP_NO_WEAPONTAKE", &off); }
static bool ewloose_on(void) { static int off = -1; return !env_off_once("LARECOMP_COOP_NO_EWLOOSE", &off); }
static bool ewready_on(void) { static int off = -1; return !env_off_once("LARECOMP_COOP_NO_EWREADY", &off); }
static struct EwState {
    uint32_t hash;                   // the enemy this entry is for (0: unused; enemies[i] may be reused)
    char sent[EW_SLOTS][32];         // we run it: what we sent last for each slot
    uint64_t sent_ns[EW_SLOTS];      // ... when (a weapon received after it fills our empty slot)
    uint64_t want_ns[EW_SLOTS];      // ... when the other game's last weapon for that slot came
    bool sent_any[EW_SLOTS];         // ... a weapon was sent for that slot (so an empty slot is sent as a drop)
    bool peer_loaded;                // the other game had it loaded at the last look
    char want[EW_SLOTS][32];         // we follow it: what the other game says the slot holds
    char prev_want[EW_SLOTS][32];    // ... the weapon received before (a drop deletes only that one)
    bool want_set[EW_SLOTS];         // ... something received not applied yet
    uint64_t next_ns[EW_SLOTS];      // ... no new step before this
    int tries[EW_SLOTS];
    uint64_t wait_actor;             // (CAMPCRASH) the actor last logged as not ready yet (told once per copy)
    // (EWLOOSE) slot 0's weapon out of the hand. We run it: where it lay still, what we sent.
    float lo_last[3], lo_sent_p[3];
    uint64_t lo_still_ns;
    bool lo_sent;
    // ... we follow it: what the other game said (lying at lo_pos / held), and our own copy's state
    bool lo_have, lo_held, lo_told;
    char lo_name[32];
    float lo_pos[3], lo_rot[4];
    uint64_t lo_ns, lo_loose_ns, lo_fix_ns, lo_rearm_ns;
    uint64_t lo_hold;                // ... our copy's loose weapon, kept on its hand bone every frame (0: none)
    uint64_t lo_empty_ns;            // ... since when our copy's slot 0 is empty while the owner's holds one
    uint64_t lo_ground;              // ... our copy's weapon that left its slot, lying where the owner's lies (0: none)
    uint32_t lo_ground_id;
    uint32_t lo_hold_id;
} ew[ENEMY_TABLE];
static struct { uint32_t hash; uint8_t slot; char name[32]; } ew_pending[32];  // (received before it was attached)
static uint64_t ew_mem;  // guest memory for the weapon's name (reset on reboot)
// (WEAPONTAKE) placed weapons the other game's enemies picked up, to remove here when they are (the oldest goes when full)
#define EW_GONE_MAX 32
#define EW_GONE_SCAN_NS 1000000000ull
static uint32_t ew_gone[EW_GONE_MAX];
static int ew_gone_n;

// (coop_reset: the game rebooted: guest memory and actors are gone)
static void eweapon_reset(void) {
    memset(ew, 0, sizeof ew), memset(ew_pending, 0, sizeof ew_pending);
    ew_mem = 0;
    ew_gone_n = 0;
}
static struct EwState *ew_of(int i) {
    struct EwState *s = &ew[i];
    if (s->hash != enemies[i].hash) memset(s, 0, sizeof *s), s->hash = enemies[i].hash;
    return s;
}
// Past the game's dormant first step (life 1, no body)
static bool ew_set_up(uint64_t a) {
    int32_t l = (int32_t)LD32(a + ENEMY_LIFE);
    return l > 1 || enemy_body(a) != 0;
}
// The weapon in an enemy's equipment slot k (0: none) and its name.
static uint64_t ew_weapon(uint64_t a, int k, char *name, size_t cap) {
    name[0] = 0;
    uint64_t list = LD64(a + EW_LIST);
    uint32_t n = LD32(a + EW_LIST_N);
    if (!in_window(list) || !in_window(list + 0x100) || (uint32_t)k >= n || n > 16) return 0;
    uint64_t unit = LD64(list + (uint64_t)k * 0x10);
    uint32_t id = LD32(list + (uint64_t)k * 0x10 + 8);
    if (!in_window(unit) || LD32(unit + UNIT_ID) != id) return 0;
    uint64_t w = LD64(unit + UNIT_ACTOR);
    if (!in_window(w) || LD32(w + PROC_ID) != id || LD8(w + PROC_STATE) == 3) return 0;
    const char *s = (const char *)(uintptr_t)(w + 0x1c);
    if (strncmp(s, "Weapon_", 7) || strnlen(s, 32) >= 32) return 0;
    snprintf(name, cap, "%s", s);
    return w;
}
static void ew_delete(Cpu *c, uint64_t w) { despawn_now(c, w); }
static const char *ew_not_ready(uint64_t a) {  // (NULL: ready)
    uint64_t prm = LD64(a + 0x570), list = LD64(a + EW_LIST);
    uint32_t n = LD32(a + EW_LIST_N);
    return LD8(a + PROC_STATE) == 3 ? "being deleted" : !ew_set_up(a) ? "not set up (dormant)"
           : !in_window(prm) ? "no params (+0x570)" : !in_window(list) || !n || n > 16 ? "no equipment list" : NULL;
}
static bool ew_ready(uint64_t a, char *why, size_t cap) {
    const char *r = ewready_on() ? ew_not_ready(a) : NULL;
    if (why) snprintf(why, cap, "%s", r ? r : "");
    return !r;
}
static bool ew_equip(Cpu *c, uint64_t a, int k, uint64_t w) {
    Cpu saved = *c;
    c->x[0] = a; c->x[1] = (uint64_t)k; c->x[2] = w; c->x[3] = 0; c->x[4] = 0;
    guest_call(c, G(A_EQUIP_WEAPON));
    bool ok = c->x[0] & 1;
    *c = saved;
    return ok;
}
// Make the weapon (not equipped yet); 0: not made.
static uint64_t ew_create(Cpu *c, uint64_t a, int k, const char *name) {
    uint64_t vt = LD64(a), hs = LD64(G(A_HEAPS_SLOT)), hp = in_window(hs) ? LD64(hs) : 0, heap = in_window(hp) ? LD64(hp + 0x28) : 0;
    const char *nr = ew_not_ready(a);  // (CAMPCRASH)
    if (nr && ewready_on()) return 0;
    if (nr) LOG("[coop] weaponsync: EWREADY off: %llx not ready (%s), given anyway\n", (unsigned long long)a, nr);
    if (LD32(G(A_CREATE_WEAPON)) != 0xd10543ffu || LD32(G(A_EQUIP_WEAPON)) != 0xa9bc7bfdu) return 0;  // (not 1.9.0)
    if (!in_window(vt) || LD64(vt + EW_VT_EQUIP) != G(A_EQUIP_WEAPON) || !in_window(heap)) return 0;
    if (!ew_mem) ew_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!ew_mem || strlen(name) >= 0x30) return 0;
    memset((void *)(uintptr_t)ew_mem, 0, 0x40);
    memcpy((void *)(uintptr_t)ew_mem, name, strlen(name));
    Cpu saved = *c;
    uint32_t f = LD32(a + EW_CREATE_ARG);  // float arg (s0), as the game's own call loads it
    memset(&c->v[0], 0, 16); memcpy(&c->v[0], &f, 4);
    c->x[0] = ew_mem; c->x[1] = a + ACTOR_MTX; c->x[2] = heap; c->x[3] = k == 0;
    c->x[4] = 0; c->x[5] = 0xffffffffull; c->x[6] = 0; c->x[7] = 0;  // x6 = optional params (none)
    guest_call(c, G(A_CREATE_WEAPON));
    uint64_t w = c->x[0];
    *c = saved;
    return in_window(w) ? w : 0;
}
// Give enemy a weapon by name in slot k, as its map equipment is given. false: not given.
static bool ew_give(Cpu *c, uint64_t a, int k, const char *name) {
    uint64_t w = ew_create(c, a, k, name);
    if (!w) return false;
    bool ok = ew_equip(c, a, k, w);
    if (!ok) ew_delete(c, w);
    return ok;
}

// COOP_EV_ENEMY_WEAPON: what the other game's enemy holds now.
static void ew_gone_add(uint32_t h) {
    if (!h || !weapontake_on()) return;
    for (int i = 0; i < ew_gone_n; i++) if (ew_gone[i] == h) return;
    if (ew_gone_n == EW_GONE_MAX) memmove(ew_gone, ew_gone + 1, sizeof ew_gone - sizeof ew_gone[0]), ew_gone_n--;
    ew_gone[ew_gone_n++] = h;
}
static void ew_take(int i, int slot, const char *name) {
    struct EwState *s = ew_of(i);
    if (!strcmp(s->want[slot], name) && !s->want_set[slot]) return;
    s->want_ns[slot] = plat_now_ns();
    if (s->want[slot][0]) snprintf(s->prev_want[slot], sizeof s->prev_want[slot], "%s", s->want[slot]);
    snprintf(s->want[slot], sizeof s->want[slot], "%s", name);
    s->want_set[slot] = true, s->next_ns[slot] = 0, s->tries[slot] = 0;
}
static void enemyweapon_event(const uint8_t *data, int len) {
    CoopEnemyWeapon e;
    if (len != (int)sizeof e) return;
    memcpy(&e, data, sizeof e);
    if (!coop_enemy_weapon_ok(&e)) { LOG("[coop] weaponsync: a bad event dropped\n"); return; }
    if (!weaponsync_on()) return;
    ew_gone_add(e.taken);
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].hash == e.hash) {
            ew_take(i, e.slot, e.name);
            LOG("[coop] weaponsync: %s %u slot %d holds %s in the other game\n", enemies[i].name, e.hash, e.slot,
                e.name[0] ? e.name : "nothing (dropped)");
            return;
        }
    int k = 0;  // (not attached here yet: kept for when it is; the oldest goes when full)
    while (k < 32 && ew_pending[k].hash && !(ew_pending[k].hash == e.hash && ew_pending[k].slot == e.slot)) k++;
    if (k == 32) memmove(ew_pending, ew_pending + 1, sizeof ew_pending - sizeof ew_pending[0]), k = 31;
    ew_pending[k].hash = e.hash, ew_pending[k].slot = e.slot;
    snprintf(ew_pending[k].name, sizeof ew_pending[k].name, "%s", e.name);
}

static void ew_send(struct Enemy *e, struct EwState *s, int k, const char *name, uint32_t taken) {
    CoopEnemyWeapon ev = {0};
    ev.hash = e->hash, ev.slot = (uint8_t)k;
    memcpy(ev.name, name, strlen(name));
    ev.taken = name[0] && weapontake_on() && taken != e->hash ? taken : 0;
    if (!coop_net_send_event(COOP_EV_ENEMY_WEAPON, &ev, sizeof ev)) return;  // (queue full: next scan)
    snprintf(s->sent[k], sizeof s->sent[k], "%s", name);
    s->sent_ns[k] = plat_now_ns();
    if (name[0]) s->sent_any[k] = true;
    char tk[40] = "";
    if (ev.taken) snprintf(tk, sizeof tk, ", picked up placed %u", ev.taken);
    LOG("[coop] weaponsync: %s %u slot %d: %s (sent%s)\n", e->name, e->hash, k, name[0] ? name : "dropped", tk);
}
// Whether one of our enemies holds weapon w.
static bool ew_held(uint64_t w) {
    char n[32];
    for (int i = 0; i < enemy_count; i++)
        for (int k = 0; enemies[i].actor && k < EW_SLOTS; k++)
            if (ew_weapon(enemies[i].actor, k, n, sizeof n) == w) return true;
    return false;
}
// (WEAPONTAKE) Our placed weapons the other game's enemies picked up: removed here (see the top). The walk only collects;
// the removals come after it.
static struct { uint64_t a[EW_GONE_MAX]; int k[EW_GONE_MAX]; char name[EW_GONE_MAX][32]; int n; } ew_gone_scan;
static Cpu *ew_gone_c;  // (walk_actors passes none)
static int ew_gone_want(const char *n) { return !strncmp(n, "Weapon_", 7) && strlen(n) < 32 ? 0 : -1; }
static void ew_gone_seen(uint64_t a, const char *name) {
    if (ew_gone_scan.n == EW_GONE_MAX) return;
    uint32_t h = actor_hash(ew_gone_c, a);
    for (int i = 0; h && i < ew_gone_n; i++)
        if (ew_gone[i] == h) {
            int j = ew_gone_scan.n++;
            ew_gone_scan.a[j] = a, ew_gone_scan.k[j] = i;
            snprintf(ew_gone_scan.name[j], sizeof ew_gone_scan.name[j], "%s", name);
            return;
        }
}
static void ew_gone_frame(Cpu *c, uint64_t now) {
    static uint64_t scan_ns;
    if (!ew_gone_n || now < scan_ns || !share_in_world()) return;  // (not in the first seconds after a load)
    scan_ns = now + EW_GONE_SCAN_NS;
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    if (!in_window(pinfo)) return;
    memset(&ew_gone_scan, 0, sizeof ew_gone_scan);
    ew_gone_c = c;
    walk_actors(c, LD64(pinfo + PINFO_PLAYER), ew_gone_want, ew_gone_seen);
    bool drop[EW_GONE_MAX] = {0};
    for (int j = 0; j < ew_gone_scan.n; j++) {
        uint64_t a = ew_gone_scan.a[j];
        uint32_t h = ew_gone[ew_gone_scan.k[j]];
        const char *name = ew_gone_scan.name[j];
        drop[ew_gone_scan.k[j]] = true;
        if (ew_held(a)) {  // (one of ours took it here too: it stays theirs; told once)
            LOG("[coop] weapontake: placed %s %u, picked up in the other game, is held here too: kept\n", name, h);
            continue;
        }
        char fl[96];
        snprintf(fl, sizeof fl, "MainField_%s_%u", name, h);
        bool flag = gdt_get_bool(fl) == 0;  // (-1: no such flag, e.g. not on the main field: only the actor goes)
        if (flag) {
            gdt_set_bool(c, fl, true);
            applied[applied_next].crc = crc_of(fl), applied[applied_next].at_ns = now;  // (theirs: not sent back)
            applied_next = (applied_next + 1) % 64;
        }
        bool ok = share_despawn(c, a);
        LOG("[coop] weapontake: placed %s %u, picked up in the other game, removed here: %s%s\n", name, h,
            ok ? "ok" : "FAILED", flag ? " (its flag on)" : " (no flag)");
    }
    int n = 0;
    for (int i = 0; i < ew_gone_n; i++) if (!drop[i]) ew_gone[n++] = ew_gone[i];
    ew_gone_n = n;
}

// ---- EWLOOSE
#define EWLOOSE_M 0.5f
#define EWLOOSE_STILL_M 0.03f
#define EWLOOSE_FIX_M 0.3f
#define EWLOOSE_STILL_NS 500000000ull
#define EWLOOSE_REARM_NS 600000000ull
#define EWLOOSE_HELD_NS 300000000ull
#define EWLOOSE_KEEP_NS 60000000000ull
#define EWLOOSE_EMPTY_NS 1000000000ull
// How far weapon w is from enemy a's hand bones (the nearer one); -1: no bone found.
static float ew_hand_dist(Cpu *c, uint64_t a, uint64_t w) {
    const float *wm = (const float *)(uintptr_t)(w + ACTOR_MTX);
    float best = -1, hb[12];
    static const char *const bones[] = {"Weapon_R", "Weapon_L"};
    for (int i = 0; i < 2; i++) {
        if (!bone_matrix(c, a, bones[i], hb)) continue;
        float dx = wm[3] - hb[3], dy = wm[7] - hb[7], dz = wm[11] - hb[11], d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (best < 0 || d < best) best = d;
    }
    return best;
}
static void ew_rb_angvel(Cpu *c, uint64_t rb, const float v[3]) {
    if (!obj_scratch()) return;
    memcpy((void *)(uintptr_t)(obj_mem + 0x70), v, 12);
    Cpu saved = *c;
    c->x[0] = rb, c->x[1] = obj_mem + 0x70;
    guest_call(c, G(A_RB_SET_ANGVEL));
    *c = saved;
}
// Weapon w to matrix m (at rest: its body, else the actor matrix)
static void ew_put_mtx(Cpu *c, uint64_t w, const float m[12]) {
    static const float zero[3] = {0, 0, 0};
    uint64_t rb = objects_code() ? obj_actor_rb(w) : 0;
    if (rb) {
        obj_rb_transform(c, rb, m);
        obj_rb_linvel(c, rb, zero);
        ew_rb_angvel(c, rb, zero);
    } else {
        memcpy((void *)(uintptr_t)(w + ACTOR_MTX), m, 12 * sizeof(float));
    }
}
static void ew_place(Cpu *c, uint64_t w, const float pos[3], const float rot[4]) {
    float m[12];
    obj_quat_mtx(rot, pos, m);
    ew_put_mtx(c, w, m);
}
static bool ew_alive(uint64_t w, uint32_t id) { return in_window(w) && LD32(w + PROC_ID) == id && LD8(w + PROC_STATE) != 3; }
static void ewloose_event(const uint8_t *data, int len) {
    CoopEnemyWeaponRest e;
    if (len != (int)sizeof e) return;
    memcpy(&e, data, sizeof e);
    if (!coop_enemy_weapon_rest_ok(&e)) { LOG("[coop] ewloose: a bad event dropped\n"); return; }
    if (!weaponsync_on() || !ewloose_on()) return;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].hash == e.hash) {
            struct EwState *s = ew_of(i);
            s->lo_have = true, s->lo_held = e.held, s->lo_ns = plat_now_ns(), s->lo_told = false, s->lo_fix_ns = 0;
            snprintf(s->lo_name, sizeof s->lo_name, "%s", e.name);
            memcpy(s->lo_pos, e.pos, sizeof s->lo_pos), memcpy(s->lo_rot, e.rot, sizeof s->lo_rot);
            if (e.held) LOG("[coop] ewloose: %s %u's %s is back in its hand in the other game\n", enemies[i].name, e.hash, e.name);
            else LOG("[coop] ewloose: %s %u's %s lies at %.2f %.2f %.2f in the other game\n", enemies[i].name, e.hash, e.name,
                     e.pos[0], e.pos[1], e.pos[2]);
            return;
        }
}
static void ewloose_send(struct Enemy *e, struct EwState *s, const char *name, bool held, const float p[3], const float q[4]) {
    CoopEnemyWeaponRest ev = {0};
    ev.hash = e->hash, ev.held = held;
    memcpy(ev.name, name, strlen(name));
    if (!held) memcpy(ev.pos, p, sizeof ev.pos), memcpy(ev.rot, q, sizeof ev.rot);
    if (!coop_enemy_weapon_rest_ok(&ev) || !coop_net_send_event(COOP_EV_ENEMY_WEAPON_REST, &ev, sizeof ev)) return;
    s->lo_sent = !held;
    if (!held) memcpy(s->lo_sent_p, p, sizeof s->lo_sent_p);
    if (held) LOG("[coop] ewloose: %s %u's %s is back in its hand: sent\n", e->name, e->hash, name);
    else LOG("[coop] ewloose: %s %u's %s fell out of its hand, lies at %.2f %.2f %.2f: sent\n", e->name, e->hash, name,
             p[0], p[1], p[2]);
}
// We run enemy e: watch its slot-0 weapon w (name nm).
static void ewloose_owner(Cpu *c, struct Enemy *e, struct EwState *s, uint64_t w, const char *nm, uint64_t now) {
    if (!w) { s->lo_sent = false, s->lo_still_ns = 0; return; }
    const float *wm = (const float *)(uintptr_t)(w + ACTOR_MTX);
    float p[3] = {wm[3], wm[7], wm[11]}, hd = ew_hand_dist(c, e->actor, w);
    bool still = obj_dist(p, s->lo_last) < EWLOOSE_STILL_M;
    memcpy(s->lo_last, p, sizeof p);
    if (!still) s->lo_still_ns = 0;
    else if (!s->lo_still_ns) s->lo_still_ns = now;
    if (hd < 0) return;  // (no hand bone: nothing to tell)
    if (hd <= EWLOOSE_M) {
        if (s->lo_sent) ewloose_send(e, s, nm, true, NULL, NULL);
        return;
    }
    if (!s->lo_still_ns || now - s->lo_still_ns < EWLOOSE_STILL_NS) return;
    if (s->lo_sent && obj_dist(p, s->lo_sent_p) <= EWLOOSE_FIX_M) return;
    float q[4];
    npc_mtx_quat(wm, q);
    ewloose_send(e, s, nm, false, p, q);
}
// We follow enemy e: our copy's slot-0 weapon w (name nm). true: we deleted it (the WEAPONSYNC step gives it anew).
// (The reference's return is only true in its dev rearm modes: here always false.)
static void ewloose_follower(Cpu *c, struct Enemy *e, struct EwState *s, uint64_t w, const char *nm, uint64_t now) {
    if (s->lo_ground) {  // (our copy's weapon that left its slot, lying where the owner's lies)
        bool there = s->lo_have && !s->lo_held && now - s->lo_ns < EWLOOSE_KEEP_NS;
        if (!ew_alive(s->lo_ground, s->lo_ground_id)) {
            s->lo_ground = 0;
        } else if (!there || w) {
            ew_delete(c, s->lo_ground);
            LOG("[coop] ewloose: %s %u: our lying copy of its weapon deleted (%s)\n", e->name, e->hash,
                w ? "our copy holds one again" : "the other game's is back in its hand");
            s->lo_ground = 0;
        } else {
            const float *gm = (const float *)(uintptr_t)(s->lo_ground + ACTOR_MTX);
            float gp[3] = {gm[3], gm[7], gm[11]};
            if (obj_dist(gp, s->lo_pos) > EWLOOSE_FIX_M && now >= s->lo_fix_ns) {
                ew_place(c, s->lo_ground, s->lo_pos, s->lo_rot);
                s->lo_fix_ns = now + 1000000000ull;
            }
        }
    }
    if (!w) {
        s->lo_loose_ns = 0;
        // (ewl4) our copy's slot emptied while the owner's holds one (nothing dropped there): WEAPONSYNC gives it anew
        bool lying_there = s->lo_have && !s->lo_held && now - s->lo_ns < EWLOOSE_KEEP_NS;
        if (s->want[0][0] && !s->want_set[0] && !lying_there && now >= s->lo_rearm_ns) {
            if (!s->lo_empty_ns) s->lo_empty_ns = now;
            if (now - s->lo_empty_ns >= EWLOOSE_EMPTY_NS) {
                s->lo_empty_ns = 0, s->lo_rearm_ns = now + 4000000000ull;
                s->want_set[0] = true, s->tries[0] = 0, s->next_ns[0] = 0;
                LOG("[coop] ewloose: %s %u: our copy holds nothing, the other game's holds %s: given again\n", e->name,
                    e->hash, s->want[0]);
            }
        }
        return;
    }
    s->lo_empty_ns = 0;
    float hd = ew_hand_dist(c, e->actor, w);
    if (hd < 0) return;
    bool loose = hd > EWLOOSE_M;
    bool lying_there = s->lo_have && !s->lo_held && !strcmp(s->lo_name, nm) && now - s->lo_ns < EWLOOSE_KEEP_NS;
    if (!loose) {
        s->lo_loose_ns = 0;
        if (lying_there && !s->lo_told) {
            s->lo_told = true;
            LOG("[coop] ewloose: %s %u's %s lies on the ground in the other game; ours is still in its hand (kept)\n",
                e->name, e->hash, nm);
        }
        return;
    }
    if (!s->lo_loose_ns) s->lo_loose_ns = now;
    const float *wm = (const float *)(uintptr_t)(w + ACTOR_MTX);
    float p[3] = {wm[3], wm[7], wm[11]};
    if (lying_there) {
        if (s->lo_hold) {
            s->lo_hold = 0;
            LOG("[coop] ewloose: %s %u: it lies on the ground in the other game: no longer carried\n", e->name, e->hash);
        }
        float d = obj_dist(p, s->lo_pos);
        if (d <= EWLOOSE_FIX_M || now < s->lo_fix_ns) return;
        ew_place(c, w, s->lo_pos, s->lo_rot);
        s->lo_fix_ns = now + 1000000000ull;
        LOG("[coop] ewloose: %s %u's %s put where it lies in the other game: %.2f %.2f %.2f (ours was %.2f m away)\n",
            e->name, e->hash, nm, s->lo_pos[0], s->lo_pos[1], s->lo_pos[2], d);
        return;
    }
    // (the owner's is held, or it never fell there) our copy's weapon is carried on its hand bone (ew_hold_frame)
    bool held_said = s->lo_have && s->lo_held && now - s->lo_ns < 3000000000ull;
    if (s->lo_hold == w) return;  // (carried already)
    if (now - s->lo_loose_ns < (held_said ? EWLOOSE_HELD_NS : EWLOOSE_REARM_NS) || now < s->lo_rearm_ns) return;
    s->lo_rearm_ns = now + 4000000000ull, s->lo_loose_ns = 0;
    s->lo_hold = w, s->lo_hold_id = LD32(w + PROC_ID);
    LOG("[coop] ewloose: %s %u: our copy's %s lay %.2f m from its hand (%s): kept on its hand\n", e->name, e->hash,
        nm, hd, held_said ? "held in the other game" : "never dropped there");
}

// (EWLOOSE) every frame: our following copies' carried weapons onto their hand bone (Weapon_R; Weapon_L if none)
static void ew_hold_frame(Cpu *c) {
    if (!ewloose_on()) return;
    for (int i = 0; i < enemy_count && i < ENEMY_TABLE; i++) {
        struct EwState *s = &ew[i];
        if (!s->lo_hold || s->hash != enemies[i].hash) continue;
        struct Enemy *e = &enemies[i];
        uint64_t w = s->lo_hold;
        char nm[32];
        bool ok = e->actor && e->following && !e->mine && enemy_alive(e) && ew_alive(w, s->lo_hold_id) &&
                  ew_weapon(e->actor, 0, nm, sizeof nm) == w;
        float hb[12];
        if (ok && !bone_matrix(c, e->actor, "Weapon_R", hb) && !bone_matrix(c, e->actor, "Weapon_L", hb)) ok = false;
        if (!ok) {
            // (ewl4: the game unlinked the carried one from the copy's slot; it lay there to be picked up) a weapon of
            // ours no enemy holds any more goes, while we still follow that enemy (WEAPONSYNC gives the copy anew)
            bool orphan = e->following && !e->mine && enemy_alive(e) && ew_alive(w, s->lo_hold_id) && !ew_held(w);
            bool there = s->lo_have && !s->lo_held && plat_now_ns() - s->lo_ns < EWLOOSE_KEEP_NS;
            if (orphan && there && !s->lo_ground) {  // (the owner's lies: ours lies at the same spot)
                ew_place(c, w, s->lo_pos, s->lo_rot);
                s->lo_ground = w, s->lo_ground_id = s->lo_hold_id;
            } else if (orphan) {
                ew_delete(c, w);
            }
            LOG("[coop] ewloose: %s %u: its weapon no longer carried (%s)%s\n", e->name, e->hash,
                !e->following || e->mine ? "we run it now" : !enemy_alive(e) ? "it died" : "the weapon changed",
                !orphan ? "" : there && s->lo_ground == w ? ": put where the other game's lies" : ": the loose one deleted");
            s->lo_hold = 0;
            continue;
        }
        ew_put_mtx(c, w, hb);
    }
}

static void eweapon_event(uint16_t type, const uint8_t *data, int len) {
    if (type == COOP_EV_ENEMY_WEAPON) enemyweapon_event(data, len);
    else if (type == COOP_EV_ENEMY_WEAPON_REST) ewloose_event(data, len);
}

// Once per frame after enemies_frame (coop.c net_frame)
static void eweapon_frame(Cpu *c) {
    static uint64_t scan_ns;
    static uint32_t loads_seen;
    uint64_t now = plat_now_ns();
    if (load_count != loads_seen) loads_seen = load_count, memset(ew, 0, sizeof ew);  // (a save load: every actor is new)
    if (!weaponsync_on() || !coop_net_on() || drops_hold()) return;
    ew_hold_frame(c);
    // (it makes and deletes actors: only with our world loaded and no event / load / menu running)
    if (now < scan_ns) return;
    scan_ns = now + EW_SCAN_NS;
    if (weapontake_on()) ew_gone_frame(c, now);
    for (int i = 0; i < enemy_count; i++) {
        struct Enemy *e = &enemies[i];
        if (!e->actor || e->animal || e->spawned || e->last <= 0) continue;
        struct EwState *s = ew_of(i);
        char why[40];
        if (!enemy_alive(e) || !ew_ready(e->actor, why, sizeof why)) {  // (CAMPCRASH: waits; received weapons kept)
            if (s->wait_actor != e->actor)
                LOG("[coop] weaponsync: %s %u not ready here yet (%s): waits\n", e->name, e->hash,
                    enemy_alive(e) ? why : "gone");
            s->wait_actor = e->actor;
            continue;
        }
        if (s->wait_actor == e->actor) {
            LOG("[coop] weaponsync: %s %u ready now\n", e->name, e->hash);
            s->wait_actor = 0;
        }
        for (int k = 0; k < 32; k++)
            if (ew_pending[k].hash == e->hash) {
                ew_take(i, ew_pending[k].slot, ew_pending[k].name);
                ew_pending[k].hash = 0;
            }
        char cur[32];
        if (e->mine && !e->following) {
            uint32_t fl = 0;
            double age = 99;
            bool loaded = coop_net_remote_enemy_flags(e->hash, &fl, &age) && age < 3.0 && (fl & COOP_ENEMY_LOADED);
            if (loaded && !s->peer_loaded) memset(s->sent, 0, sizeof s->sent);  // (newly loaded there: send again)
            s->peer_loaded = loaded;
            for (int k = 0; k < EW_SLOTS; k++) {
                uint64_t w = ew_weapon(e->actor, k, cur, sizeof cur);
                if (k == 0 && ewloose_on()) ewloose_owner(c, e, s, w, cur, now);
                // (WEAPONTAKE) the other game's enemy got a weapon after our last send and ours has none: give it
                if (s->want_set[k] && weapontake_on() && !w && s->want[k][0] && s->want_ns[k] > s->sent_ns[k] &&
                    now >= s->next_ns[k] && s->tries[k] < EW_TRIES) {
                    s->tries[k]++;
                    s->next_ns[k] = now + EW_RETRY_NS;
                    bool ok = ew_give(c, e->actor, k, s->want[k]);
                    LOG("[coop] weaponsync: %s %u slot %d: %s %s (we run it; try %d)\n", e->name, e->hash, k,
                        s->want[k], ok ? "given, as in the other game" : "NOT given", s->tries[k]);
                    if (ok) s->want_set[k] = false;
                    continue;  // (sent at the next scan, as ours)
                }
                if (w || s->tries[k] >= EW_TRIES) s->want_set[k] = false;  // (ours wins)
                if (!strcmp(cur, s->sent[k]) || (!cur[0] && !s->sent_any[k])) continue;
                ew_send(e, s, k, cur, w ? actor_hash(c, w) : 0);
            }
            continue;
        }
        if (!e->following) continue;
        if (ewloose_on()) ewloose_follower(c, e, s, ew_weapon(e->actor, 0, cur, sizeof cur), cur, now);
        for (int k = 0; k < EW_SLOTS; k++) {
            if (!s->want_set[k] || now < s->next_ns[k]) continue;
            uint64_t w = ew_weapon(e->actor, k, cur, sizeof cur);
            if (!s->want[k][0]) {  // (dropped there: ours too, if ours is the one it had)
                if (w && !strcmp(cur, s->prev_want[k])) {
                    ew_delete(c, w);
                    LOG("[coop] weaponsync: %s %u slot %d: %s dropped in the other game, deleted here\n", e->name,
                        e->hash, k, cur);
                }
                s->want_set[k] = false;
                continue;
            }
            if (!strcmp(cur, s->want[k])) { s->want_set[k] = false; continue; }
            if (s->tries[k] >= EW_TRIES) continue;
            if (w) {  // (a frame apart: the old weapon goes first)
                ew_delete(c, w);
                s->next_ns[k] = now + EW_DELETE_WAIT_NS;
                LOG("[coop] weaponsync: %s %u slot %d: our %s deleted for the other game's %s\n", e->name, e->hash, k,
                    cur, s->want[k]);
                continue;
            }
            s->tries[k]++;
            s->next_ns[k] = now + EW_RETRY_NS;
            bool ok = ew_give(c, e->actor, k, s->want[k]);
            LOG("[coop] weaponsync: %s %u slot %d: %s %s (try %d)\n", e->name, e->hash, k, s->want[k],
                ok ? "given to our copy" : "NOT given", s->tries[k]);
            if (ok) s->want_set[k] = false;
        }
    }
}
