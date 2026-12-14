// Part of runtime/coop.c (included there after coop_target.inc, same translation unit): the rules of the shared enemies that
// coop_enemies.inc calls. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx
// and the Savage Wind Recomp contributors): runtime/coop/enemies.inc (STALHEAD, STALRISE, REVIVE, ANIMALS, ENEMYLOOK, ENEMY_WAKE,
// WAKE_KICK, DEAFAI) and runtime/coop/enemies_frame.inc (STALBODY).
//
//  - Stal enemies (Enemy_*_Bone*): a body falls apart at life 0 and gets up while its head lives. The body's life is not
//    shared (each game's body follows its own head), its position and AS are. A loose head (no map HashId) next to a Stal body
//    of its kind takes an id made from that body's id, the same in every game, and is shared as a placed enemy: a head killed
//    by either player is gone for both. A body still underground here while the other side's is up is told to rise.
//    SAVAGEWIND_COOP_STAL=0: not shared (as before); _STALHEAD=0, _STALRISE=0: the parts.
//  - Wild and farm animals of the kinds below (map HashId; run-time ones: coop_spawned.inc) are shared like enemies: the nearer
//    player's game runs it. No targets, no kicks, no fight hand-over except wolves and bears. An animal our Link rides is never
//    moved by the other side (animal_ridden). SAVAGEWIND_COOP_ANIMALS=0: off.
//  - Whom an enemy's head looks at: the runner sends it (COOP_ENEMY_LOOK*), the copy's look-at object is pointed at the same
//    player and the game's spine solver is run for it on the job thread (the frozen copy's model update skips it), before the
//    job that turns the angles into bones. SAVAGEWIND_COOP_ENEMYLOOK=0: off.
//  - After a take-over: the AS the AI had chosen itself is given back if it followed for less than 3 s, our Link is its target,
//    and one still asleep / idle 0.6 s later gets another hit of no damage (twice at most). SAVAGEWIND_COOP_ENEMY_WAKE=0: off.
#define STALHEAD_R 3.0f
#define STAL_RISE_NS 4000000000ull
#define WAKE_RETRY_NS 600000000ull
#define WAKE_TRIES 2
#define WAKE_FRESH_NS 3000000000ull
#define KICK_NS 2000000000ull
#define A_LOOK_SOLVE 0x70010e9494ull  // (look-at object + 0x10, + 8): yaw / pitch of every node
#define LOOK_NODES_MAX 16
#define ENEMY_LOOK_HEIGHT 1.5f  // the copy looks this high above the player's feet
#define ENEMY_LOOK_NEAR 4.0f    // the look target counts as "at a player" this close to that player

// ---- kinds
static bool foes_sw(const char *name, int *cache) {
    if (*cache < 0) *cache = !(getenv(name) && !strcmp(getenv(name), "0"));
    return *cache;
}
static bool stal_on(void) { static int on = -1; return foes_sw("SAVAGEWIND_COOP_STAL", &on); }
static bool animals_on(void) { static int on = -1; return foes_sw("SAVAGEWIND_COOP_ANIMALS", &on); }
static bool animal_name(const char *n) {
    static const char *const kinds[] = {"Boar", "Deer", "Doe", "Elk", "WildGoat", "Fox", "Wolf", "Bear", "Rhino", "Bull", "Squirrel",
                                        "RupeeRabbit", "Kokko", "Sunazarashi", "Goat", "Sheep", "Cow", "Dog", "Cat", "Hedgehog",
                                        "Rabbit", "Cassowary"};
    if (strncmp(n, "Animal_", 7)) return false;
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (!strncmp(n + 7, kinds[i], strlen(kinds[i])) && n[7 + strlen(kinds[i])] == '_') return true;
    return false;
}
static bool animal_fights(const char *n) { return !strncmp(n, "Animal_Wolf_", 12) || !strncmp(n, "Animal_Bear_", 12); }
static bool foe_name_ok(const char *n) {
    if (!strncmp(n, "Animal_", 7)) return animals_on() && animal_name(n);
    if (strncmp(n, "Enemy_", 6) || !strncmp(n, "Enemy_Dragon", 12)) return false;  // (the dragons fly a fixed route and cannot die)
    return !strstr(n, "_Bone") || stal_on();
}

