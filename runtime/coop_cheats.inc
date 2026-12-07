// Cheats (runtime/cheats.h, the menu's Cheats page): run from co-op's game frame (rt_coop_frame, the game's thread) while
// the world is up and no co-op room is open. Plain writes to state co-op already reads and writes; nothing of the game's
// code changes, so Native and Recompiled behave the same.
//   Infinite health: Link's life (ACTOR+0x848, the s32 co-op reads too) never goes below the highest it has been since he
//     was loaded (food, fairies and heart containers raise it). Restored at the next frame, so a hit bigger than all his
//     hearts still ends the game.
//   One-hit KO: an enemy (an Enemy_ actor, the dragons aside) that loses any life drops to 0, the direct write co-op uses
//     for kills. Enemies are found by walking the actors near Link 4 times a second; one hit within that time of it
//     appearing counts from its next one.
//   Rupees: the game flag CurrentRupee never goes below the highest it has been (spending gives them back). It is a
//     saved flag: the game saves the count it has.
//   Arrows: each arrow stack in the pouch (type 2, the count at item+0x20) never goes below the highest it has been.
//   Durability: the weapon, bow and shield Link has equipped (their actors' durability, +0xd4c, as coop_drops.inc writes
//     it) never go below the highest they have been since equipped. Their actors are the Weapon_ actors near Link named
//     as the pouch's equipped items.
//   Freeze time: the TimeMgr's hour (TM_TIME, coop_world.inc) stays where it was; a jump of more than an hour (sleeping,
//     a cutscene) is taken and held from there.
//   Clear weather: in the overworld, the weather's temporary override (coop_world.inc's, refreshed every frame) is clear
//     sky (type 0), unless a cutscene owns the weather.
#include "cheats.h"

#define CHEAT_LIFE 0x848
#define CHEAT_WEAPON_LIFE 0xd4c
#define CHEAT_SCAN_NS 250000000ull
#define CHEAT_FOES 256
#define CHEAT_GEAR 3
#define CHEAT_ARROW_STACKS 16
#define CHEAT_GEAR_NEAR_M 3.0f
#define CHEAT_HOUR 15.0f  // (TM_TIME's units in an hour)
#define CHEAT_LOGS 8      // restores logged per cheat

static const RtCheatInfo cheat_info[CHEAT_COUNT] = {
    [CHEAT_INF_HEALTH] = {"Infinite health",
                          "Link's hearts don't go down. A single hit bigger than all of his hearts can still end the game.",
                          "Link"},
    [CHEAT_ONE_HIT] = {"One-hit KO", "Any damage to an enemy defeats it, bosses included.", "Enemies"},
    [CHEAT_RUPEES] = {"Rupees don't run out", "What you spend comes back. The game saves the count you have.", "Items"},
    [CHEAT_ARROWS] = {"Arrows don't run out", "Each kind of arrow keeps its count when you shoot.", "Items"},
    [CHEAT_DURABILITY] = {"Unbreakable gear", "The weapon, bow and shield you have equipped don't wear out.", "Items"},
    [CHEAT_FREEZE_TIME] = {"Freeze time", "The time of day stops. Sleeping still changes it.", "World"},
    [CHEAT_CLEAR_WEATHER] = {"Clear weather", "No rain, snow or storms in Hyrule's open field.", "World"},
};
static const uint16_t cheat_versions[CHEAT_COUNT][2] = {  // (the game versions each cheat's addresses are known for)
    [CHEAT_INF_HEALTH] = {190},  [CHEAT_ONE_HIT] = {190},     [CHEAT_RUPEES] = {190},        [CHEAT_ARROWS] = {190},
    [CHEAT_DURABILITY] = {190},  [CHEAT_FREEZE_TIME] = {190}, [CHEAT_CLEAR_WEATHER] = {190},
};
static const char *const cheat_log_name[CHEAT_COUNT] = {
    "infinite health", "one-hit KO", "rupees", "arrows", "durability", "freeze time", "clear weather",
};

