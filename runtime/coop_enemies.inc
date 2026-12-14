// Part of runtime/coop.c (included there, same translation unit): shared enemies for the host and its guests.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/enemies.inc (actor_hash, enemy_seen, enemy_body, enemy_follow, enemy_reapply,
// enemy_inject, enemy_owner, enemy_hp_pct, enemy_hp_scale) and runtime/coop/enemies_frame.inc (enemies_frame, enemy_entry).
// Elsewhere: run-time enemies and animals (coop_spawned.inc: no HashId; the rules of the per-frame loop
// for them are here: `spawned`, `native`, `dead`), Stal enemies, placed animals, look-at, wake after a take-over
// (coop_foes.inc), target steering (coop_target.inc), elemental status (coop_elem.inc), townspeople (coop_npc.inc).
// Bodies: enemy_body also tries the physics instance's main body (*(actor+0x190)+0x78, the reference's third path), and an
// awake enemy with no body at all (a surfaced Chuchu) is shared by its actor matrix (COOP_ENEMY_MTXPOS, as coop_npc.inc).
// SAVAGEWIND_COOP_MTXPOS=0: off; =2: for every enemy kind (default: run-time enemies and Chuchu / Keese).
//
// What it does: a placed enemy ("Enemy_*" with a map HashId, within 120 m) is matched by that HashId on both phones. Each
// side counts the damage its own player dealt to it (life drops it did not cause) and sends the running total; both set
// the life to base - own - theirs, so a kill by either player is a kill everywhere. One side runs each enemy's AI (the
// "runner": the host, unless the guest's Link is OWNER_MARGIN nearer); the other side's copy follows the runner's physics
// body and plays its AS, with its AI off.
//
// The follower differs from upstream's. Upstream sets the skip-AI bit (actor+0x518 & 0x40; the game's general freeze
// flag, 30+ checks) and wraps six per-actor jobs globally with hle_override, so the skeleton still moves. Overrides only
// work in Recompiled mode; the game's code runs directly in Native mode. Here an actor's jobs are delegates stored inside
// the actor ({vtable, obj = the actor, method pointer, adj}); when an actor starts to follow, each delegate slot whose
// method pointer is one of the six jobs (and whose obj is the actor) is pointed at a host function registered with
// hle_register (callable from both modes: Native's HLE slots are code). That function clears the bit, calls the original
// job, sets the bit again and puts the copy back where the runner has it. When the actor stops following, the slots get
// the original pointers back. The AI job (0x700151f9d4) is not wrapped: with the bit set it does nothing.
//
// Threads: the wrappers run on the game's job threads while the game thread owns the table. They read only `pub` (a
// copy rebuilt every frame under a sequence counter: an odd or changed count = not found, the job then runs plainly) and
// check the actor's vtable and unit id before touching it. LARECOMP_COOP_NO_ENEMIES: off. LARECOMP_COOP_NO_INJECT:
// the other player's damage is always a direct life write (no injected hit). LARECOMP_COOP_ENEMYLOG=1: a status line
// every 10 s (tracked, loaded, running, following, wrapper calls per job).

// 1.9.0 (the reference's addresses, found by its static analysis; the offsets by its memory scans on the device)
#define A_BYML_GET_U32 0x700128d5b8ull  // bool f(byml iterator *, u32 *out, SafeString *key)
#define A_STR_HASHID 0x7001626a71ull    // "HashId" (rodata)
#define A_CURRENT_AS 0x70014a0040ull    // (as controller, slot, 0) -> the slot's current AS: an object with the name at +8
#define A_RIGID_BODY_VT 0x7001b87b20ull // the vtable of a physics body (hknp rigid body)
#define ACTOR_MAPOBJ 0x7c8              // a placed actor's map object (+0x28: its BYML node)
#define ENEMY_LIFE 0x848                // s32
#define ENEMY_FLAGS 0x518               // byte, bit 0x40 = skip AI
#define ENEMY_SKIP_AI 0x40u
#define ENEMY_RECEIVER 0x840            // the received-hit record
#define ENEMY_FOLLOW_MAX_AGE 1.0        // s: older runner data and the copy runs its own AI again
#define ENEMY_SCAN_NS 2000000000ull
#define ENEMY_RADIUS 120.0f
#define ENEMY_TABLE 256
#define ENEMY_HURT_FIRST_NS 5000000000ull  // enemies our player hurt this recently go first in the packet
#define ENEMY_KEEP_SLOTS 3                 // packet slots kept for unloaded enemies we hurt (their totals)
#define ANIMAL_SLOTS 16                    // animals sent (in turns with the townspeople)
#define ENEMY_SETTLE_NS 3000000000ull      // the world must have been up this long before actors are touched
#define WARM_NS 1500000000ull              // a fresh copy runs its own AI this long before it follows (its AI must have run)
#define OWNER_MARGIN 6.0f                  // the guest takes an enemy when its Link is this much nearer than the host's
#define OWNER_HOLD_NS 3000000000ull        // at most one hand-over per this
#define FIGHTSWAP_NEAR 20.0f                // in a fight: the other player this near the enemy, and ...
#define FIGHTSWAP_MARGIN 3.5f              // ... this much nearer than the one whose game runs it, for FIGHTSWAP_NS
#define FIGHTSWAP_NS 700000000ull
#define FIGHTSWAP_HOLD_NS 2500000000ull
#define FIGHTSWAP_HIT_NS 4000000000ull     // the player who hit it last (within this) counts as the nearer one
#define FIGHTSWAP_TIE 1.5f                 // less than this between the two: the host's
#define FIGHTSWAP_ACT_NS 3000000000ull     // it waits for the end of an attack at most this long
#define FIGHT_HIT_NS 10000000000ull        // a hit this recent: taken over mid-fight
#define OWNER_FAR 40.0f                    // in a fight, a distance hand-over only when its runner's player is this far
#define FIGHT_NS 4000000000ull             // a battle AS counts this long (Wait / Walk frames between swings)
#define DELEGATE_FROM 0x180                // where in the actor its job delegates are looked for
#define DELEGATE_TO 0x800
#define DELEGATE_SLOTS 16
#define FOLLOW_MAX 64

// The six per-actor jobs that are not the AI job: wrapped (through their delegate slots) for a following actor
static const uint64_t thaw_jobs[] = {0x700151f090ull, 0x700151f8ecull, 0x700151fdb4ull,
                                     0x700151fe18ull, 0x700152038cull, 0x70015203b0ull};
#define THAW_JOBS (int)(sizeof thaw_jobs / sizeof thaw_jobs[0])
static uint64_t thaw_hle[THAW_JOBS];            // the host functions' fake addresses (hle_register)
static volatile uint32_t thaw_calls[THAW_JOBS];  // wrapper calls that thawed a follower, per job

typedef struct Enemy {
    uint32_t hash;
    uint64_t actor, unit, vtable;  // actor 0: not loaded here now (dead, unloaded, or not seen yet since a load)
    uint32_t unit_id;
    int32_t base;        // its full life (the highest seen; with ENEMYHP, raised for the players in the session)
    int32_t raw;         // (ENEMYHP) its full life in the game's own units (the highest seen before raising)
    uint32_t hp_pct;     // (ENEMYHP) the life percent this actor's life was raised to (0: not yet, a new actor)
    uint64_t rel_actor;  // (ENEMYHP) the actor it had when all were released while it lived, and its unit id
    uint32_t rel_uid;
    int32_t last;        // the life we last saw or wrote
    uint32_t own;        // damage our player dealt (running total, sent to the peer)
    uint32_t applied_remote;  // the peer's total last applied
    uint64_t inject_ns;  // runner: when the peer's last hit was injected (its 1-point hit; 0: none pending)
    int32_t pend;        // ... the point of it the game has not taken off the life yet (0 or 1)
    uint32_t own_base, remote_base;  // both totals at its last new life (a Stal enemy that got up): only later damage counts
    uint64_t peer_hit_ns;   // when another player last hit it
    uint64_t swap_ns;       // host: since when the other player is the clearly nearer one in a fight
    int8_t owner_pid, cand_pid;  // host: the guest running it; the guest weighed against us (3+ players)
    uint64_t cand_ns;
    bool remote_known;
    bool mine;           // this side runs its AI now (the other side's copy follows ours)
    bool guest_runs;     // host's decision: the guest's player is nearer, the guest runs it
    uint64_t owner_ns;   // host: when guest_runs last changed (hysteresis)
    uint64_t no_handoff_until;  // host: a hand-over failed (no position came back): not before this
    uint64_t fight_ns;   // host: when the side running it last showed a battle AS
    bool following;      // AI off, moved to the runner's position
    float shown[3];      // where we put it last frame (smoothed toward the runner's position)
    float rot[4];        // the runner's body rotation last written
    uint64_t body;       // the copy's physics body found this frame (enemy_reapply, the wrappers)
    char playing[32];    // the runner's AS we last told the copy to play
    uint64_t seen_ns, hurt_ns, born_ns;
    uint32_t rec[8];     // the receiver's record before our injected hit (rec_kept)
    bool rec_kept;
    int32_t test_sum;    // LARECOMP_COOP_TESTHIT: what it took off this one
    int32_t log_life;    // LARECOMP_COOP_HITLOG: the life last logged, and until when every frame is
    uint64_t log_until;
    uint64_t nowrap_ns;  // no delegate slot found: no new try before this
    uint8_t nslots, unfreeze;  // delegate slots wrapped; frames left to clear a skip bit a late wrapper may have set
    uint16_t slot_off[DELEGATE_SLOTS];
    uint8_t slot_job[DELEGATE_SLOTS];
    // coop_target.inc: whom the enemy we run goes for
    bool tgt_partner;
    uint64_t tgt_av, tgt_ns, tgt_set_ns, tgt_wait_ns, tgt_log_ns, tgt_as_ns, tgt_battle_ns, tgt_bias_until, octo_wake_ns, octo_atk_ns;
    float tgt_bias, tgt_score;
    unsigned tgt_overrides;
    // coop_spawned.inc: an enemy the game made at run time (no map HashId): hash is a co-op id (bit 31 set)
    bool spawned;        // run-time enemy (hash = co-op id)
    bool native;         // spawned: our game made it, we run it; else it is our copy of another player's
    bool dead;           // spawned copy: it died here (not made again)
    uint64_t retry_ns;   // spawned copy: no new creation before this
    // matrix-only following: an awake enemy whose physics body was not found (a surfaced Chuchu)
    bool mtx_follow;     // follower: moved by its actor matrices
    bool mtx_awake;      // it plays an AS (a dormant one does not: no body, no AS, life 1)
    uint64_t mtx_chk_ns;
    float mtx_off[3];    // follower with a body whose runner sent a matrix: its body position minus its matrix position
    // coop_foes.inc
    bool animal;         // a wild / farm animal (Animal_*)
    uint64_t follow_ns;  // when it began to follow, and the AS its own AI had chosen then
    char own_as[32];
    uint64_t wake_ns;    // after a take-over: awake yet?
    int wake_tries;
    bool wake_battle;
    uint64_t rise_ns;    // a buried Stal body here: when it was last told to rise
    int rise_n;
    uint64_t look_obj;   // follower: its look-at object, and whether the runner's looks at a player
    bool look_req;
    uint8_t hk_kind, hk_pow;          // (HITKIND) the last hit our player left in a copy's receiver (the other game runs it)
    uint64_t hk_seen_ns, hk_send_ns;  // ... when it was seen / when it raised our damage total (sent for 0.6 s)
    uint32_t inj_kind;   // the kind of our last injected hit (enemy_inject_withdraw)
    char name[48];
} Enemy;
static void spawned_seen(uint64_t a, const char *name, int32_t life);  // (coop_spawned.inc)
static bool spawned_known(uint64_t a);
static void spawned_frame(Cpu *c, uint64_t now, const float me[3]);
static void spawned_drop_copies(Cpu *c);
static void spawned_released(void);
static int sp_count(bool native);
static void npc_mtx_quat(const float m[12], float q[4]);  // (coop_npc.inc)
static bool npc_as_ok(const char *as);
static void fauna_put_mtx(uint64_t a, const float p[3], const float q[4]);  // (coop_fauna.inc: both actor matrices)
static bool committed_as(const char *as);  // (coop_target.inc)
static bool foe_name_ok(const char *n);    // (coop_foes.inc)
static bool animal_fights(const char *n);
static bool stal_head_name(const char *n);
static bool stal_body_name(const char *n);
static uint32_t stal_head_pair(uint64_t a, const char *name);
static void stal_revive(Enemy *e);
static void stal_rise(Cpu *c, Enemy *e, uint64_t now);
static uint32_t enemy_look_flags(uint64_t actor);
static void enemy_look_follow(Enemy *e);
static void enemy_woken(Cpu *c, Enemy *e, uint64_t now);
static void enemy_wake_check(Cpu *c, Enemy *e, uint64_t now);
static void spawned_owner(Cpu *c, Enemy *e, uint64_t now);  // (coop_spawned.inc)
static bool spawned_warms(const Enemy *e);
static int animal_ridden(const Enemy *e);
static bool animal_ours(const Enemy *e);
static void enemy_target_frame(Cpu *c, struct Enemy *e, uint64_t now);  // (coop_target.inc)
static Enemy enemies[ENEMY_TABLE];
static int enemy_count;
static uint64_t enemy_scan_ns, enemy_world_since, enemy_log_ns;
static uint32_t enemy_area;
static uint64_t enemy_hash_mem;  // guest scratch: out u32 at +0, the "HashId" SafeString at +0x10 (reset on reboot)
static int enemy_hashid_ok = -1;
static Cpu *enemy_cur_c;         // for the scan's callbacks (walk_actors passes none)
static float enemy_cur_me[3];

