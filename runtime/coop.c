// Co-op (in progress, game version 1.9.0 only): a port of SavageWind-Coop's game side (github.com/Jaumjvrs/
// SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; its runtime/coop.c).
// docs/ESTUDO-PORT-SAVAGEWIND-COOP-2026-11-27.md has the plan.
//
// rt_coop_frame runs at the start of every game frame on the game's main thread: from rt_vfr_update (Recompiled:
// tools/patches.py's VFR patch) or native.c's VFR fix (Native), because guest functions must run on a guest thread.
//
// P0: the runtime asks the game to create an actor and moves it every frame (LARECOMP_COOP_SPAWN=<actor name>: one
//     beside Link, circling him - a test).
// P1: the network (runtime/coop_net.c, upstream's, same wire format): each phone sends its Link's position, facing and
//     area 20 times a second; every other player (up to 3) in the same area shows as a stand-in figure moved to where
//     they are. SAVAGEWIND_COOP_PORT=<port> hosts, SAVAGEWIND_COOP_PEER=<ip>:<port> joins (upstream's variables);
//     LARECOMP_COOP_FIGURE=<actor> the stand-in (Npc_HatenoVillage001: a Hateno villager), until P2's own Link.
//
// The game side (1.9.0, found by SavageWind-Coop's static analysis):
//   0x7001535900 Actor *create_now(creator, const char *name, heap, params *, background, 0): NULL if not created
//   creator = **(0x7001d66550), heap = *(**(0x7001d66558) + 0x28)
//   params: {vtable = *(0x7001d664b0) + 0x10, 0, buffer[0xc4]}; buffer cleared by 0x700112615c(buffer) and filled by
//     0x7001126168(buffer, value *, key SafeString *, size, type): key "@P" (0x7001632442), vec3 (size 12, type 4).
//   SafeString: {vtable = *(0x7001d66260) + 0x10, const char *}.
//   0x7001514bac bool delete_actor(actor, reason): the game's own removal (0: already gone).
//   The player: *(0x7001e13ed0) (PlayerInfo): +0x88 its position (3 floats), +0x60 the player actor. An actor's world
//   matrix (sead::Matrix34f, 3 rows of 4 floats, translation in the 4th column) at +0x398, a second copy at +0x3d0.
//   The area: the current map's type and name (SafeStrings at 0x7001dae3a0 / 0x7001dae3d8, their text at +8).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"
#include "cpu.h"
#include "hle.h"
#include "rt.h"

// 1.9.0's canonical addresses (0x7000000000 + offset) -> where main is in this run's guest window (rt.h: it moves on
// Android)
#define G(a) ((uint64_t)(a) - 0x7000000000ull + MAIN_BASE)

#define A_CREATE_NOW 0x7001535900ull
#define A_PARAMS_INIT 0x700112615cull
#define A_PARAMS_ADD 0x7001126168ull
#define A_CREATOR_SLOT 0x7001d66550ull
#define A_HEAPS_SLOT 0x7001d66558ull
#define A_PARAMS_VT_SLOT 0x7001d664b0ull
#define A_SAFESTRING_VT_SLOT 0x7001d66260ull
#define A_KEY_POS 0x7001632442ull  // "@P"
#define A_DELETE_ACTOR 0x7001514bacull
#define A_PLAYER_INFO 0x7001e13ed0ull
#define A_MAP_TYPE 0x7001dae3a0ull
#define A_MAP_NAME 0x7001dae3d8ull
#define ACTOR_MTX 0x398
#define ACTOR_MTX2 0x3d0
#define PINFO_POS 0x88
#define PINFO_PLAYER 0x60

// The first instructions of the functions, as in 1.9.0: nothing is called when the code differs
static const struct { uint64_t addr; uint32_t word; } expect[] = {
    {A_CREATE_NOW, 0xa9be7bfd},    // stp x29, x30, [sp, #-0x20]!
    {A_PARAMS_INIT, 0x52801882},   // mov w2, #0xc4
    {A_PARAMS_ADD, 0x79c00408},    // ldrsh w8, [x0, #2]
    {A_DELETE_ACTOR, 0xa9bb7bfd},  // stp x29, x30, [sp, #-0x50]!
};

