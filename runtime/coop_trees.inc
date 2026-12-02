// Part of runtime/coop.c (included there, same translation unit): trees cut down in one game fall in the others too, their
// hit marks and the felled trunks (logs) follow.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/trees.inc (tree_*, trunk_*, trees_frame). Not ported: the `coop tree` / `coop treecut` /
// `coop treehit` / `coop trunk` dev commands, the trunk dump and the "tip over" test.
// Wire: COOP_EV_TREE 18, COOP_EV_TREE_HIT 21, COOP_EV_TRUNK 20 (coop_net.h, validated there: coop_tree_ok, coop_tree_hit_ok,
// coop_trunk_ok); the host relays them to every world player, so it is the same for up to 4 players.
//
// Rule: a placed tree is an actor with a map HashId and the AI class LumberjackTree (also signboards / scaffolds); ai =
// 0x7000951a50(actor). ai+0x24c byte = 1 once it fell (written only by the fell); ai+0x2b8 -> float[3] fall direction;
// ai+0x2dc byte = felled at once (a bomb); ai+0x38 = the cut-state object. The fell is 0x700095157c(ai): it spawns the stump
// and the log itself (it returns at once while actor+0x694 != 0). Trees have no save flag: a cut tree grows back when its
// area reloads, so only the live fall is shared.
// - Sender: three times a second the trees within CTREE_NEAR_M of our Link are looked at; a fell flag going 0 -> 1 is sent
//   (unless we felled it for another player), and so is a new stump right where a watched tree stood (a real cut can swap the
//   tree for stump and log between two looks). Receiver: the same tree (HashId) is felled the game's way, from the frame
//   (never inside the event: events only queue); a tree not loaded here yet waits (120 s), one loaded but farther than our
//   watch circle is looked for by HashId now and then.
// - Hits: the life of the standing trees within 30 m of our Link is read 3 times a second; a drop is sent (COOP_EV_TREE_HIT)
//   and the other games set the same life on their tree and play its cut marks (0x7001164cb4), so the tree falls where the
//   last hit lands. (The reference reads every tree in its circle; here only those near our Link, where an axe can be.)
// - Trunks: the fell makes each game spawn its own <tree>_Trunk with its own physics. One game owns each trunk: first the one
//   whose player cut the tree, later whichever game's player moves it (claim generations, a tie: the lower player id). The
//   owner sends the trunk's pose (COOP_EV_TRUNK) every 33 ms while it moves and once more when it rests; the others hold their
//   own trunk of the same tree there with the game's RigidBody setTransform + setLinearVelocity (coop_switches.inc's cop_rb_*),
//   and put it at the rest pose at the end. A trunk cut into pieces in one game breaks the others' copy the game's way (the
//   fallen-tree AI's wood drop; else deleted).
// Only polling and guest calls, no function hooks: the same in Recompiled and Native mode. Every game pointer is checked with
// in_window and dropped on a load / area change (cop_gate's generation). The code is checked word by word first (1.9.0 only).
// SAVAGEWIND_COOP_TREES=0: off (all of it); _TREEHITS=0: no hit marks; _TREESTUMP=0: no send on a new stump; _TREEREMOVE=0: a
// tree that refuses the fell for 5 s stays; _TRUNKS=0: no trunk sync; _TRUNKWOOD=0 (and _BREAK_LOOT=0): a broken trunk is
// deleted without its wood. LARECOMP_COOP_TREELOG=1: a status line a minute.
//
// Game side (1.9.0): trunk body: the actor's main havok body *(*(actor+0x190)+0x78), its wrapper at body+0x18, flags +0x68
// (bit 3: in the physics world); the RigidBody enable is 0x70012d1fa4(rb). LumberjackFallenTree AI: the actor's AI manager
// *(actor+0x558) (count +0x78, list +0x80); its current child at ai+0x1c / list +0x30.
#define CTREE_AI_VT 0x7001c71338ull
#define CTREE_A_AI 0x7000951a50ull    // (x0 tree actor) -> the LumberjackTree AI, or 0
#define CTREE_A_FELL 0x700095157cull  // (x0 ai)
#define CTREE_A_HIT 0x7001164cb4ull   // LumberjackTree's cut marks and hit reaction
#define CTRUNK_A_ENABLE 0x70012d1fa4ull
#define CTRUNK_FALLEN_AI_VT 0x7001c711a8ull
#define CTRUNK_LOG_CHILD_VT 0x7001c8b7c8ull
#define CTRUNK_A_TO_LOG 0x700094e4dcull
#define CTRUNK_A_WEAPON_LIFE 0x70007b5b1cull
#define CTRUNK_A_DROP_COMPONENT 0x70007ac74cull
#define CTRUNK_A_BREAK_STATE 0x70007b5b44ull
#define CTRUNK_A_REQUEST_DROP 0x7000bdc1f0ull
#define CTRUNK_A_BREAK_ACTOR 0x7000aa5330ull
#define CTREE_NEAR_M 80.0f       // trees this close to our Link are watched
#define CTREE_HIT_M 30.0f        // ... and their life read this close (an axe cut is made right next to the Link)
#define CTREE_MAX 768
#define CTREE_PENDING 32
#define CTREE_SCAN_NS 500000000ull
#define CTREE_NEW_BUDGET 64      // trees whose AI / HashId are resolved in one look (the rest in the next)
#define CTREE_WAIT_NS 120000000000ull
#define CTRUNK_MAX 16
#define CTRUNK_SEND_NS 100000000ull  // (the reliable queue carries the chests too; the follower extrapolates)
#define CTRUNK_REST_NS 1000000000ull
#define CTRUNK_STILL_MS 0.08f
#define CTRUNK_CLAIM_M 0.6f      // a follower's trunk ended a frame this far from where we put it: our player moved it
#define CTRUNK_CALM_NS 2000000000ull
#define CTRUNK_FELLED_NS 30000000000ull

static int ctree_sw_c = -1, ctree_hits_c = -1, ctree_stump_c = -1, ctree_remove_c = -1, ctrunk_c = -1, ctrunk_wood_c = -1;
static bool ctrees_on(void) { return cop_on("SAVAGEWIND_COOP_TREES", &ctree_sw_c); }
static bool ctree_hits_on(void) { return cop_on("SAVAGEWIND_COOP_TREEHITS", &ctree_hits_c); }
static bool ctrunks_on(void) { return ctrees_on() && cop_on("SAVAGEWIND_COOP_TRUNKS", &ctrunk_c); }
static bool ctrunk_wood_on(void) { return brk_loot_on() && cop_on("SAVAGEWIND_COOP_TRUNKWOOD", &ctrunk_wood_c); }

// The first word of every function called: nothing runs when the code differs (1.9.0 only)
static bool ctree_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        static const struct { uint64_t addr; uint32_t word; } want[] = {
            {CTREE_A_AI, 0xa9bc7bfdu}, {CTREE_A_FELL, 0xa9bd7bfdu}, {CTREE_A_HIT, 0x79402008u}, {CTRUNK_A_ENABLE, 0xd100c3ffu}};
        ok = 1;
        for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
            if (LD32(G(want[i].addr)) != want[i].word) ok = 0;
        if (!ok) LOG("[coop] trees: 1.9.0's code differs: off\n");
    }
    return ok > 0;
}
static bool ctrunk_wood_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        static const struct { uint64_t addr; uint32_t word; } want[] = {
            {CTRUNK_A_TO_LOG, 0xa9be7bfdu},        {CTRUNK_A_WEAPON_LIFE, 0x91353000u}, {CTRUNK_A_DROP_COMPONENT, 0xf947c800u},
            {CTRUNK_A_BREAK_STATE, 0x52820108u},   {CTRUNK_A_REQUEST_DROP, 0xa9be7bfdu}, {CTRUNK_A_BREAK_ACTOR, 0x39419008u}};
        ok = 1;
        for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
            if (LD32(G(want[i].addr)) != want[i].word) ok = 0;
        if (!ok) LOG("[coop] trees: the trunk wood code differs: broken trunks are deleted without wood\n");
    }
    return ok > 0;
}