// What the job threads may read: the followers' actors with a copy of what a reapply needs. Rebuilt every frame by the
// game thread under pub_seq (odd while it writes); a reader that sees an odd or changed count treats it as "not found".
typedef struct { uint64_t actor, vtable, unit, body, look_obj; uint32_t unit_id; float shown[3], rot[4]; bool mtx, look_req; } FollowPub;
static void enemy_look_job(Cpu *c, uint64_t a, const FollowPub *p);  // (coop_foes.inc)
static FollowPub pub[FOLLOW_MAX];
static volatile uint32_t pub_seq;

static bool enemy_alive(const Enemy *e) {
    if (!in_window(e->actor) || !in_window(e->unit)) return false;
    return LD32(e->unit + UNIT_ID) == e->unit_id && LD64(e->unit + UNIT_ACTOR) == e->actor && LD8(e->actor + PROC_STATE) != 3;
}

static void pub_begin(void) {
    __atomic_store_n(&pub_seq, pub_seq + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static void pub_end(void) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&pub_seq, pub_seq + 1, __ATOMIC_RELEASE);
}
static void pub_remove(uint64_t actor) {
    pub_begin();
    for (int i = 0; i < FOLLOW_MAX; i++)
        if (pub[i].actor == actor) memset(&pub[i], 0, sizeof pub[i]);
    pub_end();
}
// (job thread) a copy of the follower's entry, if the actor is one and still the one that was recorded
static bool pub_find(uint64_t actor, FollowPub *out) {
    uint32_t s1 = __atomic_load_n(&pub_seq, __ATOMIC_ACQUIRE);
    if (s1 & 1 || !actor) return false;
    bool found = false;
    for (int i = 0; i < FOLLOW_MAX && !found; i++)
        if (pub[i].actor == actor) *out = pub[i], found = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!found || __atomic_load_n(&pub_seq, __ATOMIC_ACQUIRE) != s1) return false;
    return in_window(out->unit) && LD64(actor) == out->vtable && LD32(out->unit + UNIT_ID) == out->unit_id &&
           LD64(out->unit + UNIT_ACTOR) == actor;
}

// ---- identity: a placed actor's map HashId, the same on every copy of the game (enemies.inc actor_hash)
static bool enemies_ready(void) {
    if (enemy_hashid_ok < 0) {
        enemy_hashid_ok = !memcmp((const void *)(uintptr_t)G(A_STR_HASHID), "HashId", 7);
        if (!enemy_hashid_ok) LOG("[coop] enemies: the HashId string is not where 1.9.0 has it: shared enemies off\n");
    }
    return enemy_hashid_ok > 0;
}

static uint32_t actor_hash(Cpu *c, uint64_t a) {
    uint64_t mo = LD64(a + ACTOR_MAPOBJ);
    if (!in_window(mo)) return 0;
    if (!enemy_hash_mem) enemy_hash_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!enemy_hash_mem) return 0;
    uint64_t out = enemy_hash_mem, key = enemy_hash_mem + 0x10;
    ST64(key, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);  // (SafeString: vtable, const char *)
    ST64(key + 8, G(A_STR_HASHID));
    ST32(out, 0);
    Cpu saved = *c;
    c->x[0] = mo + 0x28, c->x[1] = out, c->x[2] = key;
    guest_call(c, G(A_BYML_GET_U32));
    uint32_t hash = (c->x[0] & 1) ? LD32(out) : 0;
    *c = saved;
    return hash;
}

static float enemy_dist(uint64_t a, const float me[3], float p[3]) {
    p[0] = *(const float *)(uintptr_t)(a + ACTOR_MTX + 0x0c), p[1] = *(const float *)(uintptr_t)(a + ACTOR_MTX + 0x1c);
    p[2] = *(const float *)(uintptr_t)(a + ACTOR_MTX + 0x2c);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) return 1e9f;
    float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

// The AS an actor plays in slot 0 ("" when none)
static void enemy_as_name(Cpu *c, uint64_t actor, char *out, size_t cap) {
    out[0] = 0;
    uint64_t as = LD64(actor + ACTOR_AS);
    if (!in_window(as)) return;
    Cpu saved = *c;
    c->x[0] = as, c->x[1] = 0, c->x[2] = 0;
    guest_call(c, G(A_CURRENT_AS));
    uint64_t obj = c->x[0];
    *c = saved;
    uint64_t name = in_window(obj) ? LD64(obj + 8) : 0;
    if (in_window(name)) snprintf(out, cap, "%s", (const char *)(uintptr_t)name);
}

// A battle AS (Bokoblin / Moblin / Lizalfos names from the reference's logs)
static bool battle_as(const char *as) {
    static const char *const sub[] = {"Battle", "Arrow", "Bow", "Attack", "Guard", "Grab", "Damage", "Throw",
                                      "Search", "Notice", "Cry", "Rush", "Jump", "Dash", "Find", "Warn", "Noise"};
    if (!as[0] || strstr(as, "CareFree")) return false;  // (SearchCareFree: a calm look-around)
    if (!strcmp(as, "Run") || !strcmp(as, "Turn")) return true;
    for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++)
        if (strstr(as, sub[i])) return true;
    return false;
}

// The table entry for that id (created if new; -1 when the table is full of enemies still needed)
static int enemy_slot(uint32_t hash, const char *name) {
    int k = 0;
    while (k < enemy_count && enemies[k].hash != hash) k++;
    if (k < enemy_count) return k;
    if (enemy_count == ENEMY_TABLE) {  // full: forget one not loaded now: gone run-time enemies, untouched ones, the longest unseen
        int best = -1;
        uint64_t now = plat_now_ns();
        for (int pass = 0; pass < 3 && best < 0; pass++)
            for (int i = 0; i < enemy_count; i++) {
                const Enemy *v = &enemies[i];
                if (v->actor) continue;
                if (pass == 0 && !(v->spawned && now - v->seen_ns > 30000000000ull)) continue;
                if (pass == 1 && (v->own || coop_net_remote_damage(v->hash))) continue;
                if (best < 0 || v->seen_ns < enemies[best].seen_ns) best = i;
            }
        if (best < 0) return -1;
        k = best;
    } else {
        enemy_count++;
    }
    memset(&enemies[k], 0, sizeof enemies[k]);
    enemies[k].hash = hash;
    enemies[k].seen_ns = plat_now_ns();
    snprintf(enemies[k].name, sizeof enemies[k].name, "%s", name);
    enemies[k].animal = !strncmp(name, "Animal_", 7);
    return k;
}

// ---- the follower's job delegates
static void follow_end(Enemy *e);
// Starts to follow: the delegate slots holding one of the six jobs (obj = this actor just before the method pointer)
// become our wrappers, then the skip-AI bit goes on. False when no slot was found: the copy keeps its own AI.
static bool follow_begin(Enemy *e) {
    static unsigned logs;
    uint64_t a = e->actor;
    e->nslots = 0;
    if (!thaw_hle[0] || !in_window(a + DELEGATE_TO)) return false;
    unsigned mask = 0;
    for (uint64_t off = DELEGATE_FROM; off < DELEGATE_TO && e->nslots < DELEGATE_SLOTS; off += 8) {
        uint64_t v = LD64(a + off);
        if (v < G(0x7000000000ull) || v >= G(0x7003000000ull) || LD64(a + off - 8) != a) continue;
        for (int j = 0; j < THAW_JOBS; j++)
            if (v == G(thaw_jobs[j])) {
                e->slot_off[e->nslots] = (uint16_t)off, e->slot_job[e->nslots++] = (uint8_t)j;
                mask |= 1u << j;
                ST64(a + off, thaw_hle[j]);
                break;
            }
    }
    if (logs++ < 10 || !e->nslots)
        LOG("[coop] enemy %s %u: %d delegate slots wrapped (jobs %#x of %#x)%s\n", e->name, e->hash, e->nslots, mask,
            (1u << THAW_JOBS) - 1, e->nslots ? "" : ": it keeps its own AI");
    if (!e->nslots) return false;
    e->vtable = LD64(a);
    ST8(a + ENEMY_FLAGS, LD8(a + ENEMY_FLAGS) | ENEMY_SKIP_AI);
    return true;
}