static bool in_window(uint64_t a) { return a >= GUEST_LO && a < GUEST_HI; }

static int code_ok = -1;
static bool code_matches(void) {
    if (code_ok < 0) {
        code_ok = g_game_version == 190;
        for (unsigned i = 0; code_ok && i < sizeof expect / sizeof *expect; i++)
            if (LD32(G(expect[i].addr)) != expect[i].word) {
                LOG("[coop] 1.9.0's code differs at %llx: co-op off\n", (unsigned long long)expect[i].addr);
                code_ok = 0;
            }
    }
    return code_ok > 0;
}

// The world is up when the player is somewhere other than 0 0 0 (the title screen's demo scene has one there)
static uint64_t player_pos(float p[3]) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    if (!in_window(pinfo)) return 0;
    memcpy(p, (void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || (p[0] == 0 && p[1] == 0 && p[2] == 0)) return 0;
    return pinfo;
}

static float player_yaw(uint64_t pinfo) {  // degrees, write_mtx's convention
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa)) return 0;
    float m[12];
    memcpy(m, (void *)(uintptr_t)(pa + ACTOR_MTX), sizeof m);
    return isfinite(m[0]) && isfinite(m[2]) ? atan2f(m[2], m[0]) * 57.29578f : 0;
}

static void write_mtx(uint64_t m, const float p[3], float yaw_deg) {
    float a = yaw_deg * 3.14159265f / 180, cs = cosf(a), sn = sinf(a);
    float v[12] = {cs, 0, sn, p[0], 0, 1, 0, p[1], -sn, 0, cs, p[2]};
    memcpy((void *)(uintptr_t)m, v, sizeof v);
}