// A tree-like actor (a tree, a signboard, a scaffold, a banana lookout, a mossy rock tree) that is not a stump or a trunk
static bool ctree_name(const char *n) {
    if (strncmp(n, "Obj_Tree", 8) && strncmp(n, "FldObj_SignboardWood_", 21) && strncmp(n, "FldObj_ScaffoldWood_", 20) &&
        strncmp(n, "FldObj_EnemyLookoutBanana", 25) && strncmp(n, "FldObj_RockLayerMossTree", 24))
        return false;
    return !strstr(n, "_Stump") && !strstr(n, "_Trunk");
}
static bool ctrunk_name(const char *n) {
    size_t l = strlen(n);
    return l > 6 && !strcmp(n + l - 6, "_Trunk");
}
static bool ctree_stump_name(const char *n) { return !strncmp(n, "Obj_Tree", 8) && strstr(n, "_Stump"); }
static int ctree_want(const char *n) { return ctree_name(n) || ctree_stump_name(n) || ctrunk_name(n) ? 0 : -1; }

struct CTree {
    uint64_t actor, unit, ai;
    uint32_t unit_id, hash;
    uint8_t fell, fell0;  // (fell0: down when we first saw it: its trunk is not one we watch)
    float x, z;
    int32_t life;
};
static struct CTree ctree[CTREE_MAX], ctree_new[CTREE_MAX];
static int ctree_n, ctree_new_n;
static uint32_t ctree_applied[64];  // hashes we felled for another player (no echo)
static int ctree_applied_next;
static uint32_t ctree_sent[32];     // hashes we sent (once per tree)
static int ctree_sent_next;
static uint32_t ctree_stumps_seen[64];
static int ctree_stumps_next;
static struct { uint64_t actor; uint32_t id; float x, z; } ctree_stump_new[16];
static int ctree_stump_new_n;
static struct { uint32_t hash; float dir[3]; uint8_t instant; uint64_t until_ns, fail_ns, born_ns; } ctree_wait[CTREE_PENDING];
static struct { CoopTreeHit hit; uint64_t until_ns; } ctree_hits[CTREE_PENDING];
static int ctree_hit_n;
static uint64_t ctree_hit_mem;
static uint32_t ctree_gen;
static bool ctree_first_scan = true;
static uint64_t ctree_scan_ns, ctree_far_ns, ctree_said_ns;
static Cpu *ctree_cur;
static float ctree_me[3];
static int ctree_budget, ctree_far_budget;
static struct { int names, far, noai, nohash; } ctree_diag;
static struct { uint64_t actor, next_ns; uint32_t id; } ctree_no[128];  // looked at, no tree AI / HashId (asked again in 10 s)
static int ctree_no_next;

static bool ctree_in(const uint32_t *list, int n, uint32_t h) {
    for (int i = 0; i < n; i++)
        if (list[i] == h) return true;
    return false;
}
static bool ctree_ai_ok(uint64_t ai) { return in_window(ai) && in_window(ai + 0x300) && LD64(ai) == G(CTREE_AI_VT); }
static bool ctree_alive(const struct CTree *t) {
    return cop_alive(t->actor, t->unit, t->unit_id) && in_window(t->actor + 0x700) && ctree_ai_ok(t->ai);
}
static uint64_t ctree_ai(Cpu *c, uint64_t actor) {
    Cpu saved = *c;
    c->x[0] = actor;
    guest_call(c, G(CTREE_A_AI));
    uint64_t ai = c->x[0];
    *c = saved;
    return ctree_ai_ok(ai) ? ai : 0;
}
static bool ctree_fn_ok(uint64_t fn) { return fn >= G(0x7000000000ull) && fn < G(0x7003000000ull); }

// Fell this tree the game's way. False: not possible now (already down, no cut state yet, busy).
static bool ctree_fell(Cpu *c, const struct CTree *t, const float dir[3], uint8_t instant, bool for_other) {
    if (!ctree_alive(t) || LD8(t->ai + 0x24c) || LD32(t->actor + 0x694) || !in_window(LD64(t->ai + 0x38))) return false;
    uint64_t d = LD64(t->ai + 0x2b8);
    if (in_window(d) && in_window(d + 12) && (dir[0] != 0 || dir[2] != 0)) memcpy((void *)(uintptr_t)d, dir, 12);
    ST8(t->ai + 0x2dc, instant);
    if (for_other) ctree_applied[ctree_applied_next] = t->hash, ctree_applied_next = (ctree_applied_next + 1) % 64;
    Cpu saved = *c;
    c->x[0] = t->ai;
    guest_call(c, G(CTREE_A_FELL));
    *c = saved;
    return true;
}
static const char *ctree_why_not(const struct CTree *t) {
    if (!ctree_alive(t)) return "tree gone";
    if (LD8(t->ai + 0x24c)) return "already down";
    if (LD32(t->actor + 0x694)) return "tree busy";
    if (!in_window(LD64(t->ai + 0x38))) return "no cut state yet";
    return "?";
}

// ---- hit marks. The actor's life: vfunc +0x2b8 gives its address, vfunc +0xf0 the maximum
static uint64_t ctree_life_ptr(Cpu *c, const struct CTree *t) {
    if (LD8(t->ai + 0x24c)) return 0;
    uint64_t vt = LD64(t->actor), fn = in_window(vt + A_ACTOR_LIFE_VF + 8) ? LD64(vt + A_ACTOR_LIFE_VF) : 0;
    if (!ctree_fn_ok(fn)) return 0;
    Cpu saved = *c;
    c->x[0] = t->actor;
    guest_call(c, fn);
    uint64_t life = c->x[0];
    *c = saved;
    return life >= t->actor && life < t->actor + 0x2000 && in_window(life + 3) ? life : 0;
}
static int32_t ctree_max_life(Cpu *c, const struct CTree *t) {
    uint64_t vt = LD64(t->actor), fn = in_window(vt + 0xf8) ? LD64(vt + 0xf0) : 0;
    if (!ctree_fn_ok(fn)) return 0;
    Cpu saved = *c;
    c->x[0] = t->actor;
    guest_call(c, fn);
    int32_t max = (int32_t)c->x[0];
    *c = saved;
    return max;
}
static bool ctree_hit_reaction(Cpu *c, const struct CTree *t, int32_t damage, const float from[2]) {
    uint64_t cut = LD64(t->ai + 0x38);
    if (LD8(t->ai + 0x240) || LD32(t->actor + 0x694) || !in_window(cut) || !in_window(cut + 0x50) || LD64(cut + 0x38) != t->actor)
        return false;
    uint64_t stump = LD64(t->ai + 0x1f0), trunk = LD64(t->ai + 0x198);
    if (!in_window(stump) || !in_window(trunk)) return false;
    int32_t max = ctree_max_life(c, t);
    if (max <= 0 || damage <= 0 || damage > max) return false;
    if (!ctree_hit_mem) ctree_hit_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    if (!ctree_hit_mem) return false;
    float pos[3] = {from[0], cop_f(t->actor + ACTOR_MTX + 28), from[1]};
    memcpy((void *)(uintptr_t)ctree_hit_mem, pos, sizeof pos);
    float ratio = (float)damage / (float)max;
    Cpu saved = *c;
    memset(&c->v[0], 0, 16);
    memcpy(&c->v[0], &ratio, sizeof ratio);
    c->x[0] = cut, c->x[1] = ctree_hit_mem, c->x[2] = 0;  // a normal cut, no automatic fell
    c->x[3] = stump, c->x[4] = trunk, c->x[5] = 0;        // no local attacker for the effect
    c->x[6] = 1, c->x[7] = 0;
    guest_call(c, G(CTREE_A_HIT));
    *c = saved;
    return true;
}
// Compare consecutive looks (send a drop), then apply each waiting hit to the tree
static void ctree_hits_scan(Cpu *c, struct CTree *t, uint32_t here, uint64_t now) {
    uint64_t ptr = ctree_life_ptr(c, t);
    int32_t life = ptr ? (int32_t)LD32(ptr) : 0;
    if (life <= 0 || life > COOP_TREE_LIFE_MAX) { t->life = 0; return; }
    if (t->life > life) {
        CoopTreeHit hit = {t->hash, here, life, {ctree_me[0], ctree_me[2]}};
        if (coop_tree_hit_ok(&hit) && coop_net_send_event(COOP_EV_TREE_HIT, &hit, sizeof hit))
            LOG("[coop] tree hits: %u life %d -> %d: sent\n", t->hash, t->life, life);
    }
    for (int i = 0; i < ctree_hit_n; i++) {
        CoopTreeHit *hit = &ctree_hits[i].hit;
        if (hit->hash != t->hash || hit->area != here || ctree_hits[i].until_ns <= now) continue;
        float dx = hit->from[0] - t->x, dz = hit->from[1] - t->z;
        if (hit->life < life && dx * dx + dz * dz <= CTREE_NEAR_M * CTREE_NEAR_M) {
            ST32(ptr, hit->life);
            bool reaction = ctree_hit_reaction(c, t, life - hit->life, hit->from);
            LOG("[coop] tree hits: %u life %d -> %d from another player (reaction %s)\n", t->hash, life, hit->life,
                reaction ? "called" : "unavailable");
            life = hit->life;
        }
        hit->hash = 0;
    }
    t->life = life;  // (the next look starts from the applied life: no echo)
}