// Stops following: the original job pointers back (only slots still holding our wrapper, only in the same live actor),
// the skip-AI bit off. The pub entry goes first so that no wrapper sets the bit again.
static void follow_end(Enemy *e) {
    uint64_t a = e->actor;
    pub_remove(a);
    if (enemy_alive(e) && LD64(a) == e->vtable) {
        for (int i = 0; i < e->nslots; i++) {
            uint64_t at = a + e->slot_off[i];
            if (LD64(at) == thaw_hle[e->slot_job[i]]) ST64(at, G(thaw_jobs[e->slot_job[i]]));
        }
        ST8(a + ENEMY_FLAGS, LD8(a + ENEMY_FLAGS) & ~ENEMY_SKIP_AI);
        e->unfreeze = 3;  // (a wrapper already running may set the bit once more)
    }
    e->nslots = 0;
}

// ---- physics body
// The enemy's main physics body: *(*(*(actor+0x578)+0x80)+0x410) (Bokoblin and Moblin), else *(*(actor+0x198)+0x920)
// (Bokoblin only). A candidate counts only if it is a rigid body within 5 m of the actor's matrix position.
static bool body_ok(uint64_t a, uint64_t b) {
    if (!in_window(b) || LD64(b) != G(A_RIGID_BODY_VT)) return false;
    float bp[3], m[12];
    memcpy(bp, (const void *)(uintptr_t)(b + 0x1a0), 12);
    memcpy(m, (const void *)(uintptr_t)(a + ACTOR_MTX), sizeof m);
    float dx = bp[0] - m[3], dy = bp[1] - m[7], dz = bp[2] - m[11];
    return dx * dx + dy * dy + dz * dz < 25.0f;
}
// The third path (the reference's, "not verified" there): the physics instance's main body, *(*(actor+0x190)+0x78). `inst`
// false: the first two paths only (coop_npc.inc keeps its old matrix-only / body choice).
static uint64_t enemy_body_ex(uint64_t a, bool inst) {
    uint64_t p = LD64(a + 0x578), q = in_window(p) ? LD64(p + 0x80) : 0, b = in_window(q) ? LD64(q + 0x410) : 0;
    if (body_ok(a, b)) return b;
    p = LD64(a + 0x198);
    b = in_window(p) ? LD64(p + 0x920) : 0;
    if (body_ok(a, b)) return b;
    if (!inst) return 0;
    p = LD64(a + 0x190);
    b = in_window(p) ? LD64(p + 0x78) : 0;
    return body_ok(a, b) ? b : 0;
}
static uint64_t enemy_body(uint64_t a) { return enemy_body_ex(a, true); }
// A following copy keeps the body it had: its actor matrix can stay behind while the body follows the runner (the 5 m
// test then dropped the body once the runner's enemy walked off). Accepted while a pointer path still leads to it.
static bool body_linked(uint64_t a, uint64_t b) {
    if (!in_window(b) || LD64(b) != G(A_RIGID_BODY_VT)) return false;
    uint64_t p = LD64(a + 0x578), q = in_window(p) ? LD64(p + 0x80) : 0;
    if (in_window(q) && LD64(q + 0x410) == b) return true;
    p = LD64(a + 0x198);
    if (in_window(p) && LD64(p + 0x920) == b) return true;
    p = LD64(a + 0x190);
    return in_window(p) && LD64(p + 0x78) == b;
}
static uint64_t enemy_body_kept(const Enemy *e) {
    uint64_t b = enemy_body(e->actor);
    if (!b && e->following && body_linked(e->actor, e->body)) b = e->body;
    return b;
}

// The body's pose and both actor matrices put at `shown` / `rot` (a quaternion x y z w). +0x1b0, +0x1c0 and +0x250 hold
// more copies of the position; without them a thawed job moved the copy 13-27 m off now and then (reference, 2026-11-14).
static void enemy_put_pose(uint64_t a, uint64_t body, const float shown[3], const float rot[4]) {
    static const uint32_t pos_at[] = {0x1a0, 0x1b0, 0x1c0, 0x250};
    for (int k = 0; k < 4; k++) memcpy((void *)(uintptr_t)(body + pos_at[k]), shown, 12);
    memcpy((void *)(uintptr_t)(body + 0x1d0), rot, 16);
    memcpy((void *)(uintptr_t)(body + 0x1e0), rot, 16);
    float x = rot[0], y = rot[1], z = rot[2], w = rot[3];  // quaternion -> 3x4 row-major
    float m[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), shown[0],
                   2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), shown[1],
                   2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), shown[2]};
    memcpy((void *)(uintptr_t)(a + ACTOR_MTX), m, sizeof m);
    memcpy((void *)(uintptr_t)(a + ACTOR_MTX2), m, sizeof m);
}

// ---- following by the actor matrix (the reference's MTXPOS): an awake enemy with no physics body found (a surfaced Chuchu)
// sends its actor matrix (feet and facing, COOP_ENEMY_MTXPOS); the copy writes both actor matrices (fauna_put_mtx, as
// coop_npc.inc does), or, with a body of its own, puts the body at the runner's feet plus its own body-to-matrix offset.
static bool mtxpos_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_MTXPOS") && !strcmp(getenv("SAVAGEWIND_COOP_MTXPOS"), "0"));
    return on;
}
static bool mtxpos_all(void) {
    static int all = -1;
    if (all < 0) all = getenv("SAVAGEWIND_COOP_MTXPOS") && !strcmp(getenv("SAVAGEWIND_COOP_MTXPOS"), "2");
    return all;
}
// Which enemies may be shared by matrix: run-time ones, Chuchu and Keese (kinds with no body at the known paths); "=2": any
static bool enemy_mtx_kind(const Enemy *e) {
    return mtxpos_on() && (e->spawned || e->animal || mtxpos_all() || !strncmp(e->name, "Enemy_Chuchu_", 13) || !strncmp(e->name, "Enemy_Keese", 11));
}
// Awake = it plays an AS (an underground Chuchu: no AS, no body, life 1: it waits as before). Polled twice a second.
static bool enemy_mtx_awake(Cpu *c, Enemy *e, uint64_t now) {
    if (now - e->mtx_chk_ns >= 500000000ull) {
        char as[32];
        e->mtx_chk_ns = now;
        enemy_as_name(c, e->actor, as, sizeof as);
        e->mtx_awake = as[0] != 0;
    }
    return e->mtx_awake;
}

// ---- the job wrappers (job threads; x0 = the actor). Thawed jobs also move the copy on their own (job 0x700151f090
// dragged it 30-50 m off the runner's position, reference 2026-11-14): it is put back after every one.
static void thaw_call(Cpu *c, int job) {
    uint64_t a = c->x[0];
    FollowPub p;
    if (pub_find(a, &p) && (LD8(a + ENEMY_FLAGS) & ENEMY_SKIP_AI)) {
        __atomic_fetch_add(&thaw_calls[job], 1, __ATOMIC_RELAXED);
        ST8(a + ENEMY_FLAGS, LD8(a + ENEMY_FLAGS) & ~ENEMY_SKIP_AI);
        if (!job) enemy_look_job(c, a, &p);
        guest_call(c, G(thaw_jobs[job]));
        FollowPub q;
        if (pub_find(a, &q)) {  // (still a follower: the game thread may have ended it meanwhile)
            ST8(a + ENEMY_FLAGS, LD8(a + ENEMY_FLAGS) | ENEMY_SKIP_AI);
            if (in_window(p.body) && LD64(p.body) == G(A_RIGID_BODY_VT)) enemy_put_pose(a, p.body, p.shown, p.rot);
            else if (p.mtx) fauna_put_mtx(a, p.shown, p.rot);  // (no body: both actor matrices)
        }
    } else {
        guest_call(c, G(thaw_jobs[job]));
    }
}
static void thaw_job0(Cpu *c) { thaw_call(c, 0); }
static void thaw_job1(Cpu *c) { thaw_call(c, 1); }
static void thaw_job2(Cpu *c) { thaw_call(c, 2); }
static void thaw_job3(Cpu *c) { thaw_call(c, 3); }
static void thaw_job4(Cpu *c) { thaw_call(c, 4); }
static void thaw_job5(Cpu *c) { thaw_call(c, 5); }

static void enemies_init(void) {
    static const HostFn wraps[THAW_JOBS] = {thaw_job0, thaw_job1, thaw_job2, thaw_job3, thaw_job4, thaw_job5};
    if (thaw_hle[0]) return;
    for (int i = 0; i < THAW_JOBS; i++) {
        char name[32];
        snprintf(name, sizeof name, "coop thaw job %d", i);
        thaw_hle[i] = hle_register(name, wraps[i]);
    }
}

// ---- scan: every live "Enemy_*" actor (the game thread; walk_actors is in coop.c)
static int enemy_want(const char *name) {
    return foe_name_ok(name) ? 0 : -1;
}

static void enemy_seen(uint64_t a, const char *name) {
    Cpu *c = enemy_cur_c;
    float p[3];
    if (enemy_dist(a, enemy_cur_me, p) > castle_enemy_radius(name, ENEMY_RADIUS)) return;
    int32_t life = (int32_t)LD32(a + ENEMY_LIFE);
    if (life <= 0 || life > 100000) return;
    if (spawned_known(a)) return;  // (one of ours, or a copy we made: never looked at again, see coop_spawned.inc)
    uint32_t hash = actor_hash(c, a);
    if (!hash && stal_head_name(name)) {  // (a loose Stal head: by its body's id, or not yet)
        if (!(hash = stal_head_pair(a, name))) return;
    }
    if (!hash) {  // (made at run time: the allow-listed kinds are shared, the rest is each game's own)
        spawned_seen(a, name, life);
        return;
    }
    int k = enemy_slot(hash, name);
    if (k < 0) return;
    Enemy *e = &enemies[k];
    if (e->actor == a) return;
    // (Re)attached: a new copy of this enemy (first sight, or loaded again). Its life now is not damage.
    if (e->following && e->actor && enemy_alive(e)) follow_end(e);
    e->nslots = 0, e->unfreeze = 0;
    e->actor = a, e->unit = LD64(a + PROC_UNIT), e->unit_id = LD32(a + PROC_ID), e->vtable = LD64(a);
    e->following = false, e->playing[0] = 0, e->body = 0, e->nowrap_ns = 0;
    e->guest_runs = false, e->swap_ns = 0;
    e->mtx_follow = e->mtx_awake = false, e->mtx_chk_ns = 0;
    e->seen_ns = e->born_ns = plat_now_ns();
    if (life > e->base) e->base = life;
    // (ENEMYHP) a new actor has the game's own life. The same actor again (released while it lived: an area change that
    // came back, a guest's partner that changed) already has ours: its life is not the game's full life.
    if (!(e->hp_pct && a == e->rel_actor && LD32(a + PROC_ID) == e->rel_uid)) {
        if (life > e->raw) e->raw = life;
        e->hp_pct = 0;
    }
    e->last = life, e->pend = 0, e->inject_ns = 0, e->rec_kept = false;
    e->wake_ns = 0, e->rise_ns = 0, e->rise_n = 0, e->look_obj = 0, e->own_as[0] = 0;
    stal_revive(e);
    LOG("[coop] enemy %s %u attached: life %d/%d, own damage %u\n", e->name, e->hash, life, e->base, e->own);
}

