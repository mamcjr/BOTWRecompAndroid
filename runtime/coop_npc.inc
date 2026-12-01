// Part of runtime/coop.c (included there after coop_fauna.inc, same translation unit): townspeople (placed Npc_* actors) in
// the same place for every player.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/npc.inc (npc_scan, npc_owner, npc_follow, npc_frame). Not ported: the `coop npc` dev
// command, the reference's "reapply after every thawed job" (see "The follower" below), a story NPC list beyond the
// reference's own skip list.
//
// What it does. Every game ran its own NPCs on its own schedule; time is shared, so schedules mostly lined up, but a walking
// NPC, one reacting to a talk or one walking off after a chat stood in different places for the players. The NPCs near the
// players (NPC_SYNC_MAX nearest, within NPC_RADIUS of the nearer player) are run like the shared enemies:
//  - one owner per NPC: the player nearer to it (NPC_MARGIN m nearer to take it over, NPC_HOLD_NS between changes). The host
//    decides, as for enemies (coop_enemies.inc enemy_owner): COOP_ENEMY_GUEST_RUNS plus the owner's id in its entry; with
//    more than one guest the host weighs itself against the nearest guest that has the NPC loaded;
//  - the owner's game runs the NPC (its own AI and schedule) and sends where it stands (its actor matrix: feet and facing,
//    COOP_ENEMY_MTXPOS) and the AS it plays in slot 0 (Walk / Wait / Talk / Sit ...);
//  - the other games' copies have their AI off, are moved there gently (30% a frame, a snap over 8 m) and play the same AS;
//  - a follower whose own player is close to the NPC (NPC_TALK_R: about to talk, trading) or whose game runs an event (talk,
//    cutscene: framepace_in_event) never follows: its NPC runs its own AI, so talking, shops, quest choices and cutscenes
//    stay each player's own. Nothing of a conversation is sent.
// Wire: no change. Our NPCs ride in the enemy packet's entries (hash = the NPC's map HashId, damage 0), after the real
// enemies, at most NPC_SEND_MAX of them and only in the packet's COOP_ENEMY_MAX slots the enemies left free; they are looked
// up by HashId only, so the enemy code never sees them (its table has Enemy_* actors).
// Not synced: run-time NPCs (no HashId), story NPCs (the old man, Great Fairies, Koroks, Hestu, Sidon, Kass, Yiga in
// disguise, NPCs under attack, the escort Goron, the shrine monk, minigame hosts), dialogue, shops, quest flags, rupees.
//
// The follower: AI off through the job-delegate swap of coop_enemies.inc (follow_begin / follow_end, called on a stand-in
// Enemy kept in each NPC; the six jobs of a following actor run thawed through pub[], which npc_publish adds the followers
// to after enemies_frame rebuilt it). A thawed job can move the copy on its own (the enemies' put-back after every job,
// enemy_put_pose, writes the body at the position it gets, which would put an NPC's matrix a metre up); here the pose is
// written once a frame, with the body at the matrix position plus the offset it had when the NPC began to follow. If an NPC
// is seen to slide between frames, the put-back of the reference is the next step (needs a body offset in FollowPub).
// Polling and guest calls only, the same in Native and Recompiled mode. A save load or an area change drops every pointer
// (coop_switches.inc cop_gate's generation) and writes nothing. SAVAGEWIND_COOP_NPC=0: off (each game runs its own NPCs).
// Needs the shared enemies on (the packet and the swap's registration are theirs). LARECOMP_COOP_NPCLOG=1: a status line
// every 5 s.
// Integration (see the report): npc_frame(...) in enemies_frame before the packet is closed; npc_publish() after enemies_frame.
#define NPC_SYNC_MAX 16
#define NPC_SEND_MAX 10
#define NPC_RADIUS 60.0f
#define NPC_KEEP_R (NPC_RADIUS + 15.0f)  // a known NPC stays tracked up to this (no drop / re-track at the edge)
#define NPC_TALK_R 4.0f                  // our player this close: our NPC runs its own AI (talk, shop)
#define NPC_TALK_LEAVE_R 5.0f            // ... until our player is this far again
#define NPC_MARGIN 20.0f                 // the other player must be this much nearer to take an NPC over (the reference: 3 m
                                         // made players walking together flip the owner every few seconds, and each new
                                         // owner's AI walked the NPC off on its own schedule)