// ---- felled trunks
static struct CTrunk {
    uint32_t hash;
    uint64_t actor, unit, rb, body;
    uint32_t unit_id;
    int owner;  // 1 us, 2 another player
    int8_t opid;
    uint16_t gen;
    bool have_rx, rx_applied, rest_sent, have_put, gone_sent, enable_asked, hold_said, native_drop;
    int hold;  // frames left to keep putting ours at their rest pose (a standing actor puts it back)
    CoopTrunk rx, prev_rx;
    uint64_t rx_ns, prev_rx_ns, sent_ns, still_ns, changed_ns, found_ns, kill_ns;
    float put[3], sent_pos[3], seen[3];  // (seen: where it was at the last look)
} ctrunks[CTRUNK_MAX];
static CoopTrunk ctrunk_early[CTRUNK_MAX];  // poses for a trunk not here yet (newest per tree)
static int8_t ctrunk_early_pid[CTRUNK_MAX];
static struct { uint32_t hash; float x, z; uint64_t ns; } ctrunk_felled[32];
static uint64_t ctrunk_tried[8];  // trunk actors whose body was not found (not asked again)
static int ctrunk_tried_next;

static void ctrunk_mtx_quat(const float m[12], float q[4]) {  // (rows of 3x4: the rotation part, normalised)
    float tr = m[0] + m[5] + m[10], x, y, z, w;
    if (tr > 0) {
        float s = sqrtf(tr + 1.0f) * 2;
        w = 0.25f * s, x = (m[9] - m[6]) / s, y = (m[2] - m[8]) / s, z = (m[4] - m[1]) / s;
    } else if (m[0] > m[5] && m[0] > m[10]) {
        float s = sqrtf(1.0f + m[0] - m[5] - m[10]) * 2;
        w = (m[9] - m[6]) / s, x = 0.25f * s, y = (m[1] + m[4]) / s, z = (m[2] + m[8]) / s;
    } else if (m[5] > m[10]) {
        float s = sqrtf(1.0f + m[5] - m[0] - m[10]) * 2;
        w = (m[2] - m[8]) / s, x = (m[1] + m[4]) / s, y = 0.25f * s, z = (m[6] + m[9]) / s;
    } else {
        float s = sqrtf(1.0f + m[10] - m[0] - m[5]) * 2;
        w = (m[4] - m[1]) / s, x = (m[2] + m[8]) / s, y = (m[6] + m[9]) / s, z = 0.25f * s;
    }
    float n = sqrtf(x * x + y * y + z * z + w * w);
    if (!(n > 1e-6f)) x = y = z = 0, w = 1, n = 1;
    q[0] = x / n, q[1] = y / n, q[2] = z / n, q[3] = w / n;
}
// The trunk's pose from its actor matrix (its body's own pose is 0 while it still stands where the tree was)
static void ctrunk_pose(const struct CTrunk *t, float pos[3], float rot[4]) {
    const float *m = (const float *)(uintptr_t)(t->actor + ACTOR_MTX);
    pos[0] = m[3], pos[1] = m[7], pos[2] = m[11];
    ctrunk_mtx_quat(m, rot);
}
static bool ctrunk_active(const struct CTrunk *t) { return (LD32(t->rb + RB_FLAGS) & 0x8) != 0; }  // (in the physics world)
static bool ctrunk_alive(const struct CTrunk *t) {
    if (!cop_alive(t->actor, t->unit, t->unit_id) || !in_window(t->actor + 0x1000) || !in_window(t->rb) || !in_window(t->rb + 0x100))
        return false;
    return LD64(t->rb + 0x78) == t->body && in_window(t->body) && in_window(t->body + 0x200) && LD64(t->body) == G(A_RIGID_BODY_VT);
}
static void ctrunk_enable(Cpu *c, uint64_t rb) {
    Cpu saved = *c;
    c->x[0] = rb;
    guest_call(c, G(CTRUNK_A_ENABLE));
    *c = saved;
}
// A trunk's main body wrapper. The fast path is the physics instance's body; as the reference does, a bounded walk of the
// actor's own pointers (two levels deep, the body at the actor's position) is the fallback, run once per trunk actor.
static uint64_t ctrunk_find_rb(uint64_t actor, uint64_t obj, int depth) {
    const float *m = (const float *)(uintptr_t)(actor + ACTOR_MTX);
    for (uint32_t off = 0; off < 0x1000; off += 8) {
        uint64_t p = LD64(obj + off);
        if (!in_window(p) || (p & 7) || !in_window(p + 0x200)) continue;
        if (LD64(p) == G(A_RIGID_BODY_VT)) {
            const float *bp = (const float *)(uintptr_t)(p + 0x1a0);
            float dx = bp[0] - m[3], dy = bp[1] - m[7], dz = bp[2] - m[11];
            uint64_t rb = LD64(p + 0x18);
            if (dx * dx + dy * dy + dz * dz < 0.25f && in_window(rb) && in_window(rb + 0x100) && LD64(rb + 0x78) == p &&
                !(LD32(rb + RB_FLAGS) & 1))
                return rb;
            continue;
        }
        if (depth < 2 && in_window(p + 0x1000)) {
            uint64_t rb = ctrunk_find_rb(actor, p, depth + 1);
            if (rb) return rb;
        }
    }
    return 0;
}
static uint64_t ctrunk_rb(uint64_t a) {
    uint64_t rb = cop_actor_rb(a);
    if (rb) return rb;
    for (int i = 0; i < 8; i++)
        if (ctrunk_tried[i] == a) return 0;
    if (!in_window(a + 0x1000)) return 0;
    rb = ctrunk_find_rb(a, a, 1);  // (its own pointers and theirs, one level: deeper is a hitch when a tree falls)
    if (!rb) ctrunk_tried[ctrunk_tried_next] = a, ctrunk_tried_next = (ctrunk_tried_next + 1) % 8;
    return rb;
}
// Trees that fell near us lately (where they stood): a new <tree>_Trunk there is that tree's trunk
static void ctrunk_tree_fell(uint32_t hash, float x, float z) {
    int slot = 0;
    for (int i = 0; i < 32; i++) {
        if (ctrunk_felled[i].hash == hash) { slot = i; break; }
        if (ctrunk_felled[i].ns < ctrunk_felled[slot].ns) slot = i;
    }
    ctrunk_felled[slot].hash = hash, ctrunk_felled[slot].x = x, ctrunk_felled[slot].z = z, ctrunk_felled[slot].ns = plat_now_ns();
}