// ---- who runs an enemy's AI: the side whose player is nearer (enemies.inc enemy_owner). The host decides (guest_runs
// and owner_pid, sent as COOP_ENEMY_GUEST_RUNS to that guest) with hysteresis: the guest must be OWNER_MARGIN m nearer
// to take it, and it goes back when the host is that much nearer, at most every OWNER_HOLD_NS. The guest takes it only
// while it reports it loaded. The game's enemy AI only knows its own game's Link, so "who runs it" is "whom it attacks":
// in a fight (the runner showed a battle AS in the last FIGHT_NS) it changes hands when the other player is clearly the
// nearer one for a moment (FIGHTSWAP), or when its runner's player is OWNER_FAR away. The host takes it back when the
// guest sends no position (2 s after a hand-over), and waits 30 s.
// With more than one guest the one weighed against the host is the one running it, else the nearest that has it loaded.
static int enemy_pick_guest(Enemy *e, uint32_t worlds, uint64_t now) {
    int best = -1, cur = e->guest_runs ? e->owner_pid : e->cand_pid;
    float bd = 1e30f, cd = 1e30f;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
        if (!(worlds & (1u << g))) continue;
        uint32_t fl = 0;
        double fage = 99, rage = 99;
        if (!coop_net_enemy_flags_of(g, e->hash, &fl, &fage) || fage >= 3.0 || !(fl & COOP_ENEMY_LOADED)) continue;
        CoopState rs;
        coop_net_view(g);
        bool ok = coop_net_get_remote(&rs, &rage) && rage <= 1.0 && (rs.flags & COOP_FLAG_IN_WORLD);
        coop_net_view(-1);
        if (!ok) continue;
        float p[3], d = enemy_dist(e->actor, rs.pos, p);
        if (d < bd) bd = d, best = g;
        if (g == cur) cd = d;
    }
    if (best < 0) return -1;
    int want = cur;
    bool fighting = e->guest_runs && e->fight_ns && now - e->fight_ns < FIGHT_NS && cd < OWNER_FAR;
    if (!(cur > 0 && cd < 1e29f)) want = best;
    else if (best != cur && !fighting && now - e->cand_ns > OWNER_HOLD_NS && bd + OWNER_MARGIN < cd) want = best;
    if (want != cur) {
        e->cand_ns = now;
        if (e->guest_runs) {
            LOG("[coop] enemy %s %u: player %d runs it now (was player %d)\n", e->name, e->hash, want, cur);
            e->owner_pid = (int8_t)want, e->owner_ns = now;
        }
    }
    e->cand_pid = (int8_t)want;
    return want;
}

// In a fight: should it change hands now? dh / dg: how far the host's player and the guest's are from it; guest_runs: whose game
// runs it; can: it could be handed over (it has a position to send). Counts the waiting itself. Whom it attacks is whose game
// runs it: the AI puts its own Link back as its target at once, so pointing it at a figure - coop_target.inc - did not turn it
// (two phones, 2026-12-01). About as near to both (FIGHTSWAP_TIE): the host's. With turns (it went back and forth every few
// seconds) an enemy between two players went in circles and attacked nobody (the user, the same day).
static bool fight_handover(Enemy *e, uint64_t now, float dh, float dg, bool guest_runs, bool can, const char *as) {
    bool host = coop_net_is_host();
    uint64_t hh = host ? e->hurt_ns : e->peer_hit_ns, gh = host ? e->peer_hit_ns : e->hurt_ns;  // (the host's last hit on it, the guest's)
    bool hhit = hh && now - hh < FIGHTSWAP_HIT_NS && hh > gh, ghit = gh && now - gh < FIGHTSWAP_HIT_NS && gh > hh;
    bool to_guest = dg < FIGHTSWAP_NEAR && !hhit && (dg + FIGHTSWAP_MARGIN < dh || (ghit && dg + FIGHTSWAP_TIE < dh));
    bool to_host = dh < FIGHTSWAP_NEAR && !to_guest && (dh < dg + FIGHTSWAP_TIE || (hhit && dh < dg + 6.0f));
    bool want = guest_runs ? to_host : to_guest;
    bool act = committed_as(as) && e->swap_ns && now - e->swap_ns < FIGHTSWAP_ACT_NS;
    if (!e->owner_ns) e->owner_ns = now;
    if (!want || !can) {
        e->swap_ns = 0;
    } else if (!e->swap_ns) {
        e->swap_ns = now;
    } else if (!act && now - e->swap_ns > FIGHTSWAP_NS && now - e->owner_ns > FIGHTSWAP_HOLD_NS) {
        e->swap_ns = 0;
        return true;
    }
    return false;
}

static void enemy_owner(Cpu *c, Enemy *e, uint64_t now) {
    static int fightswap = -1;
    uint32_t flags = 0;
    double age = 99;
    if (!coop_net_is_host()) {  // guest: ours when the host says so, or when the host does not have it
        bool known = coop_net_remote_enemy_flags(e->hash, &flags, &age);
        bool theirs = (flags & COOP_ENEMY_LOADED) && !(flags & COOP_ENEMY_GUEST_RUNS);
        bool host_runs = known && age < (e->animal ? 2.0 : ENEMY_FOLLOW_MAX_AGE) && theirs;
        // (3+ players: a copy we follow stays followed while its entry is missing from the host's packet for up to 3 s;
        // the reference's test had two runners for a moment at every gap)
        uint32_t others = coop_net_players(5.0);
        if (e->animal && animal_ours(e)) host_runs = false;  // (we ride it)
        if (!host_runs && !e->mine && known && age < 3.0 && theirs && (e->animal || (others & (others - 1)))) host_runs = true;  // (animals: their slots come and go)
        e->mine = !host_runs;
        return;
    }
    // (an animal a player rides is run by that player's game)
    int rider = e->animal ? animal_ridden(e) : -1;
    int gid = coop_net_partner_id();
    uint32_t worlds = coop_net_world_players(1.0) & ~1u;
    bool multi = gid > 0 ? (worlds & ~(1u << gid)) != 0 : worlds != 0;
    if (multi) gid = enemy_pick_guest(e, worlds, now);
    bool known = multi ? gid > 0 && coop_net_enemy_flags_of(gid, e->hash, &flags, &age)
                       : coop_net_remote_enemy_flags(e->hash, &flags, &age);
    // (the guest's packet holds 16 enemies; one missing for a moment must not move the enemy back)
    bool heard_long = known && age < 3.0;
    bool was = e->guest_runs;
    CoopState rs;
    double rage = 99;
    bool got = false;
    if (gid > 0) {
        if (multi) coop_net_view(gid);
        got = coop_net_get_remote(&rs, &rage);
        coop_net_view(-1);
    }
    if (!got || rage > 1.0 || !(rs.flags & COOP_FLAG_IN_WORLD) || !(heard_long && (flags & COOP_ENEMY_LOADED))) {
        e->guest_runs = false;  // (the guest is not there, or does not have it loaded)
    } else if (rider >= 0) {
        e->guest_runs = rider > 0 && rider == gid;
    } else if (now >= e->no_handoff_until) {
        float p[3];
        float dh = enemy_dist(e->actor, enemy_cur_me, p), dg = enemy_dist(e->actor, rs.pos, p);
        // (only enemies with a physics body: a dormant one has no position to send)
        bool body = enemy_body(e->actor) != 0 || (e->animal && e->mtx_awake);
        char as[64] = "";
        float q[3], r[4];
        double qage = 99;
        if (!e->guest_runs) enemy_as_name(c, e->actor, as, sizeof as);
        else if (!(coop_net_remote_enemy_pos(e->hash, q, r, &qage, as, sizeof as) && qage < ENEMY_FOLLOW_MAX_AGE)) as[0] = 0;
        if (battle_as(as) && (!e->animal || animal_fights(e->name))) e->fight_ns = now;
        bool fighting = e->fight_ns && now - e->fight_ns < FIGHT_NS && (e->guest_runs ? dg : dh) < OWNER_FAR;
        if (fighting && !env_off_once("LARECOMP_COOP_NO_FIGHTSWAP", &fightswap)) {
            if (fight_handover(e, now, dh, dg, e->guest_runs, e->guest_runs || body, as)) {
                e->guest_runs = !e->guest_runs;
                LOG("[coop] enemy %s %u: in a fight, the %s is the one it goes for (host %.1f m, guest %.1f m): hand-over\n", e->name,
                    e->hash, e->guest_runs ? "guest" : "host", dh, dg);
            }
        }
        if (!fighting && now - e->owner_ns > OWNER_HOLD_NS) {
            if (!e->guest_runs && dg + OWNER_MARGIN < dh && body) e->guest_runs = true;
            else if (e->guest_runs && dh + OWNER_MARGIN < dg) e->guest_runs = false;
        }
    }
    // The guest took it but sends no position: it does not run it (yet, or any more)
    float gp[3], gr[4];
    double gage = 99;
    if (was && e->guest_runs && now - e->owner_ns > 2000000000ull &&  // (was: owner_ns is this hand-over's time)
        !(coop_net_remote_enemy_pos(e->hash, gp, gr, &gage, NULL, 0) && gage < ENEMY_FOLLOW_MAX_AGE)) {
        e->guest_runs = false;
        e->no_handoff_until = now + 30000000000ull;
        LOG("[coop] enemy %s %u: the guest sends no position: back to the host (no hand-over for 30 s)\n", e->name, e->hash);
    }
    if (e->guest_runs && !was) e->owner_pid = (int8_t)gid;
    if (e->guest_runs != was) {
        e->owner_ns = now;
        if (e->guest_runs) LOG("[coop] enemy %s %u: the guest (player %d) runs it now\n", e->name, e->hash, gid);
        else LOG("[coop] enemy %s %u: the host runs it now\n", e->name, e->hash);
    }
    e->mine = !e->guest_runs;
}

