// Co-op (in progress, game version 1.9.0 only): a port of SavageWind-Coop's game side (github.com/Jaumjvrs/
// SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; its runtime/coop.c).
// docs/ESTUDO-PORT-SAVAGEWIND-COOP-2026-11-27.md has the plan.
//
// P0 (this file so far): the runtime asks the game to create an actor and moves it every game frame - the base of a
// remote player's avatar - in both game code modes. rt_coop_frame runs at the start of every game frame on the game's
// main thread: from rt_vfr_update (Recompiled: tools/patches.py's VFR patch) or native.c's VFR fix (Native), because
// guest functions must run on a guest thread.
//
// LARECOMP_COOP_SPAWN=<actor name>: create that actor beside Link once the world is up, then circle it around him.
//
// The game side (1.9.0, found by SavageWind-Coop's static analysis):
//   0x7001535900 Actor *create_now(creator, const char *name, heap, params *, background, 0): NULL if not created
//   creator = **(0x7001d66550), heap = *(**(0x7001d66558) + 0x28)
//   params: {vtable = *(0x7001d664b0) + 0x10, 0, buffer[0xc4]}; buffer cleared by 0x700112615c(buffer) and filled by
//     0x7001126168(buffer, value *, key SafeString *, size, type): key "@P" (0x7001632442), vec3 (size 12, type 4).
//   SafeString: {vtable = *(0x7001d66260) + 0x10, const char *}.
//   The player: *(0x7001e13ed0) + 0x88, its position (3 floats). An actor's world matrix (sead::Matrix34f, 3 rows of
//   4 floats, translation in the 4th column) at +0x398, a second copy at +0x3d0.
#include <math.h>
#include <stdlib.h>
#include <string.h>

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
#define A_PLAYER_INFO 0x7001e13ed0ull
#define ACTOR_MTX 0x398
#define ACTOR_MTX2 0x3d0

// The first instructions of the functions, as in 1.9.0: nothing is called when the code differs
static const struct { uint64_t addr; uint32_t word; } expect[] = {
    {A_CREATE_NOW, 0xa9be7bfd},   // stp x29, x30, [sp, #-0x20]!
    {A_PARAMS_INIT, 0x52801882},  // mov w2, #0xc4
    {A_PARAMS_ADD, 0x79c00408},   // ldrsh w8, [x0, #2]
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

static uint64_t player_pos(float p[3]) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    if (!in_window(pinfo)) return 0;
    memcpy(p, (void *)(uintptr_t)(pinfo + 0x88), 12);
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]) ? pinfo : 0;
}

static void write_mtx(uint64_t m, const float p[3], float yaw_deg) {
    float a = yaw_deg * 3.14159265f / 180, cs = cosf(a), sn = sinf(a);
    float v[12] = {cs, 0, sn, p[0], 0, 1, 0, p[1], -sn, 0, cs, p[2]};
    memcpy((void *)(uintptr_t)m, v, sizeof v);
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

static struct {
    uint64_t actor, vtable, pinfo, frames, tries;
    int state;  // 0 waiting for the world, 1 placed, -1 gave up
} p0;

void rt_coop_frame(Cpu *c) {
    static const char *spawn = (const char *)-1;
    if (spawn == (const char *)-1) {
        spawn = getenv("LARECOMP_COOP_SPAWN");
        if (spawn && !*spawn) spawn = NULL;
    }
    if (!spawn || !c || p0.state < 0 || !code_matches()) return;
    float p[3];
    uint64_t pinfo = player_pos(p);
    // The title screen's demo has a player at 0 0 0: not the world yet. A new player (another scene: a save loaded, a
    // shrine entered) means the scene our actor lived in is gone, and the actor with it - writing to it then corrupted
    // the game's memory (P0's first run, on both modes); so does an actor whose vtable changed (freed, reused)
    if (!pinfo || (p[0] == 0 && p[1] == 0 && p[2] == 0)) return;
    if (p0.actor && (pinfo != p0.pinfo || LD64(p0.actor) != p0.vtable)) {
        LOG("[coop] %s: %s, dropped\n", spawn, pinfo != p0.pinfo ? "another scene" : "gone");
        p0.actor = 0, p0.frames = 0;
    }
    p0.pinfo = pinfo;
    p0.frames++;
    if (!p0.actor) {
        if (p0.frames < 300 || p0.frames % 60) return;  // (a few seconds into the world, then once a second)
        float at[3] = {p[0] + 3, p[1] + 1, p[2]};
        p0.actor = spawn_now(c, spawn, at);
        if (!p0.actor && ++p0.tries >= 5) {
            p0.state = -1;
            LOG("[coop] %s: not created after 5 tries, giving up\n", spawn);
        }
        if (p0.actor) p0.state = 1, p0.vtable = LD64(p0.actor);
        return;
    }
    // (P0's test motion: a 3 m circle around Link, a turn every 6 s at 30 fps)
    float t = (float)(p0.frames % 180) / 180.0f * 6.2831853f;
    float at[3] = {p[0] + 3 * cosf(t), p[1], p[2] + 3 * sinf(t)};
    write_mtx(p0.actor + ACTOR_MTX, at, -t * 57.29578f);
    write_mtx(p0.actor + ACTOR_MTX2, at, -t * 57.29578f);
    if (p0.frames % 300 == 0)
        LOG("[coop] %s at %.1f %.1f %.1f (Link at %.1f %.1f %.1f)\n", spawn, at[0], at[1], at[2], p[0], p[1], p[2]);
}

RT_ON_RESET(coop_reset) { memset(&p0, 0, sizeof p0); create_mem = 0; code_ok = -1; }