// A trunk cut into pieces by another player: the game's own break (the fallen-tree AI's wood drop) where it is there
static uint64_t ctrunk_fallen_ai(uint64_t actor) {
    uint64_t manager = LD64(actor + 0x558);
    if (!in_window(manager) || !in_window(manager + 0x88)) return 0;
    uint32_t count = LD32(manager + 0x78);
    uint64_t list = LD64(manager + 0x80);
    for (uint32_t i = 0; i < count && i < 64 && in_window(list + (uint64_t)i * 8 + 8); i++) {
        uint64_t ai = LD64(list + (uint64_t)i * 8);
        if (in_window(ai) && in_window(ai + 0x300) && LD64(ai) == G(CTRUNK_FALLEN_AI_VT) && LD64(ai + 8) == actor) return ai;
    }
    return 0;
}
static uint64_t ctrunk_ai_child(uint64_t ai) {
    uint16_t index = LD16(ai + 0x1c);
    if (index >= LD32(ai + 0x28)) return 0;
    uint64_t slot = LD64(ai + 0x30) + (uint64_t)index * 8;
    return in_window(slot) && in_window(slot + 8) ? LD64(slot) : 0;
}
static bool ctrunk_child_log(uint64_t child) { return in_window(child) && LD64(child) == G(CTRUNK_LOG_CHILD_VT); }
static bool ctrunk_break_ai(Cpu *c, uint64_t actor, uint64_t ai) {
    uint64_t child = ctrunk_ai_child(ai);
    if (!in_window(child)) return false;
    if (!ctrunk_child_log(child)) {
        Cpu saved = *c;
        c->x[0] = ai;
        guest_call(c, G(CTRUNK_A_TO_LOG));
        *c = saved;
        child = ctrunk_ai_child(ai);
        if (!ctrunk_child_log(child)) return false;
    }
    uint64_t vt = LD64(actor);
    return brk_kill(c, actor) ||
           (in_window(vt + A_ACTOR_LIFE_VF + 8) && LD64(vt + A_ACTOR_LIFE_VF) == G(CTRUNK_A_WEAPON_LIFE) && in_window(actor + 0xd50) &&
            (int32_t)LD32(actor + 0xd4c) <= 0);
}
static bool ctrunk_break_drop(Cpu *c, uint64_t actor, uint64_t ai) {
    uint64_t vt = LD64(actor), drop_pos = LD64(ai + 0xe8);
    if (!in_window(drop_pos) || !in_window(drop_pos + 11) || !in_window(vt + 0x440) ||
        LD64(vt + 0x430) != G(CTRUNK_A_DROP_COMPONENT) || LD64(vt + 0x438) != G(CTRUNK_A_BREAK_STATE) || !in_window(actor + 0x80) ||
        (LD32(actor + 0x78) & 1))
        return false;
    Cpu saved = *c;
    c->x[0] = actor;
    guest_call(c, G(CTRUNK_A_DROP_COMPONENT));
    uint64_t drop = c->x[0];
    *c = saved;
    if (!in_window(drop) || !in_window(drop + 0x10) || (LD16(drop + 0xc) & 0x80)) return false;
    // (the drop helper copies a world position into the AI's drop-position parameter: the current pose, in case the AI never
    // entered and initialised its local drop offset)
    const float *m = (const float *)(uintptr_t)(actor + ACTOR_MTX);
    float pos[3] = {m[3], m[7], m[11]};
    if (!in_window(ai + 0x280)) return false;
    memcpy((void *)(uintptr_t)(ai + 0x274), pos, sizeof pos);
    c->x[0] = actor, c->x[1] = drop_pos, c->x[2] = ai + 0x274;
    guest_call(c, G(CTRUNK_A_REQUEST_DROP));
    bool requested = c->x[0] != 0;
    *c = saved;
    if (!requested) return false;
    c->x[0] = actor;
    guest_call(c, G(CTRUNK_A_BREAK_STATE));
    uint64_t state = c->x[0];
    *c = saved;
    if (!in_window(state) || !in_window(state + 8)) return false;
    ST32(state + 4, 1);
    c->x[0] = actor, c->x[1] = 0;
    guest_call(c, G(CTRUNK_A_BREAK_ACTOR));
    *c = saved;
    return true;
}
static void ctrunk_break(Cpu *c, struct CTrunk *t, uint64_t now) {
    bool wood = ctrunk_wood_on() && ctrunk_wood_code_ok();
    uint64_t ai = wood ? ctrunk_fallen_ai(t->actor) : 0;
    if (ai && !t->kill_ns && ctrunk_break_ai(c, t->actor, ai)) {
        t->kill_ns = now + BRK_KILL_NS;
        LOG("[coop] trunks: %u requested break via the fallen-tree AI\n", t->hash);
        return;
    }
    if (ai && !t->native_drop && ctrunk_break_drop(c, t->actor, ai)) {
        t->native_drop = true;
        t->kill_ns = now + BRK_KILL_NS;
        LOG("[coop] trunks: %u requested break via the native drop\n", t->hash);
        return;
    }
    despawn_now(c, t->actor);
    LOG("[coop] trunks: %u cut into pieces by another player (%s): our trunk removed\n", t->hash,
        wood ? "wood path unavailable" : "wood disabled");
    memset(t, 0, sizeof *t);
}
static void ctrunk_send(struct CTrunk *t, uint8_t flags, uint64_t now, uint32_t here) {
    static uint64_t any_ns;  // (all trunks together: at most 20 poses a second)
    if (!flags && now - any_ns < 50000000ull) return;
    any_ns = now;
    CoopTrunk e;
    memset(&e, 0, sizeof e);
    e.hash = t->hash, e.area = here, e.gen = t->gen, e.flags = flags;
    if (!(flags & COOP_TRUNK_GONE)) {
        ctrunk_pose(t, e.pos, e.rot);
        float dt = t->sent_ns && now > t->sent_ns ? (float)((now - t->sent_ns) / 1e9) : 0;
        for (int k = 0; k < 3 && dt > 0.01f && !(flags & COOP_TRUNK_REST); k++) e.vel[k] = (e.pos[k] - t->sent_pos[k]) / dt;
        for (int k = 0; k < 3; k++)
            if (!(fabsf(e.vel[k]) <= 50)) e.vel[k] = 0;
        memcpy(t->sent_pos, e.pos, 12);
    }
    t->sent_ns = now;
    bool ok = coop_trunk_ok(&e) && coop_net_send_event(COOP_EV_TRUNK, &e, sizeof e);
    static unsigned said;
    if (flags || said++ < 6)
        LOG("[coop] trunks: %u %s (gen %u) at %.2f %.2f %.2f: %s\n", t->hash,
            flags & COOP_TRUNK_GONE ? "cut into pieces here" : flags & COOP_TRUNK_REST ? "rests here" : "moving here", t->gen,
            e.pos[0], e.pos[1], e.pos[2], ok ? "sent" : "NOT sent");
}
// The follower's orientation extrapolated forward from the last two poses received (the fall is smooth between packets)
static void ctrunk_extrap_rot(const struct CTrunk *t, uint64_t now, float out[4]) {
    memcpy(out, t->rx.rot, 16);
    if (!t->prev_rx_ns || t->rx_ns <= t->prev_rx_ns || (t->rx.flags & COOP_TRUNK_REST)) return;
    double dt_rx = (double)(t->rx_ns - t->prev_rx_ns) / 1e9, age = now > t->rx_ns ? (double)(now - t->rx_ns) / 1e9 : 0.0;
    if (dt_rx < 0.005 || dt_rx > 0.5 || age <= 0.0) return;
    float alpha = (float)(age / dt_rx);
    if (alpha > 1.5f) alpha = 1.5f;
    float q0[4], q1[4];
    memcpy(q0, t->prev_rx.rot, 16);
    memcpy(q1, t->rx.rot, 16);
    float dot = q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3];
    if (dot < 0)
        for (int k = 0; k < 4; k++) q0[k] = -q0[k];
    // dq = q1 * conj(q0), (x, y, z, w)
    float dw = q1[3] * q0[3] + q1[0] * q0[0] + q1[1] * q0[1] + q1[2] * q0[2];
    float dx = -q1[3] * q0[0] + q1[0] * q0[3] - q1[1] * q0[2] + q1[2] * q0[1];
    float dy = -q1[3] * q0[1] + q1[0] * q0[2] + q1[1] * q0[3] - q1[2] * q0[0];
    float dz = -q1[3] * q0[2] - q1[0] * q0[1] + q1[1] * q0[0] + q1[2] * q0[3];
    float vlen = sqrtf(dx * dx + dy * dy + dz * dz);
    if (vlen < 1e-5f) return;
    float half = atan2f(vlen, dw) * alpha, s = sinf(half) / vlen, cs = cosf(half);
    float sx = dx * s, sy = dy * s, sz = dz * s, sw = cs;
    out[0] = sw * q1[0] + sx * q1[3] + sy * q1[2] - sz * q1[1];
    out[1] = sw * q1[1] - sx * q1[2] + sy * q1[3] + sz * q1[0];
    out[2] = sw * q1[2] + sx * q1[1] - sy * q1[0] + sz * q1[3];
    out[3] = sw * q1[3] - sx * q1[0] - sy * q1[1] - sz * q1[2];
    float n = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
    if (n > 0.5f)
        for (int k = 0; k < 4; k++) out[k] /= n;
    else
        memcpy(out, q1, 16);
}
static bool ctrunk_quat_ok(const float q[4]) {
    float n = 0;
    for (int k = 0; k < 4; k++) {
        if (!isfinite(q[k])) return false;
        n += q[k] * q[k];
    }
    return n > 0.8f && n < 1.2f;
}
// Another player's pose for this trunk. Newer claim wins; a tie goes to the lower player id.
static void ctrunk_take_rx(struct CTrunk *t, const CoopTrunk *e, int origin) {
    int16_t newer = (int16_t)(e->gen - t->gen);
    int me = coop_net_my_id();
    if (newer < 0) return;
    if (newer == 0) {
        if (t->owner == 1 && !(origin >= 0 && origin < me)) return;                        // (ours: ours wins a tie unless theirs is lower)
        if (t->owner == 2 && origin != t->opid && !(origin >= 0 && origin < t->opid)) return;  // (another's: the lower id of the two)
    }
    uint64_t now = plat_now_ns();
    if (t->owner != 2 || t->opid != origin) {
        LOG("[coop] trunks: %u is player %d's (gen %u)\n", t->hash, origin, e->gen);
        t->changed_ns = now;
    }
    if (t->have_rx && t->owner == 2 && t->opid == origin && e->gen == t->gen && !(e->flags & COOP_TRUNK_REST) && now > t->rx_ns) {
        t->prev_rx = t->rx;
        t->prev_rx_ns = t->rx_ns;
    } else {
        t->prev_rx_ns = 0;
    }
    t->owner = 2, t->opid = (int8_t)origin, t->gen = e->gen, t->rx = *e, t->have_rx = true, t->rx_ns = now, t->rx_applied = false;
}
static void ctrunk_ev(const uint8_t *data, int len, int origin) {
    if (!ctrunks_on() || len != (int)sizeof(CoopTrunk) || origin < 0 || origin >= COOP_MAX_PLAYERS) return;
    CoopTrunk e;
    memcpy(&e, data, sizeof e);
    if (!coop_trunk_ok(&e) || (!(e.flags & COOP_TRUNK_GONE) && !ctrunk_quat_ok(e.rot))) { LOG("[coop] trunks: bad event dropped\n"); return; }
    if (e.area != local_area()) return;
    for (int i = 0; i < CTRUNK_MAX; i++)
        if (ctrunks[i].hash == e.hash) { ctrunk_take_rx(&ctrunks[i], &e, origin); return; }
    int slot = 0;  // (not here yet: kept for when it is; the same tree's slot, else a free / the oldest one)
    for (int i = 0; i < CTRUNK_MAX; i++) {
        if (ctrunk_early[i].hash == e.hash) { slot = i; break; }
        if (!ctrunk_early[i].hash) slot = i;
    }
    ctrunk_early[slot] = e, ctrunk_early_pid[slot] = (int8_t)origin;
}
static void ctrunk_seen(uint64_t a, const char *name, uint64_t now) {
    int free_i = -1;
    for (int k = 0; k < CTRUNK_MAX; k++) {
        if (ctrunks[k].hash && ctrunks[k].actor == a) return;
        if (!ctrunks[k].hash && free_i < 0) free_i = k;
    }
    if (free_i < 0) return;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    int best = -1;
    float bd = 1.5f * 1.5f;  // (a new trunk is made standing where its tree stood)
    for (int i = 0; i < 32; i++) {
        if (!ctrunk_felled[i].hash || now - ctrunk_felled[i].ns > CTRUNK_FELLED_NS) continue;
        float dx = m[3] - ctrunk_felled[i].x, dz = m[11] - ctrunk_felled[i].z;
        if (dx * dx + dz * dz < bd) bd = dx * dx + dz * dz, best = i;
    }
    if (best < 0) return;
    uint32_t hash = ctrunk_felled[best].hash;
    for (int k = 0; k < CTRUNK_MAX; k++)
        if (ctrunks[k].hash == hash) return;  // (that tree's trunk is known: a second one there is not its)
    uint64_t rb = ctrunk_rb(a);
    if (!rb) return;
    struct CTrunk *t = &ctrunks[free_i];
    memset(t, 0, sizeof *t);
    t->hash = hash, t->actor = a, t->unit = LD64(a + PROC_UNIT), t->unit_id = LD32(a + PROC_ID), t->rb = rb, t->body = LD64(rb + 0x78),
    t->found_ns = t->changed_ns = now;
    // (the tree we felled for another player: theirs; the one our player cut: ours)
    t->owner = ctree_in(ctree_applied, 64, hash) ? 2 : 1, t->gen = 1, t->opid = -1;
    LOG("[coop] trunks: %u trunk %s here at %.2f %.2f %.2f, body %s (%s)\n", hash, name, m[3], m[7], m[11],
        ctrunk_active(t) ? "in the world" : "not in the world yet (standing)", t->owner == 1 ? "we cut it: ours" : "another player cut it: theirs");
    for (int e = 0; e < CTRUNK_MAX; e++)
        if (ctrunk_early[e].hash == hash) ctrunk_take_rx(t, &ctrunk_early[e], ctrunk_early_pid[e]), ctrunk_early[e].hash = 0;
}
static float ctrunk_dist(const float a[3], const float b[3]) { return cop_dist3(a, b); }
// Each look (game thread, world up): send ours, follow theirs
static void ctrunks_frame(Cpu *c, uint64_t now, uint32_t here) {
    if (!ctrunks_on()) return;
    for (int i = 0; i < CTRUNK_MAX; i++) {
        struct CTrunk *t = &ctrunks[i];
        if (!t->hash) continue;
        if (!ctrunk_alive(t)) {
            // Gone: cut into pieces (or picked up / unloaded). Ours: tell the others. Theirs gone there: done.
            if (t->kill_ns) {
                LOG("[coop] trunks: %u cut into pieces by another player: broken here too (%s)\n", t->hash,
                    t->native_drop ? "native drop" : "fallen-tree AI");
            } else if (t->owner == 1 && !t->gone_sent && ctrunk_dist(t->seen, ctree_me) < 40.0f) {  // (farther: it only streamed out)
                ctrunk_send(t, COOP_TRUNK_GONE, now, here);
            }
            LOG("[coop] trunks: %u trunk gone here\n", t->hash);
            memset(t, 0, sizeof *t);
            continue;
        }
        if (t->kill_ns) {
            if (now > t->kill_ns) ctrunk_break(c, t, now);
            continue;
        }
        if (t->have_rx && (t->rx.flags & COOP_TRUNK_GONE)) {
            ctrunk_break(c, t, now);
            continue;
        }
        float pos[3], rot[4];
        ctrunk_pose(t, pos, rot);
        memcpy(t->seen, pos, sizeof t->seen);
        if (t->owner == 1) {
            if (!ctrunk_active(t)) continue;  // (still standing where the tree was, as in the others)
            float d = ctrunk_dist(pos, t->sent_pos);
            float sp = t->sent_ns && now > t->sent_ns ? d / (float)((now - t->sent_ns) / 1e9) : 99;
            bool still = sp < CTRUNK_STILL_MS * 2 && d < 0.05f;
            if (!still) t->still_ns = 0, t->rest_sent = t->rest_sent && d < 0.15f;
            else if (!t->still_ns) t->still_ns = now;
            if (!t->rest_sent && t->still_ns && now - t->still_ns > CTRUNK_REST_NS) {
                ctrunk_send(t, COOP_TRUNK_REST, now, here);
                t->rest_sent = true;
            } else if (!t->rest_sent && now - t->sent_ns >= CTRUNK_SEND_NS) {
                ctrunk_send(t, 0, now, here);
            }
            continue;
        }
        if (!t->have_rx) {
            // (theirs, still standing there; our player knocked ours over first: ours now)
            if (ctrunk_active(t) && now - t->changed_ns > CTRUNK_CALM_NS) {
                LOG("[coop] trunks: %u knocked over by our player first: ours now\n", t->hash);
                t->owner = 1, t->gen++, t->rest_sent = false, t->still_ns = 0, t->changed_ns = now;
                memcpy(t->sent_pos, pos, 12);
                ctrunk_send(t, 0, now, here);
            }
            continue;
        }
        // Follower. Our player moved our copy (it ended a frame far from where we put it, after a calm time): ours now.
        if (t->have_put && !t->hold && now - t->changed_ns > CTRUNK_CALM_NS && ctrunk_dist(pos, t->put) > CTRUNK_CLAIM_M) {
            LOG("[coop] trunks: %u moved by our player (%.2f m from the other pose): ours now\n", t->hash, ctrunk_dist(pos, t->put));
            t->owner = 1, t->gen++, t->rest_sent = false, t->still_ns = 0, t->changed_ns = now, t->have_put = false;
            memcpy(t->sent_pos, pos, 12);
            ctrunk_send(t, 0, now, here);
            continue;
        }
        bool rest = t->rx.flags & COOP_TRUNK_REST;
        if (rest && t->rx_applied) {  // (at their rest pose and let go: only watched for our player's moves)
            if (!t->hold) continue;
            // (a trunk standing where the tree was is held upright by its actor: our setTransform was undone the next frame, so it
            // is put there again, the actor matrix too, until it stays)
            float d = rot[0] * t->rx.rot[0] + rot[1] * t->rx.rot[1] + rot[2] * t->rx.rot[2] + rot[3] * t->rx.rot[3];
            if (ctrunk_dist(pos, t->put) < 0.15f && fabsf(d) > 0.99f) {
                if (t->hold_said) LOG("[coop] trunks: %u stays at the other rest pose now\n", t->hash);
                t->hold = 0;
                continue;
            }
            if (!t->hold_said) LOG("[coop] trunks: %u our trunk went back (%.2f m off): held there\n", t->hash, ctrunk_dist(pos, t->put));
            t->hold_said = true;
            if (--t->hold == 0) {
                LOG("[coop] trunks: %u could not hold it at the other rest pose\n", t->hash);
                continue;
            }
            float m[12];
            obj_quat_mtx(t->rx.rot, t->put, m);
            cop_rb_unfix(c, t->rb);
            memcpy((void *)(uintptr_t)(t->actor + ACTOR_MTX), m, sizeof m);
            cop_rb_set_transform(c, t->rb, m);
            continue;
        }
        float m[12], to[3], vel[3] = {0, 0, 0}, erot[4];
        double age = (now - t->rx_ns) / 1e9;
        if (age > 0.15) age = 0.15;
        for (int k = 0; k < 3; k++) to[k] = t->rx.pos[k] + (rest ? 0 : t->rx.vel[k] * (float)age), vel[k] = rest ? 0 : t->rx.vel[k];
        if (!ctrunk_active(t)) {  // (ours still stands, never placed by its tree: into the physics world first)
            ctrunk_enable(c, t->rb);
            if (!t->enable_asked)
                LOG("[coop] trunks: %u our trunk was not in the physics world: enabled (%s)\n", t->hash,
                    ctrunk_active(t) ? "ok" : "from the next frame");
            t->enable_asked = true;
            if (!ctrunk_active(t)) continue;  // (a setTransform before it is in the world is lost)
        }
        cop_rb_unfix(c, t->rb);
        if (rest) memcpy(erot, t->rx.rot, 16);
        else ctrunk_extrap_rot(t, now, erot);
        obj_quat_mtx(erot, to, m);
        cop_rb_set_transform(c, t->rb, m);
        cop_rb_set_linvel(c, t->rb, vel);
        memcpy(t->put, to, 12), t->have_put = true;
        if (rest) {
            t->rx_applied = true, t->hold = 120;
            LOG("[coop] trunks: %u put where the other rests: %.2f %.2f %.2f (ours was %.2f m away)\n", t->hash, to[0], to[1], to[2],
                ctrunk_dist(pos, to));
        }
    }
}