// ---- the other player's hit, written the way a real sword hit leaves the receiver for one frame (reference, from
// `coop watch` on a Bokoblin's receiver during a hit): the game applies it itself and the enemy reacts and dies its way.
static bool inject_on(void) {
    static int off = -1;
    return !env_off_once("LARECOMP_COOP_NO_INJECT", &off);
}
static const uint16_t hit_rec[8] = {0x44, 0x48, 0x50, 0x54, 0x5c, 0x6c, 0x7c, 0x8c};
// (HITKIND, Savage Wind Co-op 0.6.3, GitHub #111 there: the partner's spin or jump attack only made the enemy flinch in the
// game that runs it) The copy of an enemy the other game runs keeps the hit our player's attack leaves in its receiver
// (the kind at +0x54 and the power at +0x7c, there for the frame the game takes it); when that hit raises our damage
// total, the kind and power go out with it for 0.6 s (enemy_entry, flags COOP_ENEMY_HITKIND). The game that runs the
// enemy injects the other player's damage as that kind of hit, not the flinch kind 15: a knock-down hit knocks it down
// there too, and so on every screen (the copies play the runner's AS). Taken over right after our hit, the enemy's
// wake-up hit is that one (enemy_kick). LARECOMP_COOP_NO_HITKIND=1: off (the flinch hit as before; nothing sent).
static bool hitkind_on(void) {
    static int off = -1;
    return !env_off_once("LARECOMP_COOP_NO_HITKIND", &off);
}
static void enemy_inject(Enemy *e, int damage, int kind) {
    uint64_t r = LD64(e->actor + ENEMY_RECEIVER);
    if (!in_window(r)) return;
    if (!e->rec_kept) {
        for (int i = 0; i < 8; i++) e->rec[i] = LD32(r + hit_rec[i]);
        e->rec_kept = true;
    }
    ST32(r + 0x44, (uint32_t)damage);
    ST32(r + 0x48, (uint32_t)damage);
    ST32(r + 0x50, 0);
    ST32(r + 0x54, (uint32_t)kind);
    ST32(r + 0x5c, 2);
    ST32(r + 0x6c, 0);
    ST32(r + 0x7c, 2);
    ST32(r + 0x8c, 0x10);
    e->inj_kind = (uint32_t)kind;
}
// The same with a given power (HITKIND: the other game's hit as its game took it)
static void enemy_inject_as(Enemy *e, int damage, int kind, int power) {
    enemy_inject(e, damage, kind);
    uint64_t r = LD64(e->actor + ENEMY_RECEIVER);
    if (in_window(r)) ST32(r + 0x7c, (uint32_t)power);
}
// The other game's hit on enemy e in the last second (HITKIND): its kind and power. false: none (the flinch hit).
static bool enemy_their_hit(const Enemy *e, int *kind, int *power) {
    uint32_t f = 0;
    double age = 9;
    if (!hitkind_on() || !coop_net_remote_enemy_flags(e->hash, &f, &age) || !(f & COOP_ENEMY_HITKIND) || age > 1.0)
        return false;
    *kind = (int)((f & COOP_ENEMY_HIT_KIND_MASK) >> COOP_ENEMY_HIT_KIND_SHIFT);
    *power = (int)((f & COOP_ENEMY_HIT_POW_MASK) >> COOP_ENEMY_HIT_POW_SHIFT);
    return true;
}
// Not taken by the game (an enemy far away, whose receiver does not run: POCO, 2026-11-30, the record stood for minutes):
// the hit is taken back, or it would come off as our player's damage whenever the enemy gets near.
static void enemy_inject_withdraw(Enemy *e) {
    uint64_t r = LD64(e->actor + ENEMY_RECEIVER);
    if (e->rec_kept && in_window(r) && LD32(r + 0x54) == e->inj_kind && LD32(r + 0x5c) == 2 && LD32(r + 0x44) <= 1)
        for (int i = 0; i < 8; i++) ST32(r + hit_rec[i], e->rec[i]);
    e->rec_kept = false;
}

// ---- follow the runner's copy (enemies.inc enemy_follow)
static void enemy_follow(Cpu *c, Enemy *e, int32_t life, uint64_t now) {
    float p[3], rot[4];
    double age;
    char as[32];
    bool fresh = coop_net_remote_enemy_pos(e->hash, p, rot, &age, as, sizeof as) && age < ENEMY_FOLLOW_MAX_AGE;
    if (fresh) {  // (from the network: finite, a unit quaternion, a name of the AS alphabet)
        float ql = rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3];
        fresh = ql > 0.8f && ql < 1.2f;
        for (int k = 0; k < 3; k++) fresh = fresh && isfinite(p[k]) && fabsf(p[k]) < 100000.0f;
        as[sizeof as - 1] = 0;
        if (!npc_as_ok(as)) as[0] = 0;
    }
    // (a run-time copy has no AI of its own: it waits, frozen, or spawned_frame removes it)
    if (!fresh && life > 0 && e->spawned && e->following) return;
    if (!fresh || life <= 0) {  // (dead: the game's death may need the AI; let it run)
        if (e->following) {
            follow_end(e);
            e->following = false;
            LOG("[coop] enemy %s %u own AI again (%s)\n", e->name, e->hash, life <= 0 ? "dead" : "no position from the other side");
        }
        return;
    }
    // AI warm-up: a copy frozen from its first frame has an AI that never ran; taken over later it stayed asleep and
    // ignored hits (reference, 2026-11-14). A fresh copy runs its own AI for WARM_NS before it follows.
    // (a run-time copy has no AI that must have run: it never takes over, it is removed instead)
    if (!e->following && (!e->spawned || spawned_warms(e)) && now - e->born_ns < WARM_NS) return;
    uint64_t body = enemy_body_kept(e);
    uint32_t rfl = 0;
    double rfage = 99;
    coop_net_remote_enemy_flags(e->hash, &rfl, &rfage);
    bool their_mtx = (rfl & COOP_ENEMY_MTXPOS) != 0;
    // No body: shared by the matrix when the kind allows and it is awake (a run-time copy we made need not be: its AS
    // starts once the game has initialised it, it is frozen meanwhile only after it follows)
    if (!body && !(enemy_mtx_kind(e) && (e->spawned || e->mtx_awake))) return;
    if (e->following && e->mtx_follow != !body) {  // (a body found / lost while following: shown is in the other frame)
        follow_end(e);
        e->following = false;
        LOG("[coop] enemy %s %u: %s, following anew\n", e->name, e->hash, body ? "body found" : "body lost");
    }
    e->body = body;
    const float *am = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
    if (!e->following) {
        if (now < e->nowrap_ns) return;
        char own[64];
        enemy_as_name(c, e->actor, own, sizeof own);
        if (!follow_begin(e)) {  // (no delegate slot yet: a fresh copy may not be set up; asked again soon / in 10 s)
            e->nowrap_ns = now + (e->spawned ? 500000000ull : 10000000000ull);
            return;
        }
        e->following = true;
        e->follow_ns = now, e->wake_ns = 0;
        snprintf(e->own_as, sizeof e->own_as, "%.31s", own);
        e->mtx_follow = !body;
        e->playing[0] = 0;
        if (body) {
            memcpy(e->shown, (void *)(uintptr_t)(body + 0x1a0), 12);
            for (int k = 0; k < 3; k++) e->mtx_off[k] = e->shown[k] - am[3 + 4 * k];
        } else {
            for (int k = 0; k < 3; k++) e->shown[k] = am[3 + 4 * k];
        }
        LOG("[coop] enemy %s %u follows the other side (AI off)%s\n", e->name, e->hash,
            body ? (their_mtx ? " - their matrix, our body" : "") : " - by its matrix (no body)");
    }
    if (!(LD8(e->actor + ENEMY_FLAGS) & ENEMY_SKIP_AI))  // (something cleared it)
        ST8(e->actor + ENEMY_FLAGS, LD8(e->actor + ENEMY_FLAGS) | ENEMY_SKIP_AI);
    if (body && their_mtx)  // (their feet; our body sits mtx_off above ours)
        for (int k = 0; k < 3; k++) p[k] += e->mtx_off[k];
    else if (!body && !their_mtx)  // (their body is ~1 m above their feet)
        p[1] -= 1.0f;
    if (e->animal && animal_ridden(e) >= 0) p[1] -= 60.0f;  // (the other player rides it: their puppet is shown, this one waits below)
    float d2 = 0;
    for (int k = 0; k < 3; k++) d2 += (p[k] - e->shown[k]) * (p[k] - e->shown[k]);
    for (int k = 0; k < 3; k++) e->shown[k] = d2 > 64.0f ? p[k] : e->shown[k] + (p[k] - e->shown[k]) * 0.3f;
    memcpy(e->rot, rot, sizeof e->rot);
    if (!body) {
        fauna_put_mtx(e->actor, e->shown, e->rot);  // (MTXPOS: no body here)
    } else {
        // Only the physics body (and the matrices): the game derives the rest from it. Writing the runner's matrix position,
        // which is at the feet, put the body ~1 m into the ground and the copy lay flat (reference).
        enemy_put_pose(e->actor, body, e->shown, e->rot);
    }
    if (as[0]) {
        char cur[64];
        enemy_as_name(c, e->actor, cur, sizeof cur);
        if (strcmp(cur, as)) {
            play_as(c, e->actor, as, 0, 0);
            if (strcmp(e->playing, as)) {
                snprintf(e->playing, sizeof e->playing, "%s", as);
                LOG("[coop] enemy %s %u plays the other side's %s (was %s)\n", e->name, e->hash, as, cur);
            }
        }
    }
}