static _Atomic bool cheat_flags[CHEAT_COUNT];
static struct { uint64_t pa; int32_t keep; } cheat_hp;
typedef struct { uint64_t a, unit; uint32_t id; int32_t last; } CheatFoe;
static CheatFoe cheat_foe[CHEAT_FOES];
static int cheat_nfoes;
static CheatFoe cheat_gear[CHEAT_GEAR];  // (last: the most durability seen)
static int cheat_ngear;
static struct { uint64_t item; int32_t keep; } cheat_arrow[CHEAT_ARROW_STACKS];
static int32_t cheat_rupees = -1;
static float cheat_time = -1;
static uint64_t cheat_scan_ns;
static unsigned cheat_logs[CHEAT_COUNT];

const RtCheatInfo *rt_cheat_info(int which) { return which >= 0 && which < CHEAT_COUNT ? &cheat_info[which] : 0; }
bool rt_cheat_available(int which) {
    if (which < 0 || which >= CHEAT_COUNT) return false;
    int v = rt_game_version();
    for (int i = 0; i < 2; i++)
        if (cheat_versions[which][i] && cheat_versions[which][i] == v) return true;
    return false;
}
bool rt_cheats_available(void) {
    for (int i = 0; i < CHEAT_COUNT; i++)
        if (rt_cheat_available(i)) return true;
    return false;
}
bool rt_cheat_on(int which) { return which >= 0 && which < CHEAT_COUNT && atomic_load(&cheat_flags[which]); }
void rt_cheat_set(int which, bool on) {
    if (which < 0 || which >= CHEAT_COUNT || (on && !rt_cheat_available(which)) ||
        atomic_exchange(&cheat_flags[which], on) == on)
        return;
    LOG("[cheats] %s %s\n", cheat_log_name[which], on ? "on" : "off");
}
static bool cheats_any(void) {
    for (int i = 0; i < CHEAT_COUNT; i++)
        if (atomic_load(&cheat_flags[i])) return true;
    return false;
}
static bool cheat_log_ok(int which) { return cheat_logs[which]++ < CHEAT_LOGS; }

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

// ---- equipped gear: the pouch's equipped weapon / bow / shield names, then their actors near Link
static char cheat_equipped[CHEAT_GEAR][64];
static float cheat_me[3];
static void cheat_equipped_read(void) {
    for (int i = 0; i < CHEAT_GEAR; i++) cheat_equipped[i][0] = 0;
    uint64_t mgr = LD64(G(A_POUCH_MGR));
    if (!in_window(mgr)) return;
    uint64_t head = mgr + 0x68, node = LD64(head + 8);
    for (int step = 0; step < 1000 && in_window(node) && node != head; step++, node = LD64(node + 8)) {
        uint64_t item = node - 8, np = LD64(item + 0x30);
        int32_t type = (int32_t)LD32(item + 0x18);
        int slot = type == 0 ? 0 : type == 1 ? 1 : type == 3 ? 2 : -1;
        if (slot < 0 || !LD8(item + 0x24) || !in_window(np)) continue;
        snprintf(cheat_equipped[slot], sizeof cheat_equipped[slot], "%.63s", (const char *)(uintptr_t)np);
    }
}
static int cheat_gear_want(const char *name) {
    if (strncmp(name, "Weapon_", 7)) return -1;
    for (int i = 0; i < CHEAT_GEAR; i++)
        if (cheat_equipped[i][0] && !strcmp(name, cheat_equipped[i])) return i;
    return -1;
}
static void cheat_gear_seen(uint64_t a, const char *name) {
    int k = cheat_gear_want(name);
    if (k < 0) return;
    const float *p = (const float *)(uintptr_t)(a + ACTOR_MTX);
    float dx = p[3] - cheat_me[0], dy = p[7] - cheat_me[1], dz = p[11] - cheat_me[2];
    if (dx * dx + dy * dy + dz * dz > CHEAT_GEAR_NEAR_M * CHEAT_GEAR_NEAR_M) return;
    int32_t life = (int32_t)LD32(a + CHEAT_WEAPON_LIFE);
    if (life <= 0 || life > 100000) return;
    for (int i = 0; i < cheat_ngear; i++)
        if (cheat_gear[i].a == a) return;
    if (cheat_ngear < CHEAT_GEAR) cheat_gear[cheat_ngear++] = (CheatFoe){a, LD64(a + PROC_UNIT), LD32(a + PROC_ID), life};
}
static void cheat_gear_frame(void) {
    for (int i = 0; i < cheat_ngear; i++) {
        CheatFoe *g = &cheat_gear[i];
        if (!cheat_foe_alive(g->a, g->unit, g->id)) continue;
        int32_t life = (int32_t)LD32(g->a + CHEAT_WEAPON_LIFE);
        if (life > g->last) g->last = life;
        else if (life >= 0 && life < g->last) {
            ST32(g->a + CHEAT_WEAPON_LIFE, (uint32_t)g->last);
            if (cheat_log_ok(CHEAT_DURABILITY))
                LOG("[cheats] durability: %.40s %d -> %d\n", (const char *)(uintptr_t)(g->a + 0x1c), life, g->last);
        }
    }
}