// ---- Stal
static bool stal_head_name(const char *n) {
    size_t l = strlen(n);
    return l > 5 && !strcmp(n + l - 5, "_Head") && strstr(n, "_Bone");
}
static bool stal_body_name(const char *n) { return strstr(n, "_Bone") && !stal_head_name(n); }
static bool stalhead_on(void) { static int on = -1; return foes_sw("SAVAGEWIND_COOP_STALHEAD", &on); }
static uint32_t stal_head_id(uint32_t body_hash) {
    uint32_t id = (body_hash * 0x9e3779b1u) & 0x7fffffffu;  // (bit 31 clear: not a run-time id)
    return id ? id : 1;
}
// A loose head's id (0: no free body of its kind within STALHEAD_R of it now: it is looked at again next scan)
static uint32_t stal_head_pair(uint64_t a, const char *name) {
    if (!stalhead_on()) return 0;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].actor == a && enemy_alive(&enemies[i])) return 0;  // (paired already)
    size_t bl = strlen(name) - 5;
    const float zero[3] = {0, 0, 0};
    float hp[3], q[3], bd = STALHEAD_R;
    enemy_dist(a, zero, hp);
    int best = -1;
    for (int i = 0; i < enemy_count; i++) {
        Enemy *b = &enemies[i];
        if (!b->actor || strncmp(b->name, name, bl) || b->name[bl] || !enemy_alive(b)) continue;
        uint32_t id = stal_head_id(b->hash);
        bool taken = false;
        for (int k = 0; k < enemy_count && !taken; k++)
            taken = enemies[k].hash == id && enemies[k].actor && enemies[k].actor != a && enemy_alive(&enemies[k]);
        float d = taken ? STALHEAD_R : enemy_dist(b->actor, hp, q);
        if (d < bd) bd = d, best = i;
    }
    if (best < 0) return 0;
    LOG("[coop] enemy %s: the head of %s %u (%.1f m), shared as %u\n", name, enemies[best].name, enemies[best].hash, bd,
        stal_head_id(enemies[best].hash));
    return stal_head_id(enemies[best].hash);
}
// A Stal enemy (re)attached as a new actor although the damage counted since its last life used that life up: it got up
// (a new night's head of that body too): earlier damage no longer counts
static void stal_revive(Enemy *e) {
    if (!strstr(e->name, "_Bone")) return;
    uint32_t remote = coop_net_remote_damage(e->hash);
    uint64_t spent = (uint64_t)(e->own - e->own_base) + (remote >= e->remote_base ? remote - e->remote_base : 0);
    if (e->base <= 0 || spent < (uint64_t)e->base) return;
    e->own_base = e->own, e->remote_base = remote;
    LOG("[coop] enemy %s %u got up again as a new one: a new life\n", e->name, e->hash);
}
static void stal_rise(Cpu *c, Enemy *e, uint64_t now) {
    static int on = -1;
    if (!stal_body_name(e->name) || !foes_sw("SAVAGEWIND_COOP_STALRISE", &on)) return;
    if (enemy_body(e->actor)) {
        if (e->rise_n) LOG("[coop] enemy %s %u: up here now (after %d rises)\n", e->name, e->hash, e->rise_n);
        e->rise_n = 0;
        return;
    }
    float p[3], rot[4];
    double age = 99;
    char as[32] = "", cur[64];
    if (!(coop_net_remote_enemy_pos(e->hash, p, rot, &age, as, sizeof as) && age < ENEMY_FOLLOW_MAX_AGE)) return;
    as[sizeof as - 1] = 0;
    if (!as[0] || !strncmp(as, "UnderGround", 11) || (e->rise_ns && now - e->rise_ns < STAL_RISE_NS)) return;
    enemy_as_name(c, e->actor, cur, sizeof cur);
    if (!strcmp(cur, "UnderGroundAppear") && e->rise_n && now - e->rise_ns < 30000000000ull) return;  // (still rising)
    e->rise_ns = now, e->rise_n++;
    play_as(c, e->actor, "UnderGroundAppear", 0, 0);
    if (e->rise_n <= 3 || e->rise_n % 15 == 0)
        LOG("[coop] enemy %s %u: still underground here (AS %s) while the other side's is up (AS %s): it rises (try %d)\n", e->name,
            e->hash, cur[0] ? cur : "-", as, e->rise_n);
}