// ---- the look: trees, stumps and trunks in one walk of the actors
static void ctree_seen(uint64_t a, const char *name) {
    Cpu *c = ctree_cur;
    float x = cop_f(a + ACTOR_MTX + 12), z = cop_f(a + ACTOR_MTX + 44);
    if (!isfinite(x) || !isfinite(z)) return;
    if (ctrunk_name(name)) {
        bool any = false;
        uint64_t now = plat_now_ns();
        for (int i = 0; i < 32 && !any; i++) any = ctrunk_felled[i].hash && now - ctrunk_felled[i].ns <= CTRUNK_FELLED_NS;
        if (any && ctrunks_on()) ctrunk_seen(a, name, now);
        return;
    }
    float dx = x - ctree_me[0], dz = z - ctree_me[2];
    if (strstr(name, "_Stump")) {
        if (dx * dx + dz * dz > CTREE_NEAR_M * CTREE_NEAR_M || ctree_stump_new_n == 16) return;
        uint32_t id = LD32(a + PROC_ID);
        if (ctree_in(ctree_stumps_seen, 64, id)) return;  // (64: an area with many old stumps must not cycle them back as new)
        ctree_stump_new[ctree_stump_new_n].actor = a, ctree_stump_new[ctree_stump_new_n].id = id;
        ctree_stump_new[ctree_stump_new_n].x = x, ctree_stump_new[ctree_stump_new_n++].z = z;
        return;
    }
    ctree_diag.names++;
    if (dx * dx + dz * dz > CTREE_NEAR_M * CTREE_NEAR_M) { ctree_diag.far++; return; }
    if (ctree_new_n >= CTREE_MAX) {
        static int said;
        if (!said++) LOG("[coop] trees: more than %d trees near us, some not watched\n", CTREE_MAX);
        return;
    }
    uint32_t id = LD32(a + PROC_ID);
    struct CTree t;
    memset(&t, 0, sizeof t);
    bool known = false;
    for (int i = 0; i < ctree_n; i++)  // (known from the last look: no game calls)
        if (ctree[i].actor == a && ctree[i].unit_id == id && ctree_ai_ok(ctree[i].ai)) { t = ctree[i], known = true; break; }
    if (!known) {
        uint64_t now = plat_now_ns();
        for (int i = 0; i < 128; i++)
            if (ctree_no[i].actor == a && ctree_no[i].id == id && now < ctree_no[i].next_ns) return;
        if (ctree_budget <= 0) return;  // (the rest next look)
        ctree_budget--;
        t.actor = a, t.unit = LD64(a + PROC_UNIT), t.unit_id = id;
        t.ai = ctree_ai(c, a);
        if (t.ai) t.hash = actor_hash(c, a);
        if (!t.ai || !t.hash) {
            ctree_diag.noai += !t.ai, ctree_diag.nohash += t.ai && !t.hash;
            ctree_no[ctree_no_next].actor = a, ctree_no[ctree_no_next].id = id, ctree_no[ctree_no_next].next_ns = now + 10000000000ull;
            ctree_no_next = (ctree_no_next + 1) % 128;
            return;
        }
        t.fell = t.fell0 = LD8(t.ai + 0x24c);  // (already down when we first see it: not ours to send)
    }
    t.x = x, t.z = z;
    ctree_new[ctree_new_n++] = t;
}
static void ctree_forget(void) {
    ctree_n = ctree_hit_n = 0;
    memset(ctrunks, 0, sizeof ctrunks), memset(ctrunk_felled, 0, sizeof ctrunk_felled), memset(ctrunk_tried, 0, sizeof ctrunk_tried);
    memset(ctree_stumps_seen, 0, sizeof ctree_stumps_seen), ctree_stumps_next = 0;
    memset(ctree_no, 0, sizeof ctree_no);
    memset(ctree_applied, 0, sizeof ctree_applied), memset(ctree_sent, 0, sizeof ctree_sent);  // (trees grow back on a reload)
    static uint32_t loads;
    if (loads != load_count) loads = load_count, memset(ctree_wait, 0, sizeof ctree_wait);
    for (int i = 0; i < CTRUNK_MAX; i++)
        if (ctrunk_early[i].hash && ctrunk_early[i].area != local_area()) ctrunk_early[i].hash = 0;
    ctree_first_scan = true;
}
// A tree not in our watch circle: looked for by HashId (an event waited for it a while)
static uint32_t ctree_far_hash[CTREE_PENDING];
static uint64_t ctree_far_found[CTREE_PENDING];
static void ctree_far_seen(uint64_t a, const char *name) {
    if (ctree_far_budget <= 0 || !ctree_name(name)) return;
    ctree_far_budget--;
    uint32_t h = actor_hash(ctree_cur, a);
    if (!h) return;
    for (int k = 0; k < CTREE_PENDING; k++)
        if (ctree_far_hash[k] == h && !ctree_far_found[k]) ctree_far_found[k] = a;
}
static void ctree_far_lookup(Cpu *c, uint64_t now, uint32_t here) {
    bool any = false;
    memset(ctree_far_hash, 0, sizeof ctree_far_hash), memset(ctree_far_found, 0, sizeof ctree_far_found);
    for (int k = 0; k < CTREE_PENDING; k++)
        if (ctree_wait[k].hash && now < ctree_wait[k].until_ns && now - ctree_wait[k].born_ns > 2000000000ull)
            ctree_far_hash[k] = ctree_wait[k].hash, any = true;
    if (!any) return;
    ctree_cur = c, ctree_far_budget = 400;
    cop_walk(c, ctree_want, ctree_far_seen);
    for (int k = 0; k < CTREE_PENDING; k++) {
        uint64_t a = ctree_far_found[k];
        if (!a || !in_window(a)) continue;
        struct CTree t;
        memset(&t, 0, sizeof t);
        t.actor = a, t.unit = LD64(a + PROC_UNIT), t.unit_id = LD32(a + PROC_ID), t.hash = ctree_far_hash[k];
        t.ai = ctree_ai(c, a);
        if (!t.ai) continue;
        if (ctree_fell(c, &t, ctree_wait[k].dir, ctree_wait[k].instant, true)) {
            LOG("[coop] trees: %u cut by another player: felled here too (found beyond our watch circle)\n", t.hash);
            ctree_wait[k].hash = 0;
        } else if (LD8(t.ai + 0x24c)) {
            ctree_wait[k].hash = 0;
        }
    }
    (void)here;
}