// ---- the packet: one entry per enemy (reference enemy_entry): our damage total; for a loaded one the LOADED flag (and
// the host's hand-off decision, with the partner's id as the owner); for one we run, where its body is and its AS
static uint32_t celem_enemy_flags(const struct Enemy *e);  // coop_elem.inc
static void enemy_entry(Cpu *c, Enemy *e, CoopEnemyDamage *o) {
    *o = (CoopEnemyDamage){.hash = e->hash, .damage = e->own};
    if (e->spawned && e->native) o->flags = COOP_ENEMY_SPAWNED;  // (also once gone: the other side removes its copy)
    // (host only, never on the wire) our copy of a guest's run-time enemy: whose it is, for coop_net's relay
    int native_pid = e->spawned && !e->native ? coop_net_id_origin(e->hash) : -1;
    if (coop_net_is_host() && native_pid > 0) o->flags |= COOP_ENEMY_COPY | (((uint32_t)native_pid << COOP_ENEMY_OWNER_SHIFT) & COOP_ENEMY_OWNER_MASK);
    if (!e->actor) return;
    o->flags |= COOP_ENEMY_LOADED;
    o->flags |= celem_enemy_flags(e);
    if (coop_net_is_host() && e->guest_runs) {
        int pid = e->owner_pid > 0 ? e->owner_pid : coop_net_partner_id();
        o->flags |= COOP_ENEMY_GUEST_RUNS;
        if (pid > 0) o->flags |= ((uint32_t)pid << COOP_ENEMY_OWNER_SHIFT) & COOP_ENEMY_OWNER_MASK;
    }
    if (!coop_net_is_host() && e->spawned && e->native && e->guest_runs) o->flags |= COOP_ENEMY_GUEST_RUNS;  // (the host runs ours)
    if (e->hk_send_ns && plat_now_ns() - e->hk_send_ns < 600000000ull)  // (HITKIND)
        o->flags |= COOP_ENEMY_HITKIND | ((uint32_t)e->hk_kind << COOP_ENEMY_HIT_KIND_SHIFT) |
                    ((uint32_t)e->hk_pow << COOP_ENEMY_HIT_POW_SHIFT);
    if (e->mine) {
        uint64_t body = enemy_body(e->actor);
        if (body) {
            o->flags |= COOP_ENEMY_POS | enemy_look_flags(e->actor);
            memcpy(o->pos, (void *)(uintptr_t)(body + 0x1a0), 12);
            memcpy(o->rot, (void *)(uintptr_t)(body + 0x1d0), 16);
            for (int k = 0; k < 3; k++) o->pos[k] = isfinite(o->pos[k]) ? o->pos[k] : 0;
            for (int k = 0; k < 4; k++) o->rot[k] = isfinite(o->rot[k]) ? o->rot[k] : 0;
        } else if (e->mtx_awake && enemy_mtx_kind(e)) {  // (MTXPOS: awake, no body found: its actor matrix, feet and facing)
            float m[12];
            memcpy(m, (const void *)(uintptr_t)(e->actor + ACTOR_MTX), sizeof m);
            o->pos[0] = m[3], o->pos[1] = m[7], o->pos[2] = m[11];
            npc_mtx_quat(m, o->rot);
            bool ok = isfinite(o->pos[0]) && isfinite(o->pos[1]) && isfinite(o->pos[2]);
            for (int k = 0; k < 4; k++) ok = ok && isfinite(o->rot[k]);
            if (ok) o->flags |= COOP_ENEMY_POS | COOP_ENEMY_MTXPOS;
        }
        enemy_as_name(c, e->actor, o->as, sizeof o->as);
    }
}

// Followers get their AI back, actor pointers are dropped, totals stay (an area change, a load, the partner gone)
static void enemies_release_all(void) {
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        if (e->following && e->actor && enemy_alive(e)) follow_end(e);
        e->rel_actor = e->actor && enemy_alive(e) ? e->actor : 0, e->rel_uid = e->unit_id;  // (ENEMYHP: enemy_seen)
        e->following = false, e->actor = 0, e->nslots = 0, e->unfreeze = 0;
        e->mtx_follow = e->mtx_awake = false;
    }
    spawned_released();  // (run-time enemies: our natives are gone with the world, the copies too: forgotten, not deleted)
    pub_begin();
    memset(pub, 0, sizeof pub);
    pub_end();
}

// (coop_world.inc bloodmoon_frame) A blood moon: placed enemies may come back under the same HashId. The old damage
// totals carried into the new ones would kill them again.
static void cfb_blood_moon(void);  // (coop_gusts.inc)
static void enemies_generation(uint16_t serial) {
    if (!coop_net_set_enemy_generation(serial)) return;
    cfb_blood_moon();
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        e->own = e->own_base = e->remote_base = e->applied_remote = 0;
        e->inject_ns = e->hurt_ns = e->peer_hit_ns = 0, e->pend = 0;
        e->remote_known = false;
        int32_t life = e->actor && enemy_alive(e) ? (int32_t)LD32(e->actor + ENEMY_LIFE) : 0;
        e->base = e->last = life > 0 ? life : 0;
    }
}

// (rt_coop_frame: no world: loading, or the title screen)
static void enemies_not_in_world(void) {
    enemies_release_all();
    enemy_world_since = 0, enemy_area = 0;
}

static int env_int_once(const char *name, int *cache) {
    if (*cache < 0) {
        const char *e = getenv(name);
        *cache = e && atoi(e) > 0 ? atoi(e) : 0;
    }
    return *cache;
}

// (ENEMYHP, ported from the reference 0.6.2 runtime/coop/enemies.inc; the user's request 2026-12-12: "like Genshin Impact")
// Shared enemies get a percent more life per extra player in the session (50: 2 players 150 %, 3 players 200 %, 4
// players 250 %; 0: off, the game's own life). The host decides (Multiplayer > "Enemy life", settings coop_enemyhp;
// LARECOMP_COOP_ENEMYHP=N overrides it on that device) and sends it in its name packets (protocol 104; to a PC in the
// same field its 0.6 build reads: the PC applies the same rule); a guest uses the host's and leaves enemies at the
// game's own life until it has heard it. Each game raises a new actor's life itself, by the same rule: the shared life
// is `base - damage` in every game, so all need the same base. The count is the most players the host heard at once in
// this room, sent with the setting (protocol 104; a guest counts itself until it has heard it, a PC counts itself): a
// player who leaves or drops does not shrink it (the life does not go down mid-fight), a new room starts again at 1.
// When it grows or the host changes the setting, enemies already met follow (the damage taken is kept).
// Hits and kills stay the game's own (a raised life, not scaled damage: a scaled-back killing blow would come too late).
// Not raised: animals, Stal bodies (each game's body follows its own head; the heads are raised). Bosses, Guardians,
// Lynels and the rest are raised like any shared enemy (the PC does the same: a different rule would split the lives).
static uint32_t ehp_now = 100;  // (enemy_hp_pct: the percent for this frame)
static uint32_t enemy_hp_pct(void) {
    static int env = -2, said = -2;
    static unsigned n_max = 1, said_n;
    static uint32_t serial;
    if (env == -2) {
        const char *v = getenv("LARECOMP_COOP_ENEMYHP");
        env = v && *v ? atoi(v) : -1;
        if (env > COOP_ENEMY_HP_MAX) env = COOP_ENEMY_HP_MAX;
        if (env < -1) env = 0;
    }
    int mine = env >= 0 ? env : g_settings.coop_enemyhp;
    coop_net_set_enemy_hp(mine);  // (what we send when hosting)
    uint32_t room = coop_net_room_serial();
    if (room != serial) {  // (a new room: its players are counted again)
        if (n_max > 1) LOG("[coop] enemy life: a new room, the player count starts again\n");
        serial = room, n_max = 1, said_n = 0;
    }
    int per = coop_net_enemy_hp();
    if (per != said) {
        said = per;
        if (per < 0) LOG("[coop] enemy life: waiting for the host's setting\n");
        else LOG("[coop] enemy life: +%d%% per extra player%s\n", per, per ? "" : " (off)");
    }
    unsigned n = 1 + (unsigned)__builtin_popcount(coop_net_players(3.0));
    if (n > n_max) n_max = n;
    coop_net_set_enemy_hp_players(n_max);  // (what we send when hosting)
    // A guest goes by the host's count (it hears every player; a guest that joined later or came back counted fewer and
    // its enemies had less life than the others'); its own until it has heard it, or the larger one for a moment
    unsigned host_n = coop_net_enemy_hp_players(), use = host_n > n_max ? host_n : n_max;
    if (host_n) use = host_n;
    if (use != said_n) {
        said_n = use;
        if (per > 0) LOG("[coop] enemy life: %u players: enemies get %u%% of their life\n", use, 100 + per * (use - 1));
    }
    ehp_now = per <= 0 ? 100 : 100 + (uint32_t)per * (use - 1);
    return ehp_now;
}
// Set this actor's life to its share (life = the life read this frame; updated). Keeps the damage it has taken, and a
// drop since the last frame (a hit in the same frame) still reads as one.
static void enemy_hp_scale(Enemy *e, int32_t *life) {
    if (*life <= 0 || e->animal || stal_body_name(e->name)) return;
    uint32_t pct = ehp_now;
    if (e->hp_pct == pct) return;
    // (reference HPSETUP, its GitHub #110) An enemy loaded again starts in the game's first step (life 1) while its full
    // life is known from before: the extra life went onto that 1, then the game's set-up wrote its own life over it.
    // It waits until the game has set it up.
    if (!e->hp_pct && *life == 1 && e->raw > 1) return;
    if (!e->hp_pct && *life > e->raw) e->raw = *life;
    if (e->raw <= 0) return;
    int64_t want = (int64_t)e->raw * pct / 100;
    if (want > 100000) want = 100000;
    int64_t from = e->hp_pct ? e->base : e->raw;  // (a new actor has the game's own life; else ours at hp_pct)
    int64_t to = *life + (want - from);           // (lower too: the host turned it down; never kills)
    if (to < 1) to = 1;
    if (to > 100000) to = 100000;
    int32_t was = *life;
    if (to != *life) {
        *life = (int32_t)to;
        ST32(e->actor + ENEMY_LIFE, (uint32_t)*life);
    }
    e->base = (int32_t)want;
    e->last += *life - was;  // (moved with the life: a drop since the last frame is still counted below)
    if (e->hp_pct != pct && (pct != 100 || e->hp_pct))
        LOG("[coop] enemy %s %u life set to %u%%: %d (full %d -> %d)\n", e->name, e->hash, pct, *life, e->raw, e->base);
    e->hp_pct = pct;
}