// ---- arrows: each type-2 pouch item keeps its highest count
static void cheat_arrows_frame(void) {
    uint64_t mgr = LD64(G(A_POUCH_MGR));
    if (!in_window(mgr)) return;
    uint64_t head = mgr + 0x68, node = LD64(head + 8);
    bool seen[CHEAT_ARROW_STACKS] = {0};
    for (int step = 0; step < 1000 && in_window(node) && node != head; step++, node = LD64(node + 8)) {
        uint64_t item = node - 8;
        if ((int32_t)LD32(item + 0x18) != 2) continue;
        int32_t n = (int32_t)LD32(item + 0x20);
        int k = 0, free_k = -1;
        while (k < CHEAT_ARROW_STACKS && cheat_arrow[k].item != item) {
            if (!cheat_arrow[k].item && free_k < 0) free_k = k;
            k++;
        }
        if (k == CHEAT_ARROW_STACKS) {
            if (free_k < 0) continue;
            k = free_k, cheat_arrow[k].item = item, cheat_arrow[k].keep = n;
        }
        seen[k] = true;
        if (n > cheat_arrow[k].keep) cheat_arrow[k].keep = n;
        else if (n >= 0 && n < cheat_arrow[k].keep) {
            ST32(item + 0x20, (uint32_t)cheat_arrow[k].keep);
            if (cheat_log_ok(CHEAT_ARROWS)) {
                uint64_t np = LD64(item + 0x30);
                LOG("[cheats] arrows: %.40s %d -> %d\n", in_window(np) ? (const char *)(uintptr_t)np : "?", n,
                    cheat_arrow[k].keep);
            }
        }
    }
    for (int k = 0; k < CHEAT_ARROW_STACKS; k++)  // (a stack gone from the pouch: its slot may come back as another item)
        if (!seen[k]) cheat_arrow[k].item = 0;
}

static void cheat_rupees_frame(Cpu *c) {
    int32_t r;
    if (!gdt_get_s32("CurrentRupee", &r) || r < 0) return;
    if (cheat_rupees < 0 || r > cheat_rupees) {
        cheat_rupees = r;
    } else if (r < cheat_rupees && gdt_set_s32(c, "CurrentRupee", cheat_rupees) && cheat_log_ok(CHEAT_RUPEES)) {
        LOG("[cheats] rupees: %d -> %d\n", r, cheat_rupees);
    }
}

static void cheat_time_frame(void) {
    uint64_t tm = time_mgr(world_mgr());
    if (!tm) return;
    volatile float *t = (volatile float *)(uintptr_t)(tm + TM_TIME);
    float now = *t;
    if (now < 0 || now > 360) return;
    float d = fabsf(now - cheat_time);
    if (d > 180) d = 360 - d;  // (around midnight)
    if (cheat_time < 0 || d > CHEAT_HOUR) {
        if (cheat_time >= 0 && cheat_log_ok(CHEAT_FREEZE_TIME))
            LOG("[cheats] freeze time: held at %.2f h (was %.2f h)\n", now / CHEAT_HOUR, cheat_time / CHEAT_HOUR);
        cheat_time = now;
    } else if (now != cheat_time) {
        *t = cheat_time;
    }
}