// (share_frame's event loop, game thread) a tree / hit / trunk event: queued here, applied in trees_frame
static void trees_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type != COOP_EV_TREE && type != COOP_EV_TREE_HIT && type != COOP_EV_TRUNK) return;
    if (!ctrees_on() || !ctree_code_ok()) return;
    uint64_t now = plat_now_ns();
    uint32_t here = local_area();
    if (type == COOP_EV_TRUNK) { ctrunk_ev(data, len, origin); return; }
    if (type == COOP_EV_TREE_HIT) {
        if (!ctree_hits_on() || len != (int)sizeof(CoopTreeHit)) return;
        CoopTreeHit hit;
        memcpy(&hit, data, sizeof hit);
        if (!coop_tree_hit_ok(&hit) || hit.area != here) return;
        if (ctree_hit_n < CTREE_PENDING) ctree_hits[ctree_hit_n].hit = hit, ctree_hits[ctree_hit_n++].until_ns = now + 1000000000ull;
        return;
    }
    if (len != (int)sizeof(CoopTree)) return;
    CoopTree e;
    memcpy(&e, data, sizeof e);
    if (!coop_tree_ok(&e)) { LOG("[coop] trees: bad event dropped\n"); return; }
    if (e.area != here) { LOG("[coop] trees: %u cut in another area: ignored\n", e.hash); return; }
    for (int i = 0; i < CTREE_PENDING; i++)  // (the same tree again: one entry)
        if (ctree_wait[i].hash == e.hash && now < ctree_wait[i].until_ns) return;
    for (int i = 0; i < CTREE_PENDING; i++)
        if (!ctree_wait[i].hash || now > ctree_wait[i].until_ns) {
            ctree_wait[i].hash = e.hash, ctree_wait[i].instant = e.instant;
            memcpy(ctree_wait[i].dir, e.dir, 12);
            ctree_wait[i].until_ns = now + CTREE_WAIT_NS, ctree_wait[i].fail_ns = 0, ctree_wait[i].born_ns = now;
            LOG("[coop] trees: %u cut by player %d: queued\n", e.hash, origin);
            return;
        }
}