#define NPC_HOLD_NS 10000000000ull
#define NPC_SCAN_NS 2000000000ull
#define NPC_MAX_AGE 1.0                  // s: an older position and the copy runs its own AI again

static bool npc_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_NPC");
    return on;
}
static bool npc_log_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_NPCLOG") && *getenv("LARECOMP_COOP_NPCLOG") != '0';
    return on;
}
static int npc_want(const char *n) {
    if (strncmp(n, "Npc_", 4)) return -1;
    static const char *const skip[] = {
        "Npc_King",         // the old man (story, paraglider)
        "Npc_DressFairy",   // Great Fairies
        "Npc_HiddenKorok",  // Koroks (puzzles)
        "Npc_OldKorok",     // Hestu
        "Npc_ZoraB",        // Prince Sidon (a mount: coop_horse.inc)
        "Npc_Assassin",     // Yiga in disguise (turn into enemies)
        "Npc_Attacked",     // travellers under attack (an enemy event)
        "Npc_Musician",     // Kass (shrine quests, songs)
        "Npc_FollowGoron",  // the escort Goron: follows the player who has the quest
        // the shrine monk plays its own end cutscene (each player's own: a follower copy stayed sunk in the floor); the
        // invisible combat-tutorial guide restarted its steps each time its owner changed (the reference, 2026-11-20)
        "Npc_DungeonPriest", "Npc_TutorialDungeon",
        "Npc_OasisGoddess", "Npc_Strange_Beacon", "Npc_Gerudo_FruitMelon", "Npc_Bottle_Mes",
        "Npc_MiniGame", "Npc_Minigame", "Npc_Bowling", "Npc_Challenge",  // minigame hosts (personal games)
    };
    for (size_t i = 0; i < sizeof skip / sizeof *skip; i++)
        if (!strncmp(n, skip[i], strlen(skip[i]))) return -1;
    return 0;
}

struct Npc {
    Enemy fe;             // the stand-in the job-delegate swap works on (actor, unit, unit_id, vtable, hash, name, slots)
    uint32_t hash;
    uint64_t actor;
    float dist;           // from our player at the last frame
    bool guest_runs;      // host's decision: a guest's player is nearer, that guest runs it
    int8_t owner_pid;     // host: which guest
    uint64_t owner_ns;    // host: when the owner last changed
    bool mine;            // our game runs its AI now
    bool lock;            // our player is close / in an event: never followed (own AI)
    bool following;       // AI off, moved to the owner's pose
    uint64_t body;        // follower: its physics body (0: moved by its matrices)
    float off[3];         // follower with a body: body position minus matrix position (when it began to follow)
    float shown[3], rot[4];  // follower: the pose we put it in (feet, quaternion)
    char playing[32];     // follower: the owner's AS we last told it to play
    char as_now[32];      // the AS it plays (a runner's, read every third frame for the packet)
    bool as_have;
    char name[48];
};
static struct Npc npcs[NPC_SYNC_MAX];
static int npc_count;
static uint64_t npc_scan_ns, npc_log_ns;
static uint32_t npc_gen;
static float npc_me[3];
static int npc_others_n;
static float npc_others[COOP_MAX_PLAYERS][3];
static struct { bool ok; float pos[3]; } npc_peer[COOP_MAX_PLAYERS];  // host: each world guest in our area, fresh

