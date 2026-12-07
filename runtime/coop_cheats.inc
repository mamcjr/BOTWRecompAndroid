// Cheats (runtime/cheats.h, the menu's Cheats page): run from co-op's game frame (rt_coop_frame, the game's thread) while
// the world is up and no co-op room is open. Plain writes to the actors' life (ACTOR+0x848, the s32 co-op reads too):
// nothing of the game's code changes, so Native and Recompiled behave the same.
//   Infinite health: Link's life never goes below the highest it has been since he was loaded (food, fairies and heart
//     containers raise it). Restored at the next frame, so a hit bigger than all his hearts still ends the game.
//   One-hit KO: an enemy (an Enemy_ actor, the dragons aside) that loses any life drops to 0, the direct write co-op uses for kills.
//     Enemies are found by walking the actors near Link 4 times a second; one hit within that time of it appearing
//     counts from its next one.
#include "cheats.h"

#define CHEAT_LIFE 0x848
#define CHEAT_SCAN_NS 250000000ull
#define CHEAT_FOES 256

static _Atomic bool cheat_flags[CHEAT_COUNT];
static struct { uint64_t pa; int32_t keep; } cheat_hp;
typedef struct { uint64_t a, unit; uint32_t id; int32_t last; } CheatFoe;
static CheatFoe cheat_foe[CHEAT_FOES];
static int cheat_nfoes;
static uint64_t cheat_scan_ns;

bool rt_cheats_available(void) { return rt_game_version() == 190; }
bool rt_cheat_on(int which) { return which >= 0 && which < CHEAT_COUNT && atomic_load(&cheat_flags[which]); }
void rt_cheat_set(int which, bool on) {
    if (which < 0 || which >= CHEAT_COUNT || atomic_exchange(&cheat_flags[which], on) == on) return;
    LOG("[cheats] %s %s\n", which == CHEAT_INF_HEALTH ? "infinite health" : "one-hit KO", on ? "on" : "off");
}
static bool cheats_any(void) {
    for (int i = 0; i < CHEAT_COUNT; i++)
        if (atomic_load(&cheat_flags[i])) return true;
    return false;
}

static bool cheat_foe_alive(uint64_t a, uint64_t unit, uint32_t id) {
    return in_window(a) && LD64(a + PROC_UNIT) == unit && LD32(a + PROC_ID) == id && LD8(a + PROC_STATE) != 3;
}
static int cheat_foe_want(const char *name) {  // (the dragons fly a fixed route and cannot die: coop_foes.inc)
    return !strncmp(name, "Enemy_", 6) && strncmp(name, "Enemy_Dragon", 12) ? 0 : -1;
}
static void cheat_foe_seen(uint64_t a, const char *name) {
    (void)name;
    for (int i = 0; i < cheat_nfoes; i++)
        if (cheat_foe[i].a == a) return;
    if (cheat_nfoes == CHEAT_FOES) return;
    int32_t life = (int32_t)LD32(a + CHEAT_LIFE);
    if (life <= 0 || life > 100000) return;
    cheat_foe[cheat_nfoes++] = (CheatFoe){a, LD64(a + PROC_UNIT), LD32(a + PROC_ID), life};
}

static void cheats_not_in_world(void) {
    cheat_hp.pa = 0, cheat_hp.keep = 0;
    cheat_nfoes = 0, cheat_scan_ns = 0;
}

static void cheats_frame(Cpu *c, uint64_t pinfo) {
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa)) return;
    if (rt_cheat_on(CHEAT_INF_HEALTH)) {
        int32_t life = (int32_t)LD32(pa + CHEAT_LIFE);
        if (pa != cheat_hp.pa) cheat_hp.pa = pa, cheat_hp.keep = life;  // (Link loaded again: his life now is the mark)
        if (life > cheat_hp.keep) cheat_hp.keep = life;
        else if (life > 0 && life < cheat_hp.keep) ST32(pa + CHEAT_LIFE, cheat_hp.keep);
    } else {
        cheat_hp.pa = 0;
    }
    if (!rt_cheat_on(CHEAT_ONE_HIT)) {
        cheat_nfoes = 0;
        return;
    }
    uint64_t now = plat_now_ns();
    if (now >= cheat_scan_ns) {
        cheat_scan_ns = now + CHEAT_SCAN_NS;
        int n = 0;  // (the gone ones out first)
        for (int i = 0; i < cheat_nfoes; i++)
            if (cheat_foe_alive(cheat_foe[i].a, cheat_foe[i].unit, cheat_foe[i].id)) cheat_foe[n++] = cheat_foe[i];
        cheat_nfoes = n;
        walk_actors(c, pa, cheat_foe_want, cheat_foe_seen);
    }
    for (int i = 0; i < cheat_nfoes; i++) {
        if (!cheat_foe_alive(cheat_foe[i].a, cheat_foe[i].unit, cheat_foe[i].id)) continue;
        int32_t life = (int32_t)LD32(cheat_foe[i].a + CHEAT_LIFE);
        if (life > 0 && life < cheat_foe[i].last) {
            ST32(cheat_foe[i].a + CHEAT_LIFE, 0);
            LOG("[cheats] one-hit KO: an enemy at %d life (was %d) down to 0\n", life, cheat_foe[i].last);
            life = 0;
        }
        cheat_foe[i].last = life;
    }
}