// Every game frame (net_frame, after the figures): look at the trees three times a second
static void trees_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    (void)pinfo;
    if (!ctrees_on() || !ctree_code_ok() || !enemies_ready()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != ctree_gen) ctree_gen = cop_g.gen, ctree_forget();
    if (!ok || load_on || framepace_in_menu()) return;
    uint64_t pending = 0;
    memcpy(ctree_me, me, 12);
    ctrunks_frame(c, now, here);
    if (now < ctree_scan_ns || !coop_net_world_players(5.0)) return;
    ctree_scan_ns = now + CTREE_SCAN_NS;
    memcpy(ctree_me, me, 12);
    ctree_cur = c, ctree_new_n = 0, ctree_stump_new_n = 0, ctree_budget = CTREE_NEW_BUDGET;
    memset(&ctree_diag, 0, sizeof ctree_diag);
    cop_walk(c, ctree_want, ctree_seen);
    bool hits = ctree_hits_on();
    for (int i = 0; i < ctree_new_n; i++) {
        struct CTree *t = &ctree_new[i];
        uint8_t down = LD8(t->ai + 0x24c);
        if (down && !t->fell && !ctree_in(ctree_applied, 64, t->hash) && !ctree_in(ctree_sent, 32, t->hash)) {
            ctree_sent[ctree_sent_next] = t->hash, ctree_sent_next = (ctree_sent_next + 1) % 32;
            CoopTree e;
            memset(&e, 0, sizeof e);
            e.hash = t->hash, e.area = here, e.instant = LD8(t->ai + 0x2dc) ? 1 : 0;
            uint64_t d = LD64(t->ai + 0x2b8);
            if (in_window(d) && in_window(d + 12)) memcpy(e.dir, (const void *)(uintptr_t)d, 12);
            if (!coop_tree_ok(&e)) memset(e.dir, 0, sizeof e.dir), e.instant = 0;
            bool sent = coop_tree_ok(&e) && coop_net_send_event(COOP_EV_TREE, &e, sizeof e);
            LOG("[coop] trees: we cut %u: %s\n", t->hash, sent ? "sent" : "NOT sent");
        }
        t->fell = down;
        for (int k = 0; k < CTREE_PENDING; k++)  // (a tree another player cut, here now)
            if (ctree_wait[k].hash == t->hash && now < ctree_wait[k].until_ns) {
                if (down) { ctree_wait[k].hash = 0; continue; }
                if (ctree_fell(c, t, ctree_wait[k].dir, ctree_wait[k].instant, true)) {
                    t->fell = 1;
                    LOG("[coop] trees: %u cut by another player: felled here now\n", t->hash);
                    ctree_wait[k].hash = 0;
                    continue;
                }
                // a refused fell is retried every look; after 5 s of refusals the tree is removed instead (no stump / log there,
                // but it does not stand). SAVAGEWIND_COOP_TREEREMOVE=0: it stays.
                if (!ctree_wait[k].fail_ns) {
                    ctree_wait[k].fail_ns = now;
                    LOG("[coop] trees: %u cut by another player: here but refused (%s), retrying\n", t->hash, ctree_why_not(t));
                } else if (now - ctree_wait[k].fail_ns > 5000000000ull && cop_on("SAVAGEWIND_COOP_TREEREMOVE", &ctree_remove_c)) {
                    LOG("[coop] trees: %u still refused after 5 s (%s): tree removed\n", t->hash, ctree_why_not(t));
                    despawn_now(c, t->actor);
                    ctree_wait[k].hash = 0;
                }
            }
        if (t->fell && !t->fell0) ctrunk_tree_fell(t->hash, t->x, t->z);
        float dx = t->x - me[0], dz = t->z - me[2];
        bool near_me = dx * dx + dz * dz <= CTREE_HIT_M * CTREE_HIT_M, waiting = false;
        for (int k = 0; k < ctree_hit_n && !waiting; k++) waiting = ctree_hits[k].hit.hash == t->hash;
        if (hits && !t->fell && (near_me || waiting)) ctree_hits_scan(c, t, here, now);
    }
    int keep = 0;
    for (int i = 0; i < ctree_hit_n; i++)
        if (ctree_hits[i].hit.hash && ctree_hits[i].hit.area == here && ctree_hits[i].until_ns > now) ctree_hits[keep++] = ctree_hits[i];
    ctree_hit_n = keep;
    // a stump that appeared right where a watched tree stood is a cut of that tree too (once per tree)
    for (int s = 0; s < ctree_stump_new_n; s++) {
        int best = -1;
        float bd = 2.5f * 2.5f;
        for (int i = 0; i < ctree_n; i++) {  // (the last look's trees: the cut one may be gone now)
            float dx = ctree[i].x - ctree_stump_new[s].x, dz = ctree[i].z - ctree_stump_new[s].z;
            if (dx * dx + dz * dz < bd) bd = dx * dx + dz * dz, best = i;
        }
        struct CTree *t = best < 0 ? NULL : &ctree[best];
        bool standing = false;
        // (the first hit preloads a stump at the tree's position: wait for the tree to fall or go before counting that stump)
        for (int i = 0; t && i < ctree_new_n; i++)
            if (ctree_new[i].hash == t->hash) { standing = !ctree_new[i].fell; break; }
        if (standing) continue;
        ctree_stumps_seen[ctree_stumps_next] = ctree_stump_new[s].id, ctree_stumps_next = (ctree_stumps_next + 1) % 64;
        if (!t || ctree_first_scan || !cop_on("SAVAGEWIND_COOP_TREESTUMP", &ctree_stump_c) || t->fell ||
            ctree_in(ctree_applied, 64, t->hash) || ctree_in(ctree_sent, 32, t->hash))
            continue;
        ctree_sent[ctree_sent_next] = t->hash, ctree_sent_next = (ctree_sent_next + 1) % 32;
        ctrunk_tree_fell(t->hash, t->x, t->z);
        CoopTree e;
        memset(&e, 0, sizeof e);
        e.hash = t->hash, e.area = here;
        bool sent = coop_tree_ok(&e) && coop_net_send_event(COOP_EV_TREE, &e, sizeof e);
        LOG("[coop] trees: we cut %u (a stump appeared where it stood): %s\n", t->hash, sent ? "sent" : "NOT sent");
    }
    ctree_first_scan = false;
    memcpy(ctree, ctree_new, sizeof(struct CTree) * (size_t)ctree_new_n);
    ctree_n = ctree_new_n;
    for (int k = 0; k < CTREE_PENDING; k++) pending += ctree_wait[k].hash != 0 && now < ctree_wait[k].until_ns;
    if (pending && now >= ctree_far_ns) ctree_far_ns = now + 3000000000ull, ctree_far_lookup(c, now, here);
    if (now - ctree_said_ns > 60000000000ull) {
        ctree_said_ns = now;
        static int log_on = -1;
        if (log_on < 0) log_on = getenv("LARECOMP_COOP_TREELOG") && *getenv("LARECOMP_COOP_TREELOG") != '0';
        if (log_on)
            LOG("[coop] trees: watching %d near us (tree actors loaded %d: %d beyond %.0f m, %d without the tree AI, %d without a map "
                "id), %d waiting\n",
                ctree_n, ctree_diag.names, ctree_diag.far, CTREE_NEAR_M, ctree_diag.noai, ctree_diag.nohash, (int)pending);
    }
}

// (rt_coop_frame: no world: loading, or the title screen)
static void trees_not_in_world(void) {
    ctree_n = ctree_hit_n = 0, ctree_gen = 0;
    memset(ctrunks, 0, sizeof ctrunks), memset(ctrunk_felled, 0, sizeof ctrunk_felled);
}
// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void trees_reset(void) {
    trees_not_in_world();
    memset(ctree_wait, 0, sizeof ctree_wait), memset(ctrunk_early, 0, sizeof ctrunk_early), memset(ctrunk_tried, 0, sizeof ctrunk_tried);
    memset(ctree_applied, 0, sizeof ctree_applied), memset(ctree_sent, 0, sizeof ctree_sent);
    ctree_hit_mem = 0, ctree_scan_ns = ctree_far_ns = ctree_said_ns = 0, ctree_first_scan = true;
}