static bool npc_alive(const struct Npc *n) {
    if (!in_window(n->actor) || !in_window(n->fe.unit)) return false;
    return LD32(n->fe.unit + UNIT_ID) == n->fe.unit_id && LD64(n->fe.unit + UNIT_ACTOR) == n->actor &&
           LD8(n->actor + PROC_STATE) != 3;
}
static bool npc_as_ok(const char *as) {  // an AS name from the network: letters, digits, underscore
    size_t n = strlen(as);
    if (n >= 32) return false;
    for (size_t i = 0; i < n; i++)
        if (!((as[i] >= 'a' && as[i] <= 'z') || (as[i] >= 'A' && as[i] <= 'Z') || (as[i] >= '0' && as[i] <= '9') || as[i] == '_'))
            return false;
    return true;
}
static void npc_mtx_quat(const float m[12], float q[4]) {  // a rotation matrix (3x4, row-major) -> x y z w
    float tr = m[0] + m[5] + m[10], s;
    if (tr > 0) {
        s = sqrtf(tr + 1) * 2, q[3] = 0.25f * s, q[0] = (m[9] - m[6]) / s, q[1] = (m[2] - m[8]) / s, q[2] = (m[4] - m[1]) / s;
    } else if (m[0] > m[5] && m[0] > m[10]) {
        s = sqrtf(1 + m[0] - m[5] - m[10]) * 2, q[3] = (m[9] - m[6]) / s, q[0] = 0.25f * s, q[1] = (m[1] + m[4]) / s,
        q[2] = (m[2] + m[8]) / s;
    } else if (m[5] > m[10]) {
        s = sqrtf(1 + m[5] - m[0] - m[10]) * 2, q[3] = (m[2] - m[8]) / s, q[0] = (m[1] + m[4]) / s, q[1] = 0.25f * s,
        q[2] = (m[6] + m[9]) / s;
    } else {
        s = sqrtf(1 + m[10] - m[0] - m[5]) * 2, q[3] = (m[4] - m[1]) / s, q[0] = (m[2] + m[8]) / s, q[1] = (m[6] + m[9]) / s,
        q[2] = 0.25f * s;
    }
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(l > 1e-6f) || !isfinite(l)) q[0] = q[1] = q[2] = 0, q[3] = 1;
    else
        for (int k = 0; k < 4; k++) q[k] /= l;
}

// The AI back, the original job pointers back (the swap's own undo); the copy is ours again
static void npc_release(struct Npc *n, const char *why) {
    if (n->following) {
        follow_end(&n->fe);
        LOG("[coop] npc %s %u own AI again (%s)\n", n->name, n->hash, why);
    }
    n->following = false;
    n->playing[0] = 0;
}
static void npc_forget(void) {  // the actors are gone (a load, an area change, the title screen): nothing is touched
    memset(npcs, 0, sizeof npcs);
    npc_count = 0;
    npc_scan_ns = 0;
    memset(npc_peer, 0, sizeof npc_peer);
}

// The pose of a following copy: the body (when it has one) and both actor matrices
static void npc_put(uint64_t a, uint64_t body, const float p[3], const float off[3], const float q[4]) {
    if (in_window(body) && LD64(body) == G(A_RIGID_BODY_VT)) {
        float bp[3] = {p[0] + off[0], p[1] + off[1], p[2] + off[2]};
        static const uint32_t pos_at[] = {0x1a0, 0x1b0, 0x1c0, 0x250};  // (enemy_put_pose: more copies of the position)
        for (int k = 0; k < 4; k++) memcpy((void *)(uintptr_t)(body + pos_at[k]), bp, 12);
        memcpy((void *)(uintptr_t)(body + 0x1d0), q, 16);
        memcpy((void *)(uintptr_t)(body + 0x1e0), q, 16);
    }
    fauna_put_mtx(a, p, q);
}