// crc32 (zlib's polynomial: upstream hashes the area with zlib's crc32, kept the same for its wire format)
static uint32_t crc32_text(const char *s) {
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; s++) {
        c ^= (uint8_t)*s;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

// The area the player is in: "MainField" for the whole overworld, else the map's type and name ("CDungeon/Dungeon126")
static uint32_t local_area(void) {
    uint64_t t = LD64(G(A_MAP_TYPE) + 8), n = LD64(G(A_MAP_NAME) + 8);
    const char *type = in_window(t) ? (const char *)(uintptr_t)t : "", *name = in_window(n) ? (const char *)(uintptr_t)n : "";
    char text[96];
    if (!strcmp(type, "MainField")) snprintf(text, sizeof text, "%s", type);
    else snprintf(text, sizeof text, "%.40s/%.40s", type, name);
    return crc32_text(text);
}

// Creates `name` at pos now (game thread). The registers are the caller's: kept as they were.
static uint64_t create_mem;  // guest block reused by every creation
static uint64_t spawn_now(Cpu *c, const char *name, const float pos[3]) {
    if (!create_mem) create_mem = (uint64_t)(uintptr_t)hle_alloc(0x400);
    uint64_t m = create_mem, params = m + 0x40, key = m + 0x140, vpos = m + 0x160, vname = m + 0x180;
    size_t n = strlen(name);
    if (!m || n > 0x7f) return 0;
    memcpy((void *)(uintptr_t)vname, name, n + 1);
    uint64_t cs = LD64(G(A_CREATOR_SLOT)), hs = LD64(G(A_HEAPS_SLOT));
    uint64_t creator = in_window(cs) ? LD64(cs) : 0;
    uint64_t hp = in_window(hs) ? LD64(hs) : 0, heap = in_window(hp) ? LD64(hp + 0x28) : 0;
    if (!in_window(creator) || !in_window(heap)) return 0;  // (the world isn't up yet)
    Cpu saved = *c;
    ST64(params, LD64(G(A_PARAMS_VT_SLOT)) + 0x10);
    ST64(params + 8, 0);
    c->x[0] = params + 0x10;
    guest_call(c, G(A_PARAMS_INIT));
    ST64(key, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(key + 8, G(A_KEY_POS));
    memcpy((void *)(uintptr_t)vpos, pos, 12);
    c->x[0] = params + 0x10, c->x[1] = vpos, c->x[2] = key, c->x[3] = 12, c->x[4] = 4;
    guest_call(c, G(A_PARAMS_ADD));
    c->x[0] = creator, c->x[1] = vname, c->x[2] = heap, c->x[3] = params, c->x[4] = 0, c->x[5] = 0;
    guest_call(c, G(A_CREATE_NOW));
    uint64_t actor = c->x[0];
    *c = saved;
    LOG("[coop] create %s at %.1f %.1f %.1f -> actor %llx\n", name, pos[0], pos[1], pos[2], (unsigned long long)actor);
    return in_window(actor) ? actor : 0;
}

static void despawn_now(Cpu *c, uint64_t actor) {
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = 0;
    guest_call(c, G(A_DELETE_ACTOR));
    *c = saved;
}

// An actor of ours: dropped when the scene it lived in is gone (another player pointer: a save loaded, a shrine
// entered) or when it is freed (its vtable changed) - writing to it then corrupted the game's memory (P0's first run)
typedef struct { uint64_t actor, vtable, pinfo; } Owned;
static bool owned_alive(Owned *o, uint64_t pinfo) {
    if (!o->actor) return false;
    if (o->pinfo != pinfo || LD64(o->actor) != o->vtable) { o->actor = 0; return false; }
    return true;
}
static void owned_set(Owned *o, uint64_t actor, uint64_t pinfo) {
    o->actor = actor, o->pinfo = pinfo, o->vtable = actor ? LD64(actor) : 0;
}

// ---- P0: one actor circling Link (LARECOMP_COOP_SPAWN)
static struct {
    Owned o;
    uint64_t frames;
    int tries;
} p0;

static void p0_frame(Cpu *c, const char *spawn, uint64_t pinfo, const float p[3]) {
    if (p0.tries < 0) return;
    if (p0.o.actor && !owned_alive(&p0.o, pinfo)) LOG("[coop] %s: dropped (another scene, or gone)\n", spawn), p0.frames = 0;
    p0.frames++;
    if (!p0.o.actor) {
        if (p0.frames < 300 || p0.frames % 60) return;  // (a few seconds into the world, then once a second)
        float at[3] = {p[0] + 3, p[1] + 1, p[2]};
        owned_set(&p0.o, spawn_now(c, spawn, at), pinfo);
        if (!p0.o.actor && ++p0.tries >= 5) p0.tries = -1, LOG("[coop] %s: not created after 5 tries, giving up\n", spawn);
        return;
    }
    float t = (float)(p0.frames % 180) / 180.0f * 6.2831853f;  // (a 3 m circle around Link, a turn every 6 s)
    float at[3] = {p[0] + 3 * cosf(t), p[1], p[2] + 3 * sinf(t)};
    write_mtx(p0.o.actor + ACTOR_MTX, at, -t * 57.29578f);
    write_mtx(p0.o.actor + ACTOR_MTX2, at, -t * 57.29578f);
}

// ---- P1: the network and a stand-in figure per remote player
#define FIGURES 3  // (4 players: us and 3 others)
static struct {
    int pid;  // the player it stands for (-1: free)
    Owned o;
    uint64_t retry_frame;
    float pos[3], yaw;
} fig[FIGURES];
static uint64_t net_frames, last_speed_frame;
static float last_pos[3];

static const char *figure_actor(void) {
    static const char *f;
    if (!f) {
        f = getenv("LARECOMP_COOP_FIGURE");
        if (!f || !*f) f = "Npc_HatenoVillage001";
    }
    return f;
}

static void net_frame(Cpu *c, uint64_t pinfo, const float p[3]) {
    net_frames++;
    uint32_t area = local_area();
    // what we send
    CoopState s;
    memset(&s, 0, sizeof s);
    memcpy(s.pos, p, sizeof s.pos);
    s.yaw = player_yaw(pinfo);
    if (last_speed_frame) {
        float dx = p[0] - last_pos[0], dz = p[2] - last_pos[2];
        s.speed = sqrtf(dx * dx + dz * dz) * 30;  // (m/s at 30 fps; P1 draws no animation from it yet)
    }
    memcpy(last_pos, p, sizeof last_pos), last_speed_frame = net_frames;
    s.area = area;
    coop_net_set_local(&s);
    // the others: a figure each, in our area, fresh within 3 s
    uint32_t players = coop_net_players(3.0);
    for (int i = 0; i < FIGURES; i++) {  // (figures whose player left, went elsewhere or is silent: removed)
        if (fig[i].pid < 0) continue;
        CoopState r;
        double age = 0;
        bool here = false;
        if (players >> fig[i].pid & 1) {
            coop_net_view(fig[i].pid);
            here = coop_net_get_remote(&r, &age) && r.area == area;
            coop_net_view(-1);
        }
        if (!here) {
            if (owned_alive(&fig[i].o, pinfo)) despawn_now(c, fig[i].o.actor);
            LOG("[coop] player %d: figure removed\n", fig[i].pid);
            memset(&fig[i], 0, sizeof fig[i]), fig[i].pid = -1;
        }
    }
    for (int pid = 0; pid < 32; pid++) {
        if (!(players >> pid & 1)) continue;
        CoopState r;
        double age = 0;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&r, &age);
        coop_net_view(-1);
        if (!ok || r.area != area || !isfinite(r.pos[0]) || !isfinite(r.pos[1]) || !isfinite(r.pos[2])) continue;
        int f = -1, free_slot = -1;
        for (int i = 0; i < FIGURES; i++) {
            if (fig[i].pid == pid) f = i;
            if (fig[i].pid < 0 && free_slot < 0) free_slot = i;
        }
        if (f < 0) {
            if (free_slot < 0) continue;  // (more players than figures)
            f = free_slot, fig[f].pid = pid;
            LOG("[coop] player %d: in our area\n", pid);
        }
        if (!owned_alive(&fig[f].o, pinfo)) {
            if (net_frames < fig[f].retry_frame) continue;
            owned_set(&fig[f].o, spawn_now(c, figure_actor(), r.pos), pinfo);
            if (!fig[f].o.actor) { fig[f].retry_frame = net_frames + 60; continue; }
        }
        write_mtx(fig[f].o.actor + ACTOR_MTX, r.pos, r.yaw);
        write_mtx(fig[f].o.actor + ACTOR_MTX2, r.pos, r.yaw);
        memcpy(fig[f].pos, r.pos, sizeof fig[f].pos), fig[f].yaw = r.yaw;
    }
    if (net_frames % 300 == 0) {
        uint32_t sent = 0, received = 0;
        bool known = false;
        coop_net_stats(&sent, &received, &known);
        int nf = 0;
        for (int i = 0; i < FIGURES; i++) nf += fig[i].pid >= 0 && fig[i].o.actor;
        LOG("[coop] net: %s, id %d, players %#x, %d figure%s, sent %u, received %u, us at %.1f %.1f %.1f\n",
            coop_net_is_host() ? "host" : "guest", coop_net_my_id(), players, nf, nf == 1 ? "" : "s", sent, received,
            p[0], p[1], p[2]);
    }
}

void rt_coop_frame(Cpu *c) {
    static int init;
    static const char *spawn;
    if (!init) {
        init = 1;
        spawn = getenv("LARECOMP_COOP_SPAWN");
        if (spawn && !*spawn) spawn = NULL;
        for (int i = 0; i < FIGURES; i++) fig[i].pid = -1;
        coop_net_init();  // (SAVAGEWIND_COOP_PORT / _PEER; nothing without them)
    }
    if (!c || (!spawn && !coop_net_on()) || !code_matches()) return;
    float p[3];
    uint64_t pinfo = player_pos(p);
    if (!pinfo) return;
    if (spawn) p0_frame(c, spawn, pinfo, p);
    if (coop_net_on()) net_frame(c, pinfo, p);
}

RT_ON_RESET(coop_reset) {
    memset(&p0, 0, sizeof p0);
    memset(fig, 0, sizeof fig);
    for (int i = 0; i < FIGURES; i++) fig[i].pid = -1;
    create_mem = 0, code_ok = -1, net_frames = last_speed_frame = 0;
}