// ---- whom its head looks at
static bool enemylook_on(void) { static int on = -1; return foes_sw("SAVAGEWIND_COOP_ENEMYLOOK", &on); }
static bool look_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        uint32_t w = LD32(G(A_LOOK_SOLVE));
        ok = w == 0xb940d409u;  // ldr w9, [x0, #0xd4]
        LOG("[coop] enemies: the look-at solver %s (first word %08x)\n", ok ? "found" : "differs: heads are not turned", w);
    }
    return ok;
}
static uint64_t enemy_look_obj(uint64_t actor) {
    uint64_t h = in_window(actor) ? LD64(actor + 0x5a0) : 0, o = in_window(h) ? LD64(h) : 0;
    return in_window(o) && in_window(o + 0x100) ? o : 0;
}
static float look_dist(const float *t, const float *pos) {
    float dx = t[0] - pos[0], dy = t[1] - pos[1], dz = t[2] - pos[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
// Runner: the COOP_ENEMY_LOOK* flags of an enemy (the player nearest its look target)
static uint32_t enemy_look_flags(uint64_t actor) {
    uint64_t o = enemy_look_obj(actor);
    if (!enemylook_on() || !o || !(LD32(o + 0xe4) & 2)) return 0;
    float t[3];
    memcpy(t, (const void *)(uintptr_t)(o + 0x18), 12);
    if (!isfinite(t[0] + t[1] + t[2])) return 0;
    rav_build();
    float best = look_dist(t, enemy_cur_me);
    int pid = coop_net_my_id();
    if (pid < 0) pid = coop_net_is_host() ? 0 : -1;
    for (int k = 0; k < rav_n; k++) {
        const float *am = (const float *)(uintptr_t)(rav[k].actor + ACTOR_MTX);
        float ap[3] = {am[3], am[7], am[11]}, d = look_dist(t, ap);
        if (d < best) best = d, pid = rav[k].pid;
    }
    if (best > ENEMY_LOOK_NEAR || pid < 0 || pid >= COOP_MAX_PLAYERS) return 0;
    uint32_t f = COOP_ENEMY_LOOK | ((LD16(o + 0x9c) & 0x10) ? COOP_ENEMY_LOOK_BATTLE : 0);
    if (pid == coop_net_partner_id()) f |= COOP_ENEMY_LOOK_PARTNER;
    return f | COOP_ENEMY_LOOK_PID | ((uint32_t)pid << COOP_ENEMY_LOOK_PID_SHIFT);
}
// Follower, every frame: the copy's look-at pointed at the same player here
static void enemy_look_follow(Enemy *e) {
    e->look_obj = 0;
    uint64_t o = enemy_look_obj(e->actor);
    if (!enemylook_on() || !o || !look_code_ok()) return;
    uint32_t fl = 0;
    double fage = 99;
    if (!coop_net_remote_enemy_flags(e->hash, &fl, &fage) || fage > ENEMY_FOLLOW_MAX_AGE) return;
    e->look_obj = o;
    float t[3];
    bool have = false;
    if ((fl & COOP_ENEMY_LOOK) && (fl & COOP_ENEMY_LOOK_PID)) {
        int pid = (int)((fl & COOP_ENEMY_LOOK_PID_MASK) >> COOP_ENEMY_LOOK_PID_SHIFT);
        int mine = coop_net_my_id();
        if (pid == mine || (mine < 0 && pid == 0 && coop_net_is_host())) {
            memcpy(t, enemy_cur_me, 12), have = true;
        } else {
            rav_build();
            for (int k = 0; k < rav_n && !have; k++)
                if (rav[k].pid == pid) {
                    const float *am = (const float *)(uintptr_t)(rav[k].actor + ACTOR_MTX);
                    t[0] = am[3], t[1] = am[7], t[2] = am[11], have = isfinite(t[0] + t[1] + t[2]);
                }
        }
    }
    uint32_t req = LD32(o + 0xe4);
    e->look_req = have;
    if (!have) {
        if (req & 2) ST32(o + 0xe4, req & ~0xc02u);  // (as the game drops the request)
        return;
    }
    t[1] += ENEMY_LOOK_HEIGHT;
    memcpy((void *)(uintptr_t)(o + 0x18), t, 12);
    ST32(o + 0xe4, req | 2);
    uint16_t b = LD16(o + 0x9c);
    ST16(o + 0x9c, (fl & COOP_ENEMY_LOOK_BATTLE) ? (uint16_t)(b | 0x10) : (uint16_t)(b & ~0x10));
}
// (job thread, right before the thawed job 0 of a following copy) the spine solver of its look-at object. Only with the
// vtable and the object that were there when it was published, and a sane node list.
static void enemy_look_job(Cpu *c, uint64_t a, const FollowPub *p) {
    if (!p->look_obj || enemy_look_obj(a) != p->look_obj || LD64(a) != p->vtable) return;
    uint64_t o = p->look_obj, nodes = LD64(o + 0x30);
    uint32_t nc = LD32(o + 0x28);
    if (!nc || nc > LOOK_NODES_MAX || !in_window(nodes) || !in_window(nodes + (uint64_t)nc * 0x180)) return;
    if (p->look_req) ST32(o + 0xe4, LD32(o + 0xe4) | 2);
    Cpu saved = *c;
    c->x[0] = o + 0x10, c->x[1] = o + 8;
    guest_call(c, G(A_LOOK_SOLVE));
    *c = saved;
}

// ---- after a take-over
static bool wake_on(void) { static int on = -1; return foes_sw("SAVAGEWIND_COOP_ENEMY_WAKE", &on); }
static void enemy_kick(Enemy *e, uint64_t now) {
    if ((int32_t)LD32(e->actor + ENEMY_LIFE) <= 0 || e->pend || !inject_on()) return;
    // (HITKIND) taken over right after our player's hit on our copy: that hit, as our game took it (a knock-down hit
    // knocks it down), not the flinch
    if (e->hk_seen_ns && now - e->hk_seen_ns < 1500000000ull && hitkind_on()) {
        enemy_inject_as(e, 0, e->hk_kind, e->hk_pow), e->rec_kept = false;
        LOG("[coop] enemy %s %u: taken over after our hit: replayed as kind %u power %u (HITKIND)\n", e->name, e->hash,
            e->hk_kind, e->hk_pow);
        e->hk_seen_ns = 0;
        return;
    }
    enemy_inject(e, 0, 15), e->rec_kept = false;
}
static void enemy_woken(Cpu *c, Enemy *e, uint64_t now) {  // (its AI has just been switched on here)
    if (e->animal) {
        LOG("[coop] animal %s %u: this side runs it now (AI on)\n", e->name, e->hash);
        return;
    }
    char shown[64];
    enemy_as_name(c, e->actor, shown, sizeof shown);
    bool battle = e->last > 0 && (battle_as(shown) || (e->hurt_ns && now - e->hurt_ns < FIGHT_HIT_NS) ||
                                  (e->peer_hit_ns && now - e->peer_hit_ns < FIGHT_HIT_NS));
    bool local_hit = e->last > 0 && e->hurt_ns && now - e->hurt_ns < KICK_NS;
    const char *gave = "";
    if (wake_on() && e->last > 0) {
        if (local_hit && !e->spawned && asleep_as(shown) && !strcmp(shown, e->playing)) {
            // (a real hit can have put the AI into a reaction while the mirrored Hide loops over its one-shot: it waited for that)
            stop_as(c, e->actor, 0, 0);
            gave = ", the mirrored AS stopped";
        } else if (e->own_as[0] && now - e->follow_ns < WAKE_FRESH_NS && strcmp(shown, e->own_as)) {
            play_as(c, e->actor, e->own_as, 0, 0);
            gave = ", its own AS given back";
        }
    }
    if (local_hit || battle) {
        enemy_kick(e, now);
        if (!e->spawned) enemy_set_target(c, e->actor, 0);  // (our Link: it changed hands for us)
        e->tgt_partner = false, e->tgt_ns = now;
        if (wake_on()) e->wake_ns = now, e->wake_tries = 0, e->wake_battle = battle;
    }
    LOG("[coop] enemy %s %u: this side runs it now (AI on)%s%s\n", e->name, e->hash, battle ? ", mid-fight: kicked awake" : "", gave);
}
static void enemy_wake_check(Cpu *c, Enemy *e, uint64_t now) {  // (every frame for one we run)
    if (!e->wake_ns || now - e->wake_ns < WAKE_RETRY_NS) return;
    char cur[64];
    enemy_as_name(c, e->actor, cur, sizeof cur);
    if (!asleep_as(cur) && !(e->wake_battle && !battle_as(cur))) {
        e->wake_ns = 0, e->wake_battle = false;
    } else if (e->wake_tries >= WAKE_TRIES) {
        LOG("[coop] enemy %s %u: still %s after %d more hits\n", e->name, e->hash, cur, e->wake_tries);
        e->wake_ns = 0, e->wake_battle = false;
    } else {
        e->wake_tries++;
        enemy_kick(e, now);
        e->wake_ns = now;
        LOG("[coop] enemy %s %u: still %s, kicked again (%d)\n", e->name, e->hash, cur, e->wake_tries);
    }
}