// ---- scan (every NPC_SCAN_NS): the nearest placed NPCs within NPC_RADIUS of the nearer player
typedef struct { uint64_t actor; float dist; char name[48]; } NpcSeen;
static NpcSeen npc_seen[64];
static int npc_seen_n;
static bool npc_known_actor(uint64_t a) {
    for (int j = 0; j < npc_count; j++)
        if (npcs[j].actor == a) return true;
    return false;
}
static void npc_seen_one(uint64_t a, const char *name) {
    float p[3], d = fauna_dist(a, npc_me, p);
    for (int i = 0; i < npc_others_n; i++) {
        float dp = fauna_d(p, npc_others[i]);
        if (dp < d) d = dp;
    }
    if (d > (npc_known_actor(a) ? NPC_KEEP_R : NPC_RADIUS) || npc_seen_n >= 64) return;
    NpcSeen *s = &npc_seen[npc_seen_n++];
    s->actor = a, s->dist = d;
    snprintf(s->name, sizeof s->name, "%s", name);
}
static void npc_scan(Cpu *c, uint64_t pa) {
    npc_seen_n = 0;
    walk_actors(c, pa, npc_want, npc_seen_one);
    for (int i = 1; i < npc_seen_n; i++) {  // nearest first (insertion sort, a few dozen at most)
        NpcSeen t = npc_seen[i];
        int k = i;
        while (k > 0 && npc_seen[k - 1].dist > t.dist) npc_seen[k] = npc_seen[k - 1], k--;
        npc_seen[k] = t;
    }
    static struct Npc next[NPC_SYNC_MAX];
    int nn = 0;
    bool kept[NPC_SYNC_MAX] = {0};
    for (int i = 0; i < npc_seen_n && nn < NPC_SYNC_MAX; i++) {
        uint64_t a = npc_seen[i].actor;
        int j = 0;
        while (j < npc_count && npcs[j].actor != a) j++;
        if (j < npc_count && npc_alive(&npcs[j])) {  // (known: keep its state)
            next[nn] = npcs[j];
            next[nn++].dist = npc_seen[i].dist;
            kept[j] = true;
            continue;
        }
        uint32_t hash = actor_hash(c, a);
        if (!hash) continue;  // (a run-time NPC: each game its own)
        struct Npc *n = &next[nn++];
        memset(n, 0, sizeof *n);
        n->hash = hash, n->actor = a, n->dist = npc_seen[i].dist, n->mine = true;
        snprintf(n->name, sizeof n->name, "%s", npc_seen[i].name);
        n->fe.hash = hash, n->fe.actor = a, n->fe.unit = LD64(a + PROC_UNIT), n->fe.unit_id = LD32(a + PROC_ID);
        n->fe.vtable = LD64(a);
        snprintf(n->fe.name, sizeof n->fe.name, "%s", n->name);
        LOG("[coop] npc %s %u tracked (%.1f m)\n", n->name, n->hash, n->dist);
    }
    for (int j = 0; j < npc_count; j++)
        if (!kept[j]) npc_release(&npcs[j], "out of range");
    memcpy(npcs, next, sizeof next[0] * (size_t)nn);
    npc_count = nn;
}