static void cheat_weather_frame(void) {
    uint64_t wm = world_mgr();
    if (!wm || LD8(wm + WORLD_WEATHER_DEMO) || !in_overworld()) return;
    *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_TYPE) = 0;
    *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_BLEND) = 0;
    *(volatile uint32_t *)(uintptr_t)(wm + WORLD_WEATHER_TIMER) = 4;
}

static void cheats_not_in_world(void) {
    cheat_hp.pa = 0, cheat_hp.keep = 0;
    cheat_nfoes = 0, cheat_ngear = 0, cheat_scan_ns = 0;
    memset(cheat_arrow, 0, sizeof cheat_arrow);
    cheat_rupees = -1, cheat_time = -1;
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
    if (rt_cheat_on(CHEAT_RUPEES)) cheat_rupees_frame(c);
    else cheat_rupees = -1;
    if (rt_cheat_on(CHEAT_ARROWS)) cheat_arrows_frame();
    else memset(cheat_arrow, 0, sizeof cheat_arrow);
    if (rt_cheat_on(CHEAT_FREEZE_TIME)) cheat_time_frame();
    else cheat_time = -1;
    if (rt_cheat_on(CHEAT_CLEAR_WEATHER)) cheat_weather_frame();

    bool foes = rt_cheat_on(CHEAT_ONE_HIT), gear = rt_cheat_on(CHEAT_DURABILITY);
    if (!foes) cheat_nfoes = 0;
    if (!gear) cheat_ngear = 0;
    if (!foes && !gear) return;
    uint64_t now = plat_now_ns();
    if (now >= cheat_scan_ns) {
        cheat_scan_ns = now + CHEAT_SCAN_NS;
        int n = 0;  // (the gone ones out first)
        for (int i = 0; i < cheat_nfoes; i++)
            if (cheat_foe_alive(cheat_foe[i].a, cheat_foe[i].unit, cheat_foe[i].id)) cheat_foe[n++] = cheat_foe[i];
        cheat_nfoes = n;
        if (foes) walk_actors(c, pa, cheat_foe_want, cheat_foe_seen);
        if (gear) {
            cheat_equipped_read();
            memcpy(cheat_me, (const void *)(uintptr_t)(pinfo + PINFO_POS), sizeof cheat_me);
            n = 0;  // (kept: still alive and still equipped)
            for (int i = 0; i < cheat_ngear; i++) {
                CheatFoe *g = &cheat_gear[i];
                char name[64];
                if (!cheat_foe_alive(g->a, g->unit, g->id)) continue;
                memcpy(name, (const void *)(uintptr_t)(g->a + 0x1c), 63), name[63] = 0;
                if (cheat_gear_want(name) >= 0) cheat_gear[n++] = *g;
            }
            cheat_ngear = n;
            walk_actors(c, pa, cheat_gear_want, cheat_gear_seen);
        }
    }
    if (gear) cheat_gear_frame();
    for (int i = 0; foes && i < cheat_nfoes; i++) {
        if (!cheat_foe_alive(cheat_foe[i].a, cheat_foe[i].unit, cheat_foe[i].id)) continue;
        int32_t life = (int32_t)LD32(cheat_foe[i].a + CHEAT_LIFE);
        if (life > 0 && life < cheat_foe[i].last) {
            ST32(cheat_foe[i].a + CHEAT_LIFE, 0);
            if (cheat_log_ok(CHEAT_ONE_HIT))
                LOG("[cheats] one-hit KO: an enemy at %d life (was %d) down to 0\n", life, cheat_foe[i].last);
            life = 0;
        }
        cheat_foe[i].last = life;
    }
}