static void enemies_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    static int off = -1, logon = -1, hitlog = -1, testhit = -1;
    static const CoopEnemyDamage none[1];
    if (env_off_once("LARECOMP_COOP_NO_ENEMIES", &off) || !enemies_ready()) return;
    enemies_init();
    // Shared with the host (guest) or with the partner (host); an extra guest's world is its own
    if (!coop_net_is_host() && coop_net_partner_id() != 0) {
        if (!load_on) spawned_drop_copies(c);  // (copies of the old partner's run-time enemies would run their own AI on)
        enemies_release_all();
        coop_net_set_enemies(none, 0);
        return;
    }
    // A save load: our damage totals are of the game before it. Kept, an enemy we had killed and the save has alive died
    // again (POCO, 2026-11-29: "life 72 -> 0 (their damage 0)"). Forgotten on this side only: the network keeps each
    // player's largest total, so it stays dead in the other players' games, and what they killed stays dead here.
    static uint32_t loads_seen;
    if (load_count != loads_seen) {
        loads_seen = load_count;
        int hurt = 0;
        for (int i = 0; i < enemy_count; i++) hurt += enemies[i].own != 0;
        enemies_release_all();
        // The reload after our player's death, with another player still in the world: kept, so that what we hurt or
        // killed is the same here as in theirs (with the totals forgotten only our own enemies were whole again: POCO +
        // S23, 2026-11-30). The enemies that come back get their life from the totals (below).
        static int off = -1;
        if (!env_off_once("LARECOMP_COOP_NO_DEATHKEEP", &off) && revive_reloading() && coop_net_players(5.0)) {
            if (hurt) LOG("[coop] enemies: the reload after our death: our damage to %d of them kept\n", hurt);
        } else {
            memset(enemies, 0, sizeof enemies);
            enemy_count = 0;
            if (hurt) LOG("[coop] enemies: a save is being loaded: our damage to %d of them forgotten\n", hurt);
        }
    }
    if (load_on) {
        coop_net_set_enemies(none, 0);
        enemy_world_since = 0;
        return;
    }
    uint64_t now = plat_now_ns();
    uint32_t here = local_area();
    if (!enemy_world_since) enemy_world_since = now;
    if (here != enemy_area) {  // (only a load or an area change drops the pointers; the totals stay)
        enemies_release_all();
        enemy_area = here, enemy_world_since = now;
    }
    if (now - enemy_world_since < ENEMY_SETTLE_NS) return;
    enemy_cur_c = c;
    memcpy(enemy_cur_me, me, sizeof enemy_cur_me);
    if (now >= enemy_scan_ns) {
        enemy_scan_ns = now + ENEMY_SCAN_NS;
        walk_actors(c, LD64(pinfo + PINFO_PLAYER), enemy_want, enemy_seen);
    }
    spawned_frame(c, now, me);  // (run-time enemies: names out, copies made and removed, twins removed; twice a second)
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        if (e->actor && !enemy_alive(e)) {
            LOG("[coop] enemy %s %u gone (own damage %u)\n", e->name, e->hash, e->own);
            if (e->spawned && !e->native && e->last <= 0) e->dead = true;  // (killed here: not made again)
            // (a copy the game removes soon after it was made is not made again at once: 30 s, else 5 s)
            if (e->spawned && !e->native)
                e->retry_ns = now + (now - e->born_ns < 10000000000ull ? 30000000000ull : 5000000000ull);
            e->actor = 0, e->following = false, e->nslots = 0, e->mtx_follow = false;
        }
        if (!e->actor) continue;
        if (e->unfreeze && !e->following) {  // (a wrapper still running when it stopped following may have set the bit)
            e->unfreeze--;
            ST8(e->actor + ENEMY_FLAGS, LD8(e->actor + ENEMY_FLAGS) & ~ENEMY_SKIP_AI);
        }
        int32_t life = (int32_t)LD32(e->actor + ENEMY_LIFE);
        // LARECOMP_COOP_ENEMYPOS=1 (a probe): where each enemy is, what it plays, and where the other side has it, twice a second
        static int poslog = -1;
        // (a body-less enemy is logged too: "body none", with the matrix position)
        if (env_off_once("LARECOMP_COOP_ENEMYPOS", &poslog) && net_frames % 15 == 0) {
            uint64_t b = enemy_body(e->actor);
            float q[3] = {0}, r[4];
            double age = 99;
            char as[32] = "", cur[64];
            bool sent = coop_net_remote_enemy_pos(e->hash, q, r, &age, as, sizeof as);
            enemy_as_name(c, e->actor, cur, sizeof cur);
            const float *am = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
            const float bpv[3] = {am[3], am[7], am[11]}, *bp = b ? (const float *)(uintptr_t)(b + 0x1a0) : bpv;
            float ax = me[0] - am[3], az = me[2] - am[11], dme = sqrtf(ax * ax + az * az) + 1e-3f, fm = (am[2] * ax + am[10] * az) / dme;
            float doth = 1e9f, fo = 0;
            for (int f = 0; f < FIGURES; f++) {
                if (fig[f].pid < 0 || !fig[f].o.actor) continue;
                float ox = fig[f].pos[0] - am[3], oz = fig[f].pos[2] - am[11], d = sqrtf(ox * ox + oz * oz) + 1e-3f;
                if (d < doth) doth = d, fo = (am[2] * ox + am[10] * oz) / d;
            }
            LOG("[coop] epos %u %s %s%s %.2f %.2f %.2f face me %.2f (%.1f m) other %.2f (%.1f m) %s %s life %d | sent %s %.2f %.2f %.2f %s age %.2f\n", e->hash,
                e->mine ? "run" : e->following ? "follow" : "own", b ? "body" : "none", e->spawned ? (e->native ? " spawned-native" : " spawned-copy") : "",
                bp[0], bp[1], bp[2], fm, dme, fo, doth, e->tgt_partner ? "AV" : "-", cur, life,
                sent ? "yes" : "no", q[0], q[1], q[2], as, age);
        }
        // LARECOMP_COOP_TESTHIT=N (tests): every few frames N off the life of each enemy in a fight's range with a body, as
        // the game takes our player's hits off it (with a bot hitting the same enemy: whose hits get counted)
        if (env_int_once("LARECOMP_COOP_TESTHIT", &testhit) > 0 && e->actor && life > 2 * testhit && enemy_body(e->actor)) {
            static uint32_t turn;
            float tp[3];
            if (turn++ % 7 == 0 && enemy_dist(e->actor, me, tp) < 60.0f) {
                ST32(e->actor + ENEMY_LIFE, (uint32_t)(life - testhit));
                life -= testhit, e->test_sum += testhit;
                LOG("[coop] testhit %u: %d (sum %d, own %u, pend %d)\n", e->hash, testhit, e->test_sum, e->own, e->pend);
            }
        }
        // LARECOMP_COOP_HITLOG=1: the life and the received-hit record, every frame for 1 s from a change of life, a hit in
        // the record or an injected one (whose hit was it, with both players hitting one enemy)
        if (env_off_once("LARECOMP_COOP_HITLOG", &hitlog)) {
            uint64_t r = LD64(e->actor + ENEMY_RECEIVER);
            uint32_t dmg = in_window(r) ? LD32(r + 0x44) : 0, kind = in_window(r) ? LD32(r + 0x54) : 0;
            if (life != e->log_life || dmg || e->inject_ns == now) e->log_until = now + 1000000000ull;
            if (e->inject_ns && now - e->inject_ns < 1000000000ull) e->log_until = now + 1000000000ull;
            if (now < e->log_until)
                LOG("[coop] hit %u: life %d (was %d), last %d, own %u, theirs %u, record: damage %u kind %u state %u, injected %.2f s "
                    "ago, %s\n", e->hash, life, e->log_life, e->last, e->own, coop_net_remote_damage(e->hash), dmg, kind,
                    in_window(r) ? LD32(r + 0x5c) : 0, e->inject_ns ? (now - e->inject_ns) * 1e-9 : -1.0,
                    e->mine ? "ours" : "theirs");
            e->log_life = life;
        }
        // A just-created enemy can still read life 1 until the game sets its real life: the full life is the highest
        // seen, so a late initialisation only raises it (it once cut a fresh Bokoblin from 13 to 1)
        if (life > e->base && life <= 100000) {
            if (e->base) LOG("[coop] enemy %s %u full life %d -> %d\n", e->name, e->hash, e->base, life);
            e->base = e->last = life;
            e->raw = life, e->hp_pct = 0;  // (ENEMYHP) the game's own full life: raised again below
        }
        uint32_t remote = coop_net_remote_damage(e->hash);
        // Back from 0 to life (reference: a Stal enemy that gets up): a new life, both totals count from now. Kept, the
        // other player's old damage killed it again every time.
        if (e->last == 0 && life > 0 && e->base > 0) {
            e->own_base = e->own, e->remote_base = remote, e->base = life;
            e->pend = 0, e->inject_ns = 0;
            LOG("[coop] enemy %s %u got up again: life %d (a new life: earlier damage no longer counts)\n", e->name, e->hash, life);
            // (ENEMYHP) the new life is the game's own: raised again below, the same way in every game. (The PC keeps the
            // old raised base and the game's life; with two phones the runner's copy then died at the game's own life.)
            e->last = life, e->hp_pct = 0;
            if (life > e->raw) e->raw = life;
        }
        // (ENEMYHP) more life with more players (enemy_hp_scale); not while a new copy of a run-time enemy settles
        if (!(e->spawned && !e->native && now - e->born_ns < 1500000000ull)) enemy_hp_scale(e, &life);
        if (!e->mine && hitkind_on()) {  // (HITKIND) a hit in the receiver of a copy the other game runs: kept
            uint64_t hr = LD64(e->actor + ENEMY_RECEIVER);
            if (in_window(hr) && (int32_t)LD32(hr + 0x44) > 0 && LD32(hr + 0x54) < 32) {
                uint32_t pw = LD32(hr + 0x7c);
                e->hk_kind = (uint8_t)LD32(hr + 0x54), e->hk_pow = (uint8_t)(pw > 31 ? 31 : pw);
                e->hk_seen_ns = now;
            }
        }
        if (life < e->last) {  // (a drop: first the point of the injected hit, the rest is our player's damage)
            int32_t drop = e->last - life, theirs = drop < e->pend ? drop : e->pend;
            e->pend -= theirs, drop -= theirs;
            if (drop) {
                e->own += (uint32_t)drop;
                e->hurt_ns = now;
                if (poslog) {
                    uint64_t r = LD64(e->actor + ENEMY_RECEIVER);
                    if (in_window(r))
                        LOG("[coop] ehit %u: damage %u power %u kind %u src %u f6c %u f7c %u f8c %x level %u\n", e->hash, LD32(r + 0x44),
                            LD32(r + 0x48), LD32(r + 0x54), LD32(r + 0x5c), LD32(r + 0x6c), LD32(r + 0x7c), LD32(r + 0x8c), LD32(r + 0x40));
                }
                LOG("[coop] enemy %s %u hit here: life %d -> %d (own damage %u%s)\n", e->name, e->hash, e->last, life, e->own,
                    theirs ? ", the other player's hit in the same frame" : "");
                if (!e->mine && e->hk_seen_ns && now - e->hk_seen_ns < 150000000ull && hitkind_on()) {
                    e->hk_send_ns = now;
                    LOG("[coop] enemy %s %u: our hit was kind %u power %u: sent (HITKIND)\n", e->name, e->hash, e->hk_kind,
                        e->hk_pow);
                }
            }
        }
        e->last = life;
        if (e->remote_known && remote > e->applied_remote) e->peer_hit_ns = now;
        e->remote_known = true;
        if (e->spawned) spawned_owner(c, e, now);
        else enemy_owner(c, e, now);
        int64_t target = (int64_t)e->base - (int64_t)(e->own - e->own_base) -
                         (int64_t)(remote > e->remote_base ? remote - e->remote_base : 0);
        if (target < 0) target = 0;
        // A dormant enemy (far away: no physics body yet) still reads life 1, not its real life: the other player's
        // damage waits until it wakes (a write of 0 then killed every far Bokoblin the host had hurt)
        // (An awake one with no body found, a surfaced Chuchu, is active too: it is shared by its matrix, enemy_mtx_awake.)
        bool active = (e->spawned ? enemy_body_kept(e) : enemy_body(e->actor)) != 0;
        if (!active && enemy_mtx_kind(e)) active = enemy_mtx_awake(c, e, now);
        if (e->last > 0) stal_rise(c, e, now);
        if (!active) {
            e->inject_ns = 0, e->pend = 0;
            e->seen_ns = now;
            // (a run-time copy stays frozen until spawned_frame removes it or it is ours to run; one of our own gets its AI back)
            if (e->following && (!e->spawned || e->native || e->mine)) {
                follow_end(e), e->following = false;
                LOG("[coop] enemy %s %u: inactive while it followed, AI on again\n", e->name, e->hash);
            }
            continue;
        }
        // A copy of a run-time enemy that we just made reads life 1 until the game has initialised it: with the other
        // player's damage applied to that it died at once (reference). No life writes for 1.5 s (it still follows).
        bool settling = e->spawned && !e->native && now - e->born_ns < 1500000000ull;
        // (a Stal body's life is not its fate: it gets up while its head lives; the heads are shared)
        if (settling || stal_body_name(e->name)) {
            e->inject_ns = 0, e->pend = 0;
        } else if (life > target) {
            // The other player's damage is written to the life. On the runner's copy, the real enemy, all but its last
            // point: that one goes in as a received hit, so the enemy reacts (flinch, wakes up, dies its way). With the
            // whole damage as the hit (the reference's way), our player's hit in the 0.3 s it may take was overwritten
            // and lost, or counted twice; now only that one point is ever in doubt (pend). Not applied after 0.3 s (a
            // state that ignores hits): the point is written too. The follower's copy has no AI to react.
            if (life - e->pend > target && e->mine && remote > e->applied_remote && inject_on()) {
                int hk_kind = 15, hk_pow = 2;
                bool hk = enemy_their_hit(e, &hk_kind, &hk_pow);
                ST32(e->actor + ENEMY_LIFE, (uint32_t)(target + 1));
                if (hk) enemy_inject_as(e, 1, hk_kind, hk_pow);
                else enemy_inject(e, 1, 15);
                e->inject_ns = now, e->pend = 1;
                e->last = (int32_t)target + 1;
                LOG("[coop] enemy %s %u hit by the other player: life %d -> %lld as a hit (their damage %u)\n", e->name,
                    e->hash, life, (long long)target, remote);
                if (hk) LOG("[coop] enemy %s %u: their hit replayed as kind %d power %d (HITKIND)\n", e->name, e->hash, hk_kind,
                            hk_pow);
            } else if (e->pend && life == target + 1 && now - e->inject_ns < 300000000ull) {
                // (waiting for the game to apply the hit)
            } else {
                ST32(e->actor + ENEMY_LIFE, (uint32_t)target);
                e->last = (int32_t)target;
                LOG("[coop] enemy %s %u hit by the other player: life %d -> %lld (their damage %u)%s\n", e->name, e->hash,
                    life, (long long)target, remote, e->pend ? " (the hit was ignored)" : "");
                if (e->pend) enemy_inject_withdraw(e);
                e->inject_ns = 0, e->pend = 0;
            }
        } else {
            e->inject_ns = 0, e->pend = 0, e->rec_kept = false;
        }
        e->applied_remote = remote;
        if (!e->mine) {
            enemy_follow(c, e, e->last, now);
        } else if (e->following) {  // it became ours: our AI takes over where the other side had it
            // Taken over mid-fight, our frozen AI is still in its pre-fight state and stood idle until hit (reference):
            // a received hit of no damage wakes it.
            follow_end(e);
            e->following = false;
            enemy_woken(c, e, now);
        } else if (e->last > 0) {
            enemy_wake_check(c, e, now);
        }
        if (e->following) enemy_look_follow(e);
        else e->look_obj = 0;
        if (e->mine && !e->following && e->last > 0 && !e->animal) enemy_target_frame(c, e, now);  // (the other players as targets)
        else e->tgt_partner = false;
        e->seen_ns = now;
    }
    // What goes into the packet (COOP_ENEMY_MAX entries; the list up to COOP_ENEMY_LOCAL_MAX: the enemies in every packet, the
    // townspeople, the animals and the host's other enemies in turns: coop_net.c enemy_view), in this order:
    //  1. enemies our player hurt in the last 5 s (loaded or not: a kill must reach the other side even when the dead
    //     enemy is already gone here);
    //  2. the loaded ones, the ones we run first, then nearest first - leaving ENEMY_KEEP_SLOTS free while there are
    //     unloaded hurt ones;
    //  3. in turns, enemies no longer loaded that our player hurt (so the peer still gets their totals: a dead enemy
    //     stays dead when the peer arrives later). Untouched unloaded enemies are not sent.
    static int order[ENEMY_TABLE];
    static float dist[ENEMY_TABLE];
    static bool sent[ENEMY_TABLE];
    static int rotate;
    int n = 0, picked = 0, fixed = 0;
    memset(sent, 0, sizeof sent);
    CoopEnemyDamage out[COOP_ENEMY_LOCAL_MAX];
    for (int i = 0; i < enemy_count && picked < COOP_ENEMY_MAX; i++)
        if (enemies[i].hurt_ns && now - enemies[i].hurt_ns < ENEMY_HURT_FIRST_NS) {
            enemy_entry(c, &enemies[i], &out[picked++]);
            sent[i] = true;
        }
    int unloaded_hurt = 0;
    for (int i = 0; i < enemy_count; i++)
        if (!enemies[i].actor && enemies[i].own && !sent[i]) unloaded_hurt++;
    int loaded_max = COOP_ENEMY_MAX - (unloaded_hurt < ENEMY_KEEP_SLOTS ? unloaded_hurt : ENEMY_KEEP_SLOTS);
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].actor && !sent[i]) {
            float p[3];
            // (a run-time enemy of ours the other side runs: it needs our entry - LOADED, "you run it" - to go on)
            bool lent = enemies[i].spawned && enemies[i].native && enemies[i].guest_runs;
            dist[i] = enemy_dist(enemies[i].actor, me, p) + (enemies[i].mine || lent ? 0.0f : 100000.0f) + (enemies[i].animal && !lent ? 200000.0f : 0.0f);
            int k = n++;  // insertion sort by distance (a few dozen at most)
            while (k > 0 && dist[order[k - 1]] > dist[i]) order[k] = order[k - 1], k--;
            order[k] = i;
        }
    for (int j = 0; j < n && picked < loaded_max; j++) {
        if (dist[order[j]] >= 200000.0f) break;  // (animals come last)
        enemy_entry(c, &enemies[order[j]], &out[picked++]);
        sent[order[j]] = true;
    }
    for (int j = 0; j < enemy_count && picked < COOP_ENEMY_MAX; j++) {
        rotate = (rotate + 1) % enemy_count;
        Enemy *e = &enemies[rotate];
        if (e->actor || !e->own || sent[rotate]) continue;
        enemy_entry(c, e, &out[picked++]);
        sent[rotate] = true;
    }
    for (int j = 0; j < n && picked < COOP_ENEMY_MAX; j++)  // (slots left over: more loaded ones)
        if (!sent[order[j]] && !enemies[order[j]].animal) {
            enemy_entry(c, &enemies[order[j]], &out[picked++]);
            sent[order[j]] = true;
        }
    fixed = picked;
    picked += npc_frame(c, pinfo, me, out + picked, COOP_ENEMY_LOCAL_MAX - picked);
    for (int j = 0, beasts = 0; j < n && picked < COOP_ENEMY_LOCAL_MAX && beasts < ANIMAL_SLOTS; j++)
        if (!sent[order[j]]) {
            beasts += enemies[order[j]].animal;
            enemy_entry(c, &enemies[order[j]], &out[picked++]);
            sent[order[j]] = true;
        }
    if (coop_net_is_host()) {  // (the rest for coop_net, which picks each guest's 16 from this list)
        for (int j = 0; j < n && picked < COOP_ENEMY_LOCAL_MAX; j++)
            if (!sent[order[j]]) {
                enemy_entry(c, &enemies[order[j]], &out[picked++]);
                sent[order[j]] = true;
            }
        for (int j = 0; j < enemy_count && picked < COOP_ENEMY_LOCAL_MAX; j++)
            if (!enemies[j].actor && enemies[j].own && !sent[j]) {
                enemy_entry(c, &enemies[j], &out[picked++]);
                sent[j] = true;
            }
    }
    coop_net_set_enemies_turns(out, picked, fixed);
    // For the job threads: the followers, with what a put-back needs
    pub_begin();
    int f = 0;
    for (int i = 0; i < enemy_count && f < FOLLOW_MAX; i++) {
        const Enemy *e = &enemies[i];
        if (!e->following || !e->actor || !e->nslots) continue;
        FollowPub *q = &pub[f++];
        q->actor = e->actor, q->vtable = e->vtable, q->unit = e->unit, q->unit_id = e->unit_id, q->body = e->body;
        q->look_obj = e->look_obj, q->look_req = e->look_req;
        q->mtx = e->mtx_follow && !e->body;  // (no body: the put-back after a thawed job writes the actor matrices)
        memcpy(q->shown, e->shown, sizeof q->shown), memcpy(q->rot, e->rot, sizeof q->rot);
    }
    for (int k = f; k < FOLLOW_MAX; k++) memset(&pub[k], 0, sizeof pub[k]);
    pub_end();
    if (env_off_once("LARECOMP_COOP_ENEMYLOG", &logon) && now - enemy_log_ns > 10000000000ull) {
        enemy_log_ns = now;
        int loaded = 0, run = 0, fol = 0;
        for (int i = 0; i < enemy_count; i++)
            loaded += enemies[i].actor != 0, run += enemies[i].actor && enemies[i].mine, fol += enemies[i].following;
        LOG("[coop] enemies: %d tracked, %d loaded, %d run here, %d following; thawed job calls %u %u %u %u %u %u; "
            "sent %d entries; run-time: %d ours, %d copies\n", enemy_count, loaded, run, fol, thaw_calls[0], thaw_calls[1],
            thaw_calls[2], thaw_calls[3], thaw_calls[4], thaw_calls[5], picked, sp_count(true), sp_count(false));
    }
}

// (coop_reset: the game rebooted, its actors and guest memory are gone: nothing is touched)
static void enemies_reset(void) {
    memset(enemies, 0, sizeof enemies);
    memset(pub, 0, sizeof pub);
    enemy_count = 0;
    enemy_scan_ns = enemy_world_since = enemy_log_ns = 0;
    enemy_area = 0;
    enemy_hash_mem = 0;
    enemy_hashid_ok = -1;
}