// ---- who runs it
static void npc_owner(struct Npc *n, bool in_event, uint64_t now) {
    float p[3], dh = fauna_dist(n->actor, npc_me, p);
    n->dist = dh;
    // our player about to talk / trade with it, or in an event: our own AI, never followed
    bool lock = in_event || dh < (n->lock ? NPC_TALK_LEAVE_R : NPC_TALK_R);
    n->lock = lock;
    uint32_t f = 0;
    double age = 99;
    bool known = coop_net_remote_enemy_flags(n->hash, &f, &age);
    if (!coop_net_is_host()) {  // guest: ours unless the host says it runs it (or another guest, whose position it passes on)
        bool host_runs = known && age < NPC_MAX_AGE && (f & COOP_ENEMY_LOADED) && !(f & COOP_ENEMY_GUEST_RUNS);
        n->mine = !host_runs || lock;
        return;
    }
    int was = n->guest_runs ? n->owner_pid : 0;
    int bg = -1, own = n->guest_runs ? n->owner_pid : 0;
    float bd = 1e30f, od = 1e30f;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) {  // the guests in our world that have it loaded
        if (!npc_peer[g].ok) continue;
        uint32_t fl = 0;
        double fage = 99;
        if (!coop_net_enemy_flags_of(g, n->hash, &fl, &fage) || fage >= 3.0 || !(fl & COOP_ENEMY_LOADED)) continue;
        float dg = fauna_d(p, npc_peer[g].pos);
        if (dg < bd) bd = dg, bg = g;
        if (g == own) od = dg;
    }
    int want = own;
    if (bg < 0) {
        want = 0;  // (no guest is there, or none has it loaded)
    } else {
        bool now_too = false;
        if (dh < NPC_TALK_R && dh <= bd) want = 0, now_too = true;       // (the host talks to it)
        else if (bd < NPC_TALK_R && bd < dh) want = bg, now_too = true;  // (a guest talks to it)
        else if (own == 0) {
            if (bd + NPC_MARGIN < dh) want = bg;
        } else if (od > 1e29f) {  // (its owner left or no longer has it)
            want = bd < dh ? bg : 0, now_too = true;
        } else if (dh + NPC_MARGIN < od) {
            want = 0;
        } else if (bg != own && bd + NPC_MARGIN < od) {
            want = bg;
        }
        if (want != own && !now_too && now - n->owner_ns <= NPC_HOLD_NS) want = own;
    }
    n->guest_runs = want > 0, n->owner_pid = (int8_t)want;
    if (want != was) {
        n->owner_ns = now;
        if (want > 0) LOG("[coop] npc %s %u: guest %d runs it now\n", n->name, n->hash, want);
        else LOG("[coop] npc %s %u: the host runs it now\n", n->name, n->hash);
    }
    n->mine = !n->guest_runs || lock;
}

// ---- follower: the owner's pose and AS
static void npc_follow(Cpu *c, struct Npc *n, uint64_t now, int idx) {
    float p[3], rot[4];
    double age = 99, fage = 99;
    char as[32] = "";
    uint32_t f = 0;
    bool fresh = coop_net_remote_enemy_pos(n->hash, p, rot, &age, as, sizeof as) && age < NPC_MAX_AGE &&
                 coop_net_remote_enemy_flags(n->hash, &f, &fage) && (f & COOP_ENEMY_MTXPOS);
    if (!fresh) {
        npc_release(n, "no position from the other side");
        return;
    }
    float ql = rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3];
    if (!(ql > 0.8f && ql < 1.2f)) {
        npc_release(n, "bad rotation");
        return;
    }
    for (int k = 0; k < 3; k++)
        if (!isfinite(p[k]) || fabsf(p[k]) > 100000.0f) {
            npc_release(n, "bad position");
            return;
        }
    as[sizeof as - 1] = 0;
    const float *am = (const float *)(uintptr_t)(n->actor + ACTOR_MTX);
    if (!n->following) {
        if (now < n->fe.nowrap_ns) return;
        uint64_t body = enemy_body_ex(n->actor, false);  // (the first two paths only: as before the third was added)
        if (!follow_begin(&n->fe)) {  // (no delegate slot found: it keeps its own AI, asked again in 10 s)
            n->fe.nowrap_ns = now + 10000000000ull;
            return;
        }
        n->body = body;
        for (int k = 0; k < 3; k++) {
            n->shown[k] = am[3 + 4 * k];
            n->off[k] = body ? fauna_f32(body + 0x1a0 + (uint64_t)k * 4) - am[3 + 4 * k] : 0.0f;
        }
        n->following = true;
        n->playing[0] = 0;
        float dx = p[0] - n->shown[0], dz = p[2] - n->shown[2];
        LOG("[coop] npc %s %u follows the other side (AI off; %.1f m apart; %s)\n", n->name, n->hash, sqrtf(dx * dx + dz * dz),
            body ? "body + matrix" : "matrix only");
    }
    if (!(LD8(n->actor + ENEMY_FLAGS) & ENEMY_SKIP_AI))  // (something cleared it)
        ST8(n->actor + ENEMY_FLAGS, LD8(n->actor + ENEMY_FLAGS) | ENEMY_SKIP_AI);
    if (n->body && !(in_window(n->body) && LD64(n->body) == G(A_RIGID_BODY_VT))) n->body = 0;
    float d2 = 0;
    for (int k = 0; k < 3; k++) d2 += (p[k] - n->shown[k]) * (p[k] - n->shown[k]);
    // (leave it alone when it already matches: no write below 2 cm and a near-equal facing)
    float dq = fabsf(rot[0] * n->rot[0] + rot[1] * n->rot[1] + rot[2] * n->rot[2] + rot[3] * n->rot[3]);
    bool same = d2 < 0.0004f && dq > 0.9999f;
    for (int k = 0; k < 3; k++) n->shown[k] = d2 > 64.0f ? p[k] : n->shown[k] + (p[k] - n->shown[k]) * 0.3f;
    memcpy(n->rot, rot, sizeof n->rot);
    if (!same) npc_put(n->actor, n->body, n->shown, n->off, n->rot);
    if (as[0] && npc_as_ok(as) && (strcmp(n->playing, as) || (net_frames + (uint64_t)idx) % 6 == 0)) {
        char cur[64];
        enemy_as_name(c, n->actor, cur, sizeof cur);
        if (strcmp(cur, as)) {
            play_as(c, n->actor, as, 0, 0);
            if (strcmp(n->playing, as)) {
                snprintf(n->playing, sizeof n->playing, "%s", as);
                LOG("[coop] npc %s %u plays the other side's %s (was %s)\n", n->name, n->hash, as, cur);
            }
        } else {
            snprintf(n->playing, sizeof n->playing, "%s", as);
        }
    }
}

// Each frame, from enemies_frame (before its packet is closed): scan, owners, followers; writes up to `max` entries for the
// packet into `out` (nearest first) and returns how many.
static uint64_t npc_ran;  // (net_frames of the last npc_frame that got through)
static int npc_frame(Cpu *c, uint64_t pinfo, const float me[3], CoopEnemyDamage *out, int max) {
    if (!npc_on() || !enemies_ready()) return 0;
    uint64_t now = plat_now_ns();
    uint32_t here = 0;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != npc_gen) npc_gen = cop_g.gen, npc_forget();
    if (!ok || load_on || !share_in_world()) return 0;
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa)) return 0;
    npc_ran = net_frames;
    enemies_init();  // (registers the swap's host functions; harmless when enemies_frame did already)
    memcpy(npc_me, me, sizeof npc_me);
    // the other players in our world and area (their positions: the scan measures from the nearer player; the host weighs
    // each guest for the ownership)
    npc_others_n = 0;
    memset(npc_peer, 0, sizeof npc_peer);
    uint32_t worlds = coop_net_world_players(1.0);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        if (!(worlds >> pid & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool got = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        if (!got || age >= 1.0 || !(rs.flags & COOP_FLAG_IN_WORLD) || rs.area != here || !isfinite(rs.pos[0]) ||
            !isfinite(rs.pos[1]) || !isfinite(rs.pos[2]))
            continue;
        if (npc_others_n < COOP_MAX_PLAYERS) memcpy(npc_others[npc_others_n++], rs.pos, 12);
        if (pid > 0) npc_peer[pid].ok = true, memcpy(npc_peer[pid].pos, rs.pos, 12);
    }
    if (now >= npc_scan_ns) {
        npc_scan_ns = now + NPC_SCAN_NS;
        npc_scan(c, pa);
    }
    bool in_event = framepace_in_event();
    for (int i = 0; i < npc_count; i++) {
        struct Npc *n = &npcs[i];
        if (!n->actor) continue;
        if (!npc_alive(n)) {
            LOG("[coop] npc %s %u gone\n", n->name, n->hash);
            n->actor = 0, n->following = false, n->fe.nslots = 0;
            continue;
        }
        if (n->fe.unfreeze && !n->following) {  // (a job wrapper already running when it stopped may have set the bit)
            n->fe.unfreeze--;
            ST8(n->actor + ENEMY_FLAGS, LD8(n->actor + ENEMY_FLAGS) & ~ENEMY_SKIP_AI);
        }
        npc_owner(n, in_event, now);
        if (n->mine) {
            if (n->following) npc_release(n, n->lock ? "our player is close / in an event" : "this side runs it now");
        } else {
            npc_follow(c, n, now, i);
        }
    }
    // packet entries: the nearest loaded NPCs (npcs[] is nearest first from the last scan), as many as the enemies left room for
    int m = 0, lim = max < NPC_SEND_MAX ? max : NPC_SEND_MAX;
    for (int i = 0; i < npc_count && m < lim; i++) {
        struct Npc *n = &npcs[i];
        if (!n->actor) continue;
        CoopEnemyDamage *o = &out[m++];
        *o = (CoopEnemyDamage){.hash = n->hash, .flags = COOP_ENEMY_LOADED};
        if (coop_net_is_host() && n->guest_runs) {
            int pid = n->owner_pid > 0 ? n->owner_pid : coop_net_partner_id();
            o->flags |= COOP_ENEMY_GUEST_RUNS;
            if (pid > 0) o->flags |= ((uint32_t)pid << COOP_ENEMY_OWNER_SHIFT) & COOP_ENEMY_OWNER_MASK;
        }
        if (n->mine && !n->following) {
            float mt[12];
            memcpy(mt, (const void *)(uintptr_t)(n->actor + ACTOR_MTX), sizeof mt);
            bool fin = true;
            for (int k = 0; k < 12; k++) fin = fin && isfinite(mt[k]);
            if (fin) {
                o->flags |= COOP_ENEMY_POS | COOP_ENEMY_MTXPOS;
                o->pos[0] = mt[3], o->pos[1] = mt[7], o->pos[2] = mt[11];
                npc_mtx_quat(mt, o->rot);
                if (!n->as_have || (net_frames + (uint64_t)i) % 3 == 0) {
                    enemy_as_name(c, n->actor, n->as_now, sizeof n->as_now);
                    n->as_have = true;
                }
                snprintf(o->as, sizeof o->as, "%s", n->as_now);
            }
        }
    }
    if (npc_log_on() && now - npc_log_ns > 5000000000ull) {
        npc_log_ns = now;
        int fol = 0, run = 0;
        for (int i = 0; i < npc_count; i++) fol += npcs[i].following, run += npcs[i].actor && npcs[i].mine;
        LOG("[coop] npc: %d tracked, %d run here, %d following, %d entries sent (room for %d), %s\n", npc_count, run, fol, m, max,
            coop_net_is_host() ? "host" : "guest");
    }
    return m;
}

// After enemies_frame rebuilt pub[] for the job threads: the NPC followers go in too (a free slot, or their own)
static void npc_publish(void) {
    if (!npc_count) return;
    if (npc_ran != net_frames) {  // (enemies_frame stopped early: an extra guest, a load)
        for (int i = 0; i < npc_count; i++) npc_release(&npcs[i], "not run");
        return;
    }
    pub_begin();
    for (int i = 0; i < npc_count; i++) {
        const struct Npc *n = &npcs[i];
        if (!n->following || !n->actor || !n->fe.nslots) continue;
        int slot = -1;
        for (int k = 0; k < FOLLOW_MAX && slot < 0; k++)
            if (pub[k].actor == n->actor) slot = k;
        for (int k = 0; k < FOLLOW_MAX && slot < 0; k++)
            if (!pub[k].actor) slot = k;
        if (slot < 0) continue;
        FollowPub *q = &pub[slot];
        memset(q, 0, sizeof *q);
        // (body 0: the thawed jobs run, nothing is put back after them: the pose is written once a frame, see the header)
        q->actor = n->actor, q->vtable = n->fe.vtable, q->unit = n->fe.unit, q->unit_id = n->fe.unit_id;
    }
    pub_end();
}

RT_ON_RESET(coop_npc_reset) {
    npc_forget();
    npc_gen = 0;
    npc_log_ns = 0;
}
