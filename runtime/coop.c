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
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cheatvm.h"
#include "coop_net.h"
#include "cpu.h"
#include "hle.h"
#include "rt.h"
#include "settings.h"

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
#define ACTOR_SCALE 0x418  // (three floats)
#define PINFO_POS 0x88
#define PINFO_PLAYER 0x60
// P2: the other player's Link (Dm_CoopLinkE, runtime/coop_overlay.c builds it from the player's files at boot).
// Animation: 0x700149f250(AS controller = actor+0x560, SafeString *name, slot, layer, 1) with s0 = s1 = -1 plays an
// AS of the actor's list by name (what the AI's play helper does). Link's model hides material groups until the
// player code shows them: 0x700126ba4c(*(0x7001d66c98), model = *(actor+0x4e0), 0, 1) shows them all.
#define A_PLAY_AS 0x700149f250ull
#define A_STOP_AS 0x700149f1f0ull  // (as, slot, layer, 1): stops a layer (upstream stop_anim_l)
#define A_AS_SYNC_LAYER 0x70014a21dcull  // (asDst, asSrc, slotDst, slotSrc, layerDst, layerSrc): phase copied (phase_lock)
#define A_MATERIAL_GROUPS 0x700126ba4cull
#define A_MATERIAL_GROUPS_ARG 0x7001d66c98ull
#define ACTOR_AS 0x560
#define ACTOR_MODEL 0x4e0
#define AVATAR_ACTOR "Dm_CoopLinkE"
// Armor: the player's equipment component (player actor + 0x2500), slots +0x10/+0x20/+0x30 = head / upper / lower;
// 0x700056d8d8(slot, out[0x20]) resolves a slot to the equipped item (out+8), whose actor name is at +0x1c. Each
// piece the other player wears is a puppet of its own (Dm_CoopA_<armor>, coop_overlay.c), playing the same AS as the
// avatar at the avatar's place; the avatar's body parts a piece covers are hidden the way the player's equipment code
// does (A_MATERIAL_GROUPS with the piece's model, visible 0).
#define A_EQUIP_GET 0x700056d8d8ull
#define PLAYER_EQUIP 0x2500
#define HAIR_ARMOR "Armor_Default_Head"
// Gear (melee weapon, shield, bow, paraglider, Slate): the sender finds the actors of those names sitting on one of
// its Link's bones (twice a second, walking the process ring: every process has a pooled unit at +0x68 in one ring,
// node at unit+0x10, the unit's id at +0x40 and live process at +0x48; an actor is what the game's own type test
// says, proc->vtable[0x10](proc, 0x700056b6d0())) and sends each with its bone and its matrix relative to it; the
// other phone puts a puppet of that item (Dm_CoopW_<Sword_044>, Dm_CoopGlider...) on the same bone of the other Link.
// Bone world matrices: 0x700152f0d4(actor, Matrix34f *out, SafeString *bone) (the game's weapon code, "Weapon_R").
#define A_BONE_MTX 0x700152f0d4ull
#define A_ACTOR_TYPE 0x700056b6d0ull
#define PROC_ID 0x60
#define PROC_UNIT 0x68
#define PROC_STATE 100
#define UNIT_NODE 0x10
#define UNIT_ID 0x40
#define UNIT_ACTOR 0x48  // (no head armor: Link's hair is this "armor", not part of his body model)

// The first instructions of the functions, as in 1.9.0: nothing is called when the code differs
static const struct { uint64_t addr; uint32_t word; } expect[] = {
    {A_CREATE_NOW, 0xa9be7bfd},    // stp x29, x30, [sp, #-0x20]!
    {A_PARAMS_INIT, 0x52801882},   // mov w2, #0xc4
    {A_PARAMS_ADD, 0x79c00408},    // ldrsh w8, [x0, #2]
    {A_DELETE_ACTOR, 0xa9bb7bfd},  // stp x29, x30, [sp, #-0x50]!
    {A_PLAY_AS, 0xf9406c08},       // ldr x8, [x0, #0xd8]
    {A_STOP_AS, 0xb940b808},       // ldr w8, [x0, #0xb8]
    {A_AS_SYNC_LAYER, 0xb940b808}, // ldr w8, [x0, #0xb8]
    {A_MATERIAL_GROUPS, 0xb9403828},  // ldr w8, [x1, #0x38]
    {A_EQUIP_GET, 0xa9bd7bfd},     // stp x29, x30, [sp, #-0x30]!
    {A_ACTOR_TYPE, 0xa9bf7bfd},    // stp x29, x30, [sp, #-0x10]!
    // the other players on the map (coop_map.inc)
    {0x7000d8aaa0ull, 0xa9bd7bfd},  // map icon place: stp x29, x30, [sp, #-0x30]!
    {0x7000d7b8e4ull, 0xb9403c08},  // map icon dirty: ldr w8, [x0, #0x3c]
    {0x7000d7b7a4ull, 0xb9403c08},  // map icon delete: ldr w8, [x0, #0x3c]
    {0x7000d8ad10ull, 0xb9861009},  // map icon refresh free: ldrsw x9, [x0, #0x610]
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
// A creation blocks the game while its files load: a whole figure at once was 280 ms (S23, 2026-11-30). The figures and
// their puppets are made while this frame's creations took less than 4 ms (spawn_turn), the rest in the next frames.
static uint64_t spawn_spent_ns;
// (SavageWind-Coop, MIT: SPAWNGAP / SPAWNBACKOFF) Our puppets (Dm_Coop*) are made at most one per SPAWN_GAP_NS (several in a
// few frames once gave a null heap block in the game's AS setup), and a creation the game refuses (its memory is short)
// holds them for 5 s, doubled on each refusal in a row up to 60 s; one that works resets it. Both through spawn_turn (a
// creation put off there costs no retry wait; those made without asking it - bombs, ice - are never put off). SAVAGEWIND_COOP_SPAWNGAP=0 / SAVAGEWIND_COOP_SPAWNBACKOFF=0: off.
#define SPAWN_GAP_NS 150000000ull
#define SPAWN_FAIL_HOLD_NS 5000000000ull
#define SPAWN_FAIL_HOLD_MAX_NS 60000000000ull
static uint64_t spawn_gap_last, spawn_fail_until_ns, spawn_fail_hold_ns;
static bool spawn_sw_on(const char *env) {
    const char *e = getenv(env);
    return !(e && !strcmp(e, "0"));
}
static bool spawn_put_off(void) {
    static int gap = -1, back = -1;
    if (gap < 0) gap = spawn_sw_on("SAVAGEWIND_COOP_SPAWNGAP"), back = spawn_sw_on("SAVAGEWIND_COOP_SPAWNBACKOFF");
    uint64_t now = plat_now_ns();
    if (back && spawn_fail_until_ns && now < spawn_fail_until_ns) return true;
    return gap && spawn_gap_last && now - spawn_gap_last < SPAWN_GAP_NS;
}
static bool spawn_turn(void) { return spawn_spent_ns < 4000000 && !spawn_put_off(); }
static void spawn_result(const char *name, uint64_t actor) {
    static int back = -1;
    if (back < 0) back = spawn_sw_on("SAVAGEWIND_COOP_SPAWNBACKOFF");
    if (!strncmp(name, "Dm_Coop", 7)) spawn_gap_last = plat_now_ns();
    if (strncmp(name, "Dm_Coop", 7)) return;  // (another kind may be refused for its own reasons)
    if (actor) { spawn_fail_hold_ns = spawn_fail_until_ns = 0; return; }
    if (!back || plat_now_ns() < spawn_fail_until_ns) return;  // (a caller that does not ask: it must not renew the hold)
    spawn_fail_hold_ns = spawn_fail_hold_ns ? spawn_fail_hold_ns * 2 : SPAWN_FAIL_HOLD_NS;
    if (spawn_fail_hold_ns > SPAWN_FAIL_HOLD_MAX_NS) spawn_fail_hold_ns = SPAWN_FAIL_HOLD_MAX_NS;
    spawn_fail_until_ns = plat_now_ns() + spawn_fail_hold_ns;
    LOG("[coop] spawn: the game refused %s: nothing is created for %llu s\n", name, (unsigned long long)(spawn_fail_hold_ns / 1000000000ull));
}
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
    uint64_t t0 = plat_now_ns();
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
    uint64_t actor = c->x[0], took = plat_now_ns() - t0;
    *c = saved;
    spawn_spent_ns += took;
    LOG("[coop] create %s at %.1f %.1f %.1f -> actor %llx (%.1f ms)\n", name, pos[0], pos[1], pos[2],
        (unsigned long long)actor, took / 1e6);
    if (!in_window(actor)) actor = 0;
    spawn_result(name, actor);
    return actor;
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

// ---- P2: the AS (animation) each slot / layer plays, sent by name index; the figure plays the same by name.
// The index table is the player's AS list names sorted (coop/overlay/coop_astree.txt: both phones build it the same
// way from the same game version's files); 0 = none.
#define OVERLAY_DIR "coop/overlay"
static char *as_data, *str_data, *armor_data, *gear_data;
static const char *armor_names[1024], *gear_names[1024];
static int armor_count, gear_count;
static const char *as_names[COOP_AS_NAME_COUNT], *as_strings[COOP_AS_STRING_COUNT];
static int as_count, str_count;

// Co-op wanted at this boot of the game: the environment (launchers, tests) or the menu's "Enable co-op"
// (settings coop_enabled, ui/coop_menu.mm). Taken once per boot and kept: the overlay (fs.c) is built from it at boot,
// and the menu offers the restart while the setting and this differ.
static int coop_wanted_latch = -1;
bool rt_coop_wanted(void) {
    if (coop_wanted_latch < 0) {
        const char *port = getenv("SAVAGEWIND_COOP_PORT"), *peer = getenv("SAVAGEWIND_COOP_PEER");
        const char *ov = getenv("LARECOMP_COOP_OVERLAY");
        extern void settings_load(void);
        settings_load();  // (once; fs.c may ask before main.c loads them)
        bool env = (port && *port) || (peer && *peer);
        coop_wanted_latch = (env || g_settings.coop_enabled) && !(ov && !strcmp(ov, "0"));
    }
    return coop_wanted_latch;
}
RT_ON_RESET(coop_wanted_reset) { coop_wanted_latch = -1; }  // (a reboot takes the setting again)

// A table file: line 1 its format's name, then one entry per line (the first is "", index 0)
static int table_load(const char *path, char **data, const char **out, int cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    *data = malloc(64 << 10);
    size_t n = *data ? fread(*data, 1, (64 << 10) - 1, f) : 0;
    fclose(f);
    if (!n) return 0;
    (*data)[n] = 0;
    char *p = strchr(*data, '\n');
    if (!p) return 0;
    p++;
    int count = 0;
    while (*p && count < cap) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        out[count++] = p;
        if (!nl) break;
        p = nl + 1;
    }
    return count;
}

static bool astree_names_load(void) {
    static int tried;
    if (tried++) return as_count > 1;
    if (!rt_coop_wanted()) return false;
    as_count = table_load(OVERLAY_DIR "/coop_astree.txt", &as_data, as_names, COOP_AS_NAME_COUNT);
    str_count = table_load(OVERLAY_DIR "/coop_astrings.txt", &str_data, as_strings, COOP_AS_STRING_COUNT);
    if (str_count < 1) as_strings[0] = "", str_count = 1;
    armor_count = table_load(OVERLAY_DIR "/coop_armor.txt", &armor_data, armor_names, 1024);
    gear_count = table_load(OVERLAY_DIR "/coop_gear.txt", &gear_data, gear_names, 1024);
    LOG("[coop] AS tables: %d names, %d strings\n", as_count - 1, str_count - 1);
    return as_count > 1;
}

static int str_index(const char *n) {  // (sorted from 1; a value no case names is sent as "": same choice both sides)
    if (!n[0]) return 0;
    int lo = 1, hi = str_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, r = strcmp(n, as_strings[mid]);
        if (!r) return mid;
        if (r < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return 0;
}

// ---- the AS inputs every selector / blender of an AS tree reads (upstream's runtime/coop/astree.inc): one table in
// the AS controller (actor+0x560): +0xe0 u32 slot count, +0xe8 -> 8-byte slots, +0xf0 u8 map[67] kind -> slot
// (negative: not registered). Kinds < 30 a float inline (21 GroundNormal: a pointer to a vec3); 44..62 and 64 a
// pointer to a string object (+8 char *, +0x10 int capacity); 66 Bool a pointer to a u64 bit set; 42 Charge,
// 43 Combo an int inline. Speed comes from the actor's velocity (actor+0x400).
#define ASIN_KINDS 67
#define ASIN_MAP 0xf0
#define ACTOR_VEL 0x400
static const uint8_t asin_float_kinds[COOP_ASIN_FLOATS] = {0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 15, 16, 17, 23, 24, 25, 26, 28};
static const uint8_t asin_str_kinds[COOP_ASIN_STRS] = {44, 45, 47, 48, 49, 54, 57, 58, 59, 60, 61};

static uint64_t asin_holder(uint64_t actor) {
    uint64_t h = in_window(actor) ? LD64(actor + ACTOR_AS) : 0;
    return in_window(h) && in_window(LD64(h + 0xe8)) ? h : 0;
}
static uint64_t asin_slot(uint64_t h, int kind) {
    if (!h || kind < 0 || kind >= ASIN_KINDS) return 0;
    int8_t m = (int8_t)LD8(h + ASIN_MAP + (uint64_t)kind);
    if (m < 0) return 0;
    uint32_t n = LD32(h + 0xe0);
    return LD64(h + 0xe8) + (uint64_t)((uint32_t)m < n ? (uint32_t)m : 0) * 8;
}
static const char *asin_str(uint64_t slot) {
    uint64_t o = slot ? LD64(slot) : 0, p = in_window(o) ? LD64(o + 8) : 0;
    return in_window(p) ? (const char *)(uintptr_t)p : "";
}
static void asin_set_str(uint64_t slot, const char *str) {
    uint64_t o = slot ? LD64(slot) : 0, p = in_window(o) ? LD64(o + 8) : 0;
    int cap = in_window(o) ? (int)LD32(o + 0x10) : 0;
    if (!in_window(p) || cap <= 0) return;
    int n = (int)strlen(str);
    if (n > cap - 1) n = cap - 1;
    if (strncmp((const char *)(uintptr_t)p, str, (size_t)n + 1)) {
        memcpy((void *)(uintptr_t)p, str, (size_t)n);
        ST8(p + (uint64_t)n, 0);
    }
}

static void asin_read(uint64_t pa, CoopAsTree *t) {  // (sender: our player's inputs)
    t->normal[1] = 1;
    uint64_t h = asin_holder(pa);
    if (!h) return;
    for (int i = 0; i < COOP_ASIN_FLOATS; i++) {
        uint64_t sl = asin_slot(h, asin_float_kinds[i]);
        float f = 0;
        if (sl) memcpy(&f, (void *)(uintptr_t)sl, 4);
        t->f[i] = isfinite(f) && fabsf(f) <= 100000 ? f : 0;
    }
    uint64_t sl = asin_slot(h, 21), v = sl ? LD64(sl) : 0;
    if (in_window(v)) {
        float n[3];
        memcpy(n, (void *)(uintptr_t)v, 12);
        if (isfinite(n[0]) && isfinite(n[1]) && isfinite(n[2]) && fabsf(n[0]) <= 2 && fabsf(n[1]) <= 2 && fabsf(n[2]) <= 2)
            memcpy(t->normal, n, 12);
    }
    sl = asin_slot(h, 66), v = sl ? LD64(sl) : 0;
    if (in_window(v)) t->bools = LD64(v);
    int ci = (sl = asin_slot(h, 42)) ? (int)LD32(sl) : 0, co = (sl = asin_slot(h, 43)) ? (int)LD32(sl) : 0;
    t->charge = (int16_t)(ci < -1000 ? -1000 : ci > 1000 ? 1000 : ci);
    t->combo = (int16_t)(co < -1000 ? -1000 : co > 1000 ? 1000 : co);
    for (int i = 0; i < COOP_ASIN_STRS; i++) t->str[i] = (uint8_t)str_index(asin_str(asin_slot(h, asin_str_kinds[i])));
    float vel[3];
    memcpy(vel, (void *)(uintptr_t)(pa + ACTOR_VEL), 12);
    for (int i = 0; i < 3; i++) t->vel[i] = isfinite(vel[i]) && fabsf(vel[i]) <= 20 ? vel[i] : 0;
}

static void asin_write(uint64_t actor, const CoopAsTree *t) {  // (receiver: the other player's, on its Link)
    uint64_t h = asin_holder(actor);
    if (!h) return;
    for (int i = 0; i < COOP_ASIN_FLOATS; i++) {
        uint64_t sl = asin_slot(h, asin_float_kinds[i]);
        if (sl) memcpy((void *)(uintptr_t)sl, &t->f[i], 4);
    }
    uint64_t sl = asin_slot(h, 21), v = sl ? LD64(sl) : 0;
    if (in_window(v)) memcpy((void *)(uintptr_t)v, t->normal, 12);
    sl = asin_slot(h, 66), v = sl ? LD64(sl) : 0;
    if (in_window(v)) ST64(v, t->bools);
    if ((sl = asin_slot(h, 42))) ST32(sl, (uint32_t)(int32_t)t->charge);
    if ((sl = asin_slot(h, 43))) ST32(sl, (uint32_t)(int32_t)t->combo);
    for (int i = 0; i < COOP_ASIN_STRS; i++)
        if ((sl = asin_slot(h, asin_str_kinds[i])) && t->str[i] < str_count) asin_set_str(sl, as_strings[t->str[i]]);
    memcpy((void *)(uintptr_t)(actor + ACTOR_VEL), t->vel, 12);
}

static int as_index(const char *n) {  // (sorted from 1: a binary search)
    if (!n[0]) return 0;
    int lo = 1, hi = as_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, r = strcmp(n, as_names[mid]);
        if (!r) return mid;
        if (r < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return 0;
}

// A slot's layer record in the AS controller (actor+0x560): slot count at +0xb8, slots of 0x50 bytes at *(+0xc0), a
// slot's layer count at +0x20 and its layers (0x98 bytes each) at *(+0x28); a layer's AS name at *(*(rec)+0x10) while
// *(rec+0x18) (the playing instance) is set (upstream's runtime/coop/astree.inc)
static uint64_t as_layer_rec(uint64_t actor, int s, int l) {
    uint64_t as = in_window(actor) ? LD64(actor + ACTOR_AS) : 0;
    if (!in_window(as) || s >= (int)LD32(as + 0xb8)) return 0;
    uint64_t sl = LD64(as + 0xc0);
    if (!in_window(sl)) return 0;
    sl += (uint64_t)s * 0x50;
    if (l >= (int)LD32(sl + 0x20)) return 0;
    uint64_t arr = LD64(sl + 0x28);
    return in_window(arr) ? arr + (uint64_t)l * 0x98 : 0;
}
static const char *as_layer_name(uint64_t rec) {
    if (!rec || !LD64(rec + 0x18)) return "";
    uint64_t r = LD64(rec), n = in_window(r) ? LD64(r + 0x10) : 0;
    return in_window(n) ? (const char *)(uintptr_t)n : "";
}

#define AS_N (COOP_AS_SLOTS * COOP_AS_LAYERS)
static uint64_t as_inst_last[AS_N];
static uint16_t as_idx_last[AS_N];
static uint8_t as_seq[AS_N];

// (coop_avatar.inc, coop_drops.inc, coop_story.inc)
static void avx_publish(Cpu *c, uint64_t pa, CoopState *s);
static void avx_tree_publish(uint64_t pa, CoopAsTree *t);
static bool avx_eat_frame(Cpu *c, int f, const CoopAsTree *t);
static void avx_frame(Cpu *c, int f, uint64_t pinfo);
static void avx_drop(Cpu *c, int f, uint64_t pinfo);
static bool drops_owns_gain(const char *name, uint64_t now);
static void drops_event(Cpu *c, uint16_t type, const uint8_t *data, int len);
static void eweapon_event(uint16_t type, const uint8_t *data, int len);  // (coop_eweapon.inc)
static void eweapon_frame(Cpu *c);
static void eweapon_reset(void);
static void story_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void fauna_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void trees_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void cfire_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void gusts_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void fauna_frame(Cpu *c, uint64_t pinfo, const float me[3]);
static int npc_frame(Cpu *c, uint64_t pinfo, const float me[3], CoopEnemyDamage *out, int max);
static void npc_publish(void);
static bool revive_holding(void);
static bool story_calm_hide(int f, const float pos[3]);
static bool beast_on(void);
static void beast_event(uint16_t type, const uint8_t *data, int len);
static void gyro_ev(const uint8_t *data, int len, int origin);
static void lightning_event(Cpu *c, uint16_t type, const uint8_t *data, int len);
static void dish_event(uint16_t type, const uint8_t *data, int len, int origin);
static bool castle_whole(const float a[3], const float b[3]);
static float castle_enemy_radius(const char *name, float def);
static bool castle_flag_private(const char *actor);
static bool castle_item_own(const char *item);
static void castle_named(void);
static void memories_named(void);
static int castle_story_class(const char *flow, const char *entry);
static float castle_story_range(const char *flow, const char *entry, float def);
static void castle_missed(const char *flow, const char *entry, const char *why);
static uint64_t memories_actor(Cpu *c, const char *flow, const char *entry, uint64_t def);
static bool weather_hold_blocks(void);
static void weather_hold_not_in_world(void);
static bool at_restarted(Cpu *c, int i, uint64_t rec, uint64_t inst, bool same);  // (coop_astree.inc)
static void at_settle(CoopAsTree *t);
static void at_horse_aim_read(Cpu *c, uint64_t pa, CoopAsTree *t);
static void at_slate_gear(CoopState *s);
static bool at_pausing(void);
static void astree_send(Cpu *c, uint64_t pinfo) {
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa) || !astree_names_load()) return;
    CoopAsTree t;
    memset(&t, 0, sizeof t);
    if (!getenv("LARECOMP_COOP_NO_ASIN")) asin_read(pa, &t);
    for (int i = 0; i < AS_N; i++) {
        uint64_t rec = as_layer_rec(pa, i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
        uint64_t inst = rec ? LD64(rec + 0x18) : 0;
        uint16_t idx = (uint16_t)as_index(as_layer_name(rec));
        bool same = idx && idx == as_idx_last[i];
        if (at_restarted(c, i, rec, inst, same) || (same && inst && as_inst_last[i] && inst != as_inst_last[i])) as_seq[i]++;  // (again)
        as_idx_last[i] = idx, as_inst_last[i] = inst;
        t.as[i] = idx, t.seq[i] = as_seq[i];
    }
    at_horse_aim_read(c, pa, &t);
    if (at_pausing()) at_settle(&t);
    avx_tree_publish(pa, &t);
    coop_net_set_astree(&t);
}

static uint64_t anim_mem;  // guest SafeString + name for A_PLAY_AS (the game copies the name)
static bool play_as(Cpu *c, uint64_t actor, const char *name, int slot, int layer) {  // (the game's result)
    uint64_t as = LD64(actor + ACTOR_AS);
    size_t n = strlen(name);
    if (!in_window(as) || n >= 0xc0) return false;
    if (!anim_mem) anim_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    if (!anim_mem) return false;
    memcpy((void *)(uintptr_t)(anim_mem + 0x40), name, n + 1);
    ST64(anim_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(anim_mem + 8, anim_mem + 0x40);
    Cpu saved = *c;
    float m1 = -1.0f;
    memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
    memcpy(&c->v[0], &m1, 4), memcpy(&c->v[1], &m1, 4);
    c->x[0] = as, c->x[1] = anim_mem, c->x[2] = (uint64_t)slot, c->x[3] = (uint64_t)layer, c->x[4] = 1;
    guest_call(c, G(A_PLAY_AS));
    bool ok = c->x[0] & 1;
    *c = saved;
    return ok;
}

static void show_body(Cpu *c, uint64_t actor) {  // (every hideable material group of Link's model visible)
    uint64_t model = LD64(actor + ACTOR_MODEL);
    if (!in_window(model)) return;
    Cpu saved = *c;
    c->x[0] = LD64(G(A_MATERIAL_GROUPS_ARG)), c->x[1] = model, c->x[2] = 0, c->x[3] = 1;
    guest_call(c, G(A_MATERIAL_GROUPS));
    *c = saved;
}

// ---- armor
static uint64_t equip_out;  // guest memory for A_EQUIP_GET's result
static char my_armor[COOP_ARMOR_SLOTS][32];
static void armor_read(Cpu *c, uint64_t pa) {  // (sender, every half second)
    uint64_t equip = LD64(pa + PLAYER_EQUIP);
    if (!equip_out) equip_out = (uint64_t)(uintptr_t)hle_alloc(0x20);
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        char nm[32] = "";
        if (in_window(equip) && equip_out) {
            memset((void *)(uintptr_t)equip_out, 0, 0x20);
            Cpu saved = *c;
            c->x[0] = equip + 0x10 + (uint64_t)i * 0x10, c->x[1] = equip_out;
            guest_call(c, G(A_EQUIP_GET));
            *c = saved;
            uint64_t it = LD64(equip_out + 8);
            const char *in = in_window(it) ? (const char *)(uintptr_t)(it + 0x1c) : "";
            if (!strncmp(in, "Armor_", 6) && strncmp(in, "Armor_Default", 13)) snprintf(nm, sizeof nm, "%.31s", in);
        }
        if (strcmp(nm, my_armor[i])) {
            LOG("[coop] our armor %d: %s -> %s\n", i, my_armor[i][0] ? my_armor[i] : "-", nm[0] ? nm : "-");
            memcpy(my_armor[i], nm, sizeof nm);
        }
    }
}

static bool in_table(const char *const *t, int n, const char *name) {  // (sorted, no empty entry first)
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, r = strcmp(name, t[mid]);
        if (!r) return true;
        if (r < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return false;
}

// The puppet for an armor name ("" when the overlay has none)
static void armor_puppet(const char *armor, char out[48]) {
    out[0] = 0;
    if (!armor[0]) return;
    char p[48];
    snprintf(p, sizeof p, "Dm_CoopA_%.31s", armor);
    if (in_table(armor_names, armor_count, p)) memcpy(out, p, sizeof p);
}

// ---- gear
static const char *const bone_names[COOP_BONE_COUNT] = {"", "Weapon_R", "Weapon_L", "Pod_A", "Pod_B", "Spine_2",
                                                         "Skl_Root", "Arm_2_R"};
static uint64_t net_frames;  // (game frames since co-op started; net_frame counts them)
static uint64_t bone_mem;  // guest SafeString at +0, its text at +0x40, the matrix out at +0x80
static bool bone_matrix(Cpu *c, uint64_t actor, const char *bone, float out[12]) {
    if (!bone_mem) bone_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    if (!bone_mem || !in_window(actor) || !in_window(LD64(actor + ACTOR_MODEL)) || strlen(bone) >= 0x30) return false;
    memcpy((void *)(uintptr_t)(bone_mem + 0x40), bone, strlen(bone) + 1);
    ST64(bone_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(bone_mem + 8, bone_mem + 0x40);
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = bone_mem + 0x80, c->x[2] = bone_mem;
    guest_call(c, G(A_BONE_MTX));
    bool ok = c->x[0] & 1;
    *c = saved;
    if (ok) memcpy(out, (void *)(uintptr_t)(bone_mem + 0x80), 48);
    for (int k = 0; ok && k < 12; k++) ok = isfinite(out[k]) && fabsf(out[k]) < 100000.0f;
    return ok;
}

// 3x4 affine matrices (rows of 4, translation in the 4th column): o = a * b, and the inverse
static void mtx_mul(const float a[12], const float b[12], float o[12]) {
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 4; k++) o[r * 4 + k] = a[r * 4] * b[k] + a[r * 4 + 1] * b[4 + k] + a[r * 4 + 2] * b[8 + k];
        o[r * 4 + 3] += a[r * 4 + 3];
    }
}
static bool mtx_inv(const float m[12], float o[12]) {
    float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g, det = a * A + b * B + c * C;
    if (!isfinite(det) || fabsf(det) < 1e-6f) return false;
    float r = 1 / det;
    o[0] = A * r, o[1] = -(b * i - c * h) * r, o[2] = (b * f - c * e) * r;
    o[4] = B * r, o[5] = (a * i - c * g) * r, o[6] = -(a * f - c * d) * r;
    o[8] = C * r, o[9] = -(a * h - b * g) * r, o[10] = (a * e - b * d) * r;
    for (int k = 0; k < 3; k++) o[k * 4 + 3] = -(o[k * 4] * m[3] + o[k * 4 + 1] * m[7] + o[k * 4 + 2] * m[11]);
    return true;
}

static int gear_kind(const char *n) {
    if (!strncmp(n, "Weapon_Sword_", 13) || !strncmp(n, "Weapon_Lsword_", 14) || !strncmp(n, "Weapon_Spear_", 13))
        return COOP_GEAR_WEAPON;
    if (!strncmp(n, "Weapon_Shield_", 14)) return COOP_GEAR_SHIELD;
    if (!strncmp(n, "Weapon_Bow_", 11)) return COOP_GEAR_BOW;
    if (!strcmp(n, "PlayerStole2")) return COOP_GEAR_GLIDER;
    if (!strcmp(n, "Item_Conductor")) return COOP_GEAR_SLATE;
    return -1;
}
static float gear_near_m(int k) {  // (the paraglider's origin is above the head; the Slate's on the hip)
    return k == COOP_GEAR_GLIDER ? 2.5f : k == COOP_GEAR_SLATE ? 0.9f : 0.6f;
}

typedef struct { uint64_t actor, unit; uint32_t id; float best; char name[32]; } Held;
static uint8_t gear_bone_said[COOP_GEAR_COUNT];  // (the bone each piece was last sent on: logged when it changes)
static Held held[COOP_GEAR_COUNT], held_find[COOP_GEAR_COUNT];
static float bone_now[COOP_BONE_COUNT][12];
static bool bone_have[COOP_BONE_COUNT];

static bool held_alive(const Held *h) {
    if (!in_window(h->actor) || !in_window(h->unit)) return false;
    return LD32(h->unit + UNIT_ID) == h->id && LD64(h->unit + UNIT_ACTOR) == h->actor && LD8(h->actor + PROC_STATE) != 3;
}
// The nearest of the sender's bones to an item (not the root; a hand only when the item is right on it: an item on the
// back or the hip is not "held" because a hand passed by)
static int nearest_bone(const float m[12], float *dist) {
    int best = COOP_BONE_NONE;
    *dist = 1e9f;
    for (int b = COOP_BONE_WEAPON_R; b < COOP_BONE_ROOT; b++) {
        if (!bone_have[b]) continue;
        float dx = m[3] - bone_now[b][3], dy = m[7] - bone_now[b][7], dz = m[11] - bone_now[b][11];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if ((b == COOP_BONE_WEAPON_R || b == COOP_BONE_WEAPON_L) && d > 0.02f) continue;
        if (d < *dist) *dist = d, best = b;
    }
    return best;
}

// (gear k) A weapon, shield or bow that is not on the back (stowed, they are within 0.25 m of a Pod bone or the chest) and not
// right on a hand either: the nearer hand. A Guardian sword held back for a charged attack was on no bone and not sent: the
// other players saw an empty hand (the user, 2026-12-01)
#define GEAR_STOWED_M 0.3f
#define GEAR_HAND_M 0.8f
static int gear_bone(int k, const float m[12], float *dist) {
    int best = nearest_bone(m, dist);
    if (k > COOP_GEAR_BOW || best == COOP_BONE_WEAPON_R || best == COOP_BONE_WEAPON_L || *dist < GEAR_STOWED_M) return best;
    float near = GEAR_HAND_M;
    for (int b = COOP_BONE_WEAPON_R; b <= COOP_BONE_WEAPON_L; b++) {
        if (!bone_have[b]) continue;
        float dx = m[3] - bone_now[b][3], dy = m[7] - bone_now[b][7], dz = m[11] - bone_now[b][11];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d < near) near = d, best = b;
    }
    if (near < GEAR_HAND_M) *dist = near;
    return best;
}

// Every live actor (game thread): fn(actor, name) for those `want` keeps
static void walk_actors(Cpu *c, uint64_t pa, int (*want)(const char *), void (*fn)(uint64_t, const char *)) {
    uint64_t start = in_window(pa) ? LD64(pa + PROC_UNIT) : 0;
    if (!in_window(start)) return;
    Cpu saved = *c;
    guest_call(c, G(A_ACTOR_TYPE));
    uint64_t actor_type = c->x[0];
    *c = saved;
    uint64_t u = start, unit_vt = LD64(start), lo = G(0x7000000000ull), hi = G(0x7003000000ull);
    for (unsigned step = 0; step < 16384; step++) {
        uint64_t next = LD64(u + UNIT_NODE + 8);
        // (the ring passes through the manager's list head, which is no unit: units all share their first word)
        uint64_t a = LD64(u) == unit_vt ? LD64(u + UNIT_ACTOR) : 0;
        if (in_window(a) && LD32(u + UNIT_ID) == LD32(a + PROC_ID) && LD8(a + PROC_STATE) != 3) {
            char name[64];
            memcpy(name, (const void *)(uintptr_t)(a + 0x1c), 63), name[63] = 0;  // (a 64-byte buffer in the actor)
            uint64_t vt = LD64(a), isa = in_window(vt) ? LD64(vt + 0x10) : 0;
            if (want(name) >= 0 && isa >= lo && isa < hi) {
                c->x[0] = a, c->x[1] = actor_type;
                guest_call(c, isa);
                bool is_actor = c->x[0] & 1;
                *c = saved;
                if (is_actor) fn(a, name);
            }
        }
        if (!in_window(next)) break;
        u = next - UNIT_NODE;
        if (u == start) break;
    }
}
static void gear_seen(uint64_t a, const char *name) {
    int k = gear_kind(name);
    float m[12], d;
    memcpy(m, (void *)(uintptr_t)(a + ACTOR_MTX), sizeof m);
    if (k < 0) return;
    gear_bone(k, m, &d);
    if (d >= held_find[k].best) return;
    Held *h = &held_find[k];
    h->best = d, h->actor = a, h->unit = LD64(a + PROC_UNIT), h->id = LD32(a + PROC_ID);
    snprintf(h->name, sizeof h->name, "%s", name);
}

// (sender, every frame) our Link's bones, the gear scan twice a second, each piece's bone and matrix relative to it
static uint8_t glow_read(const char *weapon, uint64_t actor);  // (coop_glow.inc)
static uint8_t sign_read(Cpu *c, int k, uint64_t actor);       // (coop_sign.inc)
static void sign_gear(int f, int k, uint8_t v);
static void gear_read(Cpu *c, uint64_t pa, CoopState *s) {
    for (int b = 1; b < COOP_BONE_COUNT; b++) bone_have[b] = bone_matrix(c, pa, bone_names[b], bone_now[b]);
    if (net_frames % 15 == 2) {
        for (int k = 0; k < COOP_GEAR_COUNT; k++) memset(&held_find[k], 0, sizeof held_find[k]), held_find[k].best = gear_near_m(k);
        walk_actors(c, pa, gear_kind, gear_seen);
        for (int k = 0; k < COOP_GEAR_COUNT; k++) {
            if (strcmp(held_find[k].name, held[k].name))
                LOG("[coop] our gear %d: %s -> %s\n", k, held[k].name[0] ? held[k].name : "-", held_find[k].name[0] ? held_find[k].name : "-");
            held[k] = held_find[k];
        }
    }
    for (int k = 0; k < COOP_GEAR_COUNT; k++) {
        CoopGear *g = &s->gear[k];
        if (!held[k].name[0] || !held_alive(&held[k])) continue;
        float m[12], d, inv[12];
        memcpy(m, (void *)(uintptr_t)(held[k].actor + ACTOR_MTX), sizeof m);
        int b = gear_bone(k, m, &d);
        if (b == COOP_BONE_NONE || d > gear_near_m(k) * 1.5f) continue;
        // keep the bone it had unless another is clearly nearer (the Slate on the hip flipped Spine_2 / Pod_B at
        // 0.33 / 0.35 m several times a second, 2026-11-28; upstream does the same)
        static uint8_t prev_bone[COOP_GEAR_COUNT];
        int pb = prev_bone[k];
        if (pb != COOP_BONE_NONE && pb != b && pb < COOP_BONE_ROOT && bone_have[pb]) {
            float dx = m[3] - bone_now[pb][3], dy = m[7] - bone_now[pb][7], dz = m[11] - bone_now[pb][11];
            float dp = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dp < d + 0.05f && !((pb == COOP_BONE_WEAPON_R || pb == COOP_BONE_WEAPON_L) && dp > 0.02f)) b = pb, d = dp;
        }
        prev_bone[k] = (uint8_t)b;
        int nearest = b;
        // (on the back, the Pod bones are posed by the player's own code, not the clip: sent relative to the chest)
        if ((b == COOP_BONE_POD_A || b == COOP_BONE_POD_B) && k != COOP_GEAR_GLIDER && k != COOP_GEAR_SLATE && bone_have[COOP_BONE_SPINE_2])
            b = COOP_BONE_SPINE_2;
        // (the paraglider, held over the head: relative to the chest too. Sent relative to a Pod bone it showed beside
        // the other Link at body height, on its side, 2026-11-28: the avatar's Pods stay where the clip has them)
        // Only while it is in a hand (gliding: 0.00 m from Weapon_R): after landing the game keeps it, hidden, near
        // Link, and sent then it floated open behind the other Link (2026-11-28; upstream sends it only while gliding)
        if (k == COOP_GEAR_GLIDER && nearest != COOP_BONE_WEAPON_R && nearest != COOP_BONE_WEAPON_L) continue;
        if (k == COOP_GEAR_GLIDER && bone_have[COOP_BONE_SPINE_2] && !getenv("LARECOMP_COOP_GLIDER_NEAREST")) b = COOP_BONE_SPINE_2;
        if (b != gear_bone_said[k]) {
            LOG("[coop] our gear %d (%s) on %s, %.2f m from %s\n", k, held[k].name, bone_names[b], d, bone_names[nearest]);
            gear_bone_said[k] = (uint8_t)b;
        }
        // (a two-handed sword's wrist is turned away from the clip's: relative to the forearm it hangs right)
        if (k == COOP_GEAR_WEAPON && b == COOP_BONE_WEAPON_R && !strncmp(held[k].name, "Weapon_Lsword_", 14) && bone_have[COOP_BONE_ARM_R])
            b = COOP_BONE_ARM_R;
        if (!mtx_inv(bone_now[b], inv)) continue;
        snprintf(g->name, sizeof g->name, "%s", held[k].name);
        g->bone = (uint8_t)b;
        if (!strncmp(g->name, "Weapon_", 7)) g->pad[0] = glow_read(g->name, held[k].actor);  // (its glow: coop_glow.inc)
        if (!strncmp(g->name, "Weapon_", 7)) g->pad[1] = sign_read(c, k, held[k].actor);  // (the sparks before lightning: coop_sign.inc)
        mtx_mul(inv, m, g->rel);
    }
}

// The puppet for a piece of gear ("" when the overlay has none)
static void gear_puppet(int k, const char *name, char out[48]) {
    out[0] = 0;
    char p[48] = "";
    if (k == COOP_GEAR_GLIDER) snprintf(p, sizeof p, "Dm_CoopGlider");
    else if (k == COOP_GEAR_SLATE) snprintf(p, sizeof p, "Dm_CoopW_Slate");
    else if (k == COOP_GEAR_CARRIED) return;
    else if (!strncmp(name, "Weapon_", 7) && name[7]) snprintf(p, sizeof p, "Dm_CoopW_%.31s", name + 7);
    if (p[0] && in_table(gear_names, gear_count, p)) memcpy(out, p, sizeof p);
    else if (k == COOP_GEAR_WEAPON && in_table(gear_names, gear_count, "Dm_CoopSword")) snprintf(out, 48, "Dm_CoopSword");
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
typedef struct { Owned o; char name[48], want_was[48], armor_was[32]; uint64_t retry_frame; int frames; } Pup;  // (an armor piece's puppet)
typedef struct { uint16_t as; uint8_t seq, replays, ended_frames; bool idle; } EndGuard;  // (ended_guard)
static struct {
    int pid;  // the player it stands for (-1: free)
    Owned o;
    uint64_t retry_frame;
    uint64_t born;      // net_frames when its actor was made (0: none since the last quick death)
    float pos[3], yaw;
    bool avatar;        // (Dm_CoopLinkE, not the stand-in)
    Pup pup[COOP_ARMOR_SLOTS];
    Pup gear[COOP_GEAR_COUNT];
    uint16_t as[AS_N];  // what it was told to play, per slot / layer
    uint8_t seq[AS_N];
    EndGuard end;
    const char *idle;   // (idle_frame: the idle clip it plays for its player's random idle, NULL: none)
} fig[FIGURES];
static uint64_t last_speed_frame;
static float last_pos[3];
// How many other players are drawn (LARECOMP_COOP_FIGURES, 0..FIGURES, default all): each costs a Link, its armor and
// gear puppets (memory, CPU and GPU time); players beyond it are still in the room, just not shown.
static int figures_max(void) {
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("LARECOMP_COOP_FIGURES");
        n = e && *e ? atoi(e) : FIGURES;
        if (n < 0) n = 0;
        if (n > FIGURES) n = FIGURES;
    }
    return n;
}
static uint64_t frame_ns, frame_ns_max;  // (game-thread time in net_frame since the last report)

// Dm_CoopLinkE when the overlay is up (fs.c served it) and its AS table loaded; else the P1 stand-in
// (LARECOMP_COOP_FIGURE, a Hateno villager)
static const char *figure_actor(void) {
    static const char *f;
    if (!f) {
        f = getenv("LARECOMP_COOP_FIGURE");
        if (!f || !*f) f = astree_names_load() ? AVATAR_ACTOR : "Npc_HatenoVillage001";
        LOG("[coop] other players shown as %s\n", f);
    }
    return f;
}

static void outfit_apply(Cpu *c, int f) {  // (body shown, then each piece hides what it covers)
    uint64_t mc = LD64(fig[f].o.actor + ACTOR_MODEL);
    if (!in_window(mc)) return;
    show_body(c, fig[f].o.actor);
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        uint64_t a = fig[f].pup[i].o.actor, am = a ? LD64(a + ACTOR_MODEL) : 0;
        if (!in_window(am)) continue;
        Cpu saved = *c;
        c->x[0] = LD64(G(A_MATERIAL_GROUPS_ARG)), c->x[1] = mc, c->x[2] = am, c->x[3] = 0;
        guest_call(c, G(A_MATERIAL_GROUPS));
        *c = saved;
    }
}

static void horse_drop(Cpu *c, int f, uint64_t pinfo);
static void ragdoll_drop(int f);
static void stasisfx_drop(Cpu *c, int f);
static void entry_mine(void);
static void flame_drop(Cpu *c, int f);
static void pvp_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void pvp_guard_fx_req(const float from[3]);
static void pvp_frame(Cpu *c, uint64_t pinfo, const float me[3]);
static void pvp_not_in_world(void);
static void pvp_reset(void);
static void avsnd_drop(Cpu *c, int f, uint64_t pinfo);
static void mounts_drop(Cpu *c, int f, uint64_t pinfo);
static void pups_drop(Cpu *c, int f, uint64_t pinfo) {
    avx_drop(c, f, pinfo);
    ragdoll_drop(f);
    stasisfx_drop(c, f);
    flame_drop(c, f);
    avsnd_drop(c, f, pinfo);
    mounts_drop(c, f, pinfo);
    horse_drop(c, f, pinfo);
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        if (owned_alive(&fig[f].pup[i].o, pinfo)) despawn_now(c, fig[f].pup[i].o.actor);
        memset(&fig[f].pup[i], 0, sizeof fig[f].pup[i]);
    }
    for (int k = 0; k < COOP_GEAR_COUNT; k++) {
        if (owned_alive(&fig[f].gear[k].o, pinfo)) despawn_now(c, fig[f].gear[k].o.actor);
        memset(&fig[f].gear[k], 0, sizeof fig[f].gear[k]);
    }
}

// (receiver) each piece the other player carries: a puppet on the same bone of its Link, at the sent offset
#include "coop_glow.inc"
static void gear_frame(Cpu *c, int f, const CoopState *r, uint64_t pinfo) {
    if (!fig[f].avatar || getenv("LARECOMP_COOP_NO_GEAR")) return;
    for (int k = 0; k < COOP_GEAR_COUNT; k++) {
        const CoopGear *g = &r->gear[k];
        char want[48] = "", nm[32];
        snprintf(nm, sizeof nm, "%.31s", g->name);
        float bm[12], w[12];
        bool placed = g->bone > COOP_BONE_NONE && g->bone < COOP_BONE_COUNT && nm[0] &&
                      bone_matrix(c, fig[f].o.actor, bone_names[g->bone], bm);
        if (placed) gear_puppet(k, nm, want);
        Pup *p = &fig[f].gear[k];
        if (strcmp(p->want_was, want)) {
            LOG("[coop] player %d gear %d: %s -> puppet %s\n", fig[f].pid, k, nm[0] ? nm : "-", want[0] ? want : "(none)");
            snprintf(p->want_was, sizeof p->want_was, "%s", want);
        }
        bool alive = owned_alive(&p->o, pinfo);
        if (alive && strcmp(p->name, want)) despawn_now(c, p->o.actor), alive = false;
        if (!alive) {
            memset(&p->o, 0, sizeof p->o), p->name[0] = 0, p->frames = 0;
            if (!want[0] || net_frames < p->retry_frame || !spawn_turn()) continue;
            owned_set(&p->o, spawn_now(c, want, fig[f].pos), pinfo);
            p->retry_frame = net_frames + (p->o.actor ? 10 : 60);  // (no player makes ours create every frame)
            if (!p->o.actor) continue;
            memcpy(p->name, want, sizeof want);
        }
        p->frames++;
        mtx_mul(bm, g->rel, w);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX), w, 48);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX2), w, 48);
        glow_frame(c, f, k, p->o.actor, nm, g->pad[0], p->frames);
        sign_gear(f, k, g->pad[1]);
    }
}

static bool armor_frame(Cpu *c, int f, const CoopState *r, uint64_t pinfo) {  // true: a puppet just became ready
    if (!fig[f].avatar || getenv("LARECOMP_COOP_NO_ARMOR")) return false;
    bool ready = false, changed = false;
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        char want[48];
        char nm[32];
        snprintf(nm, sizeof nm, "%.31s", r->armor[i]);
        armor_puppet(i == 0 && !nm[0] ? HAIR_ARMOR : nm, want);
        Pup *p = &fig[f].pup[i];
        if (strcmp(p->want_was, want) || strcmp(p->armor_was, nm)) {
            LOG("[coop] player %d armor %d: %s -> puppet %s\n", fig[f].pid, i, nm[0] ? nm : "-", want[0] ? want : "(none)");
            snprintf(p->want_was, sizeof p->want_was, "%s", want), snprintf(p->armor_was, sizeof p->armor_was, "%s", nm);
        }
        bool alive = owned_alive(&p->o, pinfo);
        if (alive && strcmp(p->name, want)) despawn_now(c, p->o.actor), alive = false, changed = true;
        if (!alive) {
            if (p->o.actor || p->name[0]) changed = true;
            memset(&p->o, 0, sizeof p->o), p->name[0] = 0, p->frames = 0;
            if (!want[0] || net_frames < p->retry_frame || !spawn_turn()) continue;
            owned_set(&p->o, spawn_now(c, want, fig[f].pos), pinfo);
            p->retry_frame = net_frames + (p->o.actor ? 10 : 60);
            if (!p->o.actor) continue;
            memcpy(p->name, want, sizeof want);
        }
        if (++p->frames == 6) ready = changed = true;  // (its AS controller and model are up by then)
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX), (void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX), 48);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX2), (void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX2), 48);
    }
    if (changed) outfit_apply(c, f);
    return ready;
}

// (diagnostic, 2026-11-28: during an idle the other Link's body moved while its hair, armor and gear stood still) what
// a layer plays after a play: its record's AS name (the game's play returns nothing usable)
static unsigned play_said;
// The player's Face* / Voice* AS are CoopX<name> in the avatar's list (coop_overlay.c: the player's AS events start
// them by name, and on this NPC class they would land in the upper-body slot); played under the plain name they were
// not found and the other Link never changed its face (2026-11-28). Upstream avatar_as_alias.
static const char *as_alias(const char *name, char buf[96]) {
    if (strncmp(name, "Face", 4) && strncmp(name, "Voice", 5)) return name;
    snprintf(buf, 96, "CoopX%.80s", name);
    return buf;
}

static void stop_as(Cpu *c, uint64_t actor, int slot, int layer) {
    uint64_t as = in_window(actor) ? LD64(actor + ACTOR_AS) : 0;
    if (!in_window(as)) return;
    Cpu saved = *c;
    c->x[0] = as, c->x[1] = (uint64_t)slot, c->x[2] = (uint64_t)layer, c->x[3] = 1;
    guest_call(c, G(A_STOP_AS));
    *c = saved;
}
// (a layer its player left empty is stopped on the avatar and its puppets: upstream astree_play_all(NULL). Kept
// playing, an upper-body / face layer left over from a bomb throw turned the head away from the hair puppet's, 2026-11-28)
static void stop_all(Cpu *c, int f, int s, int l) {
    stop_as(c, fig[f].o.actor, s, l);
    for (int k = 0; k < COOP_ARMOR_SLOTS; k++)
        if (fig[f].pup[k].o.actor && fig[f].pup[k].frames >= 6) stop_as(c, fig[f].pup[k].o.actor, s, l);
    if (getenv("LARECOMP_COOP_ASLOG") && play_said < 400) play_said++, LOG("[coop] player %d stops %d.%d\n", fig[f].pid, s, l);
}

static void play_all(Cpu *c, int f, const char *name, int s, int l) {  // (the avatar and its ready armor puppets)
    char alias[96];
    name = as_alias(name, alias);
    play_as(c, fig[f].o.actor, name, s, l);
    const char *got = as_layer_name(as_layer_rec(fig[f].o.actor, s, l));
    bool av_ok = !strcmp(got, name);
    if (getenv("LARECOMP_COOP_ASLOG") && play_said < 400)
        play_said++, LOG("[coop] player %d plays %s in %d.%d%s%s\n", fig[f].pid, name, s, l, av_ok ? "" : ": avatar has ", av_ok ? "" : got);
    for (int k = 0; k < COOP_ARMOR_SLOTS; k++) {
        if (!fig[f].pup[k].o.actor || fig[f].pup[k].frames < 6) continue;
        play_as(c, fig[f].pup[k].o.actor, name, s, l);
        const char *pg = as_layer_name(as_layer_rec(fig[f].pup[k].o.actor, s, l));
        if (strcmp(pg, got) && play_said < 400)
            play_said++, LOG("[coop] player %d: %s in %d.%d: avatar plays \"%s\", puppet %s plays \"%s\"\n", fig[f].pid, name, s, l,
                             got, fig[f].pup[k].name, pg);
    }
}

// The calm loop of an AS's family, for an avatar whose one-shot keeps ending (upstream astree_family_idle)
static const char *family_idle(const char *n) {
#define STARTS(p) (!strncmp(n, p, sizeof p - 1))
    if (STARTS("WaterDive")) return "Fall";
    if (STARTS("Swim")) return "SwimWait";
    if (STARTS("Climb") || STARTS("WallOff")) return "ClimbWait";
    if (STARTS("Ladder")) return "LadderWait";
    if (STARTS("Squat")) return "SquatWait";
    if (STARTS("Jump") || strstr(n, "Fall") || STARTS("SkyDive") || STARTS("Parashawl")) return "Fall";
#undef STARTS
    return "Wait";
}

// A one-shot that ENDED on the avatar while its player still plays it leaves the layer with no instance (+0x18 == 0),
// and the avatar shows Link's bind pose: arms spread (upstream astree_ended_guard, 2026-11-11; here 2026-11-28: the
// other Link glided arms spread instead of holding the paraglider). The body layers (slot 0 and 1, layer 0) are
// played again, at most twice per AS received, after a grace of 3 frames; then the family's calm loop holds until the
// player's state changes. LARECOMP_COOP_NO_ENDGUARD: off.
static void ended_guard(Cpu *c, int f) {
    static int on = -1;
    static unsigned said;
    if (on < 0) on = !getenv("LARECOMP_COOP_NO_ENDGUARD");
    const int l0 = 0, u0 = COOP_AS_LAYERS;
    uint16_t as0 = fig[f].as[l0];
    if (!on || !as0 || as0 >= as_count) return;
    EndGuard *e = &fig[f].end;
    if (e->as != as0 || e->seq != fig[f].seq[l0]) memset(e, 0, sizeof *e), e->as = as0, e->seq = fig[f].seq[l0];
    if (e->idle) return;
    uint64_t a = fig[f].o.actor, r0 = as_layer_rec(a, 0, 0), r1 = as_layer_rec(a, 1, 0);
    uint16_t as1 = fig[f].as[u0] < as_count ? fig[f].as[u0] : 0;
    bool ended0 = r0 && !LD64(r0 + 0x18), ended1 = as1 && r1 && !LD64(r1 + 0x18);
    if (!ended0 && !ended1) { e->ended_frames = 0; return; }
    if (++e->ended_frames < 3) return;
    e->ended_frames = 0;
    const char *n = as_names[as0];
    if (e->replays < 2 && strncmp(n, "WaterDive", 9)) {
        e->replays++;
        if (said++ < 60) LOG("[coop] player %d: %s ended on the avatar while still sent: played again (%u)\n", fig[f].pid, n, e->replays);
        play_all(c, f, n, 0, 0);
        if (as1) play_all(c, f, as_names[as1], 1, 0);
        return;
    }
    const char *idle = family_idle(n);
    if (said++ < 60) LOG("[coop] player %d: %s ended again: the avatar holds %s until the next state\n", fig[f].pid, n, idle);
    e->idle = true;
    play_all(c, f, idle, 0, 0);
    play_all(c, f, idle, 1, 0);
}

// Random idles (2026-11-28: during an idle the other Link's body moved while its hair, armor and gear stood still).
// The player's random fidgets are picked INSIDE the Wait AS (its 0.0 / 1.0 stay "Wait"); the avatar and each armor
// puppet pick on their own, so the body fidgeted while the hair and armor did not. The fidget shows in the face slot
// (3.0 "FaceRandomRelaxUpper"...: upstream idle_variant): its single-clip AS (coop_overlay.c COOP_CLIPS) is played on
// the avatar and every puppet together, in 0.0 and 1.0, until the face slot changes. LARECOMP_COOP_NO_IDLECLIP: off.
static void idle_frame(Cpu *c, int f, const CoopAsTree *t) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_COOP_NO_IDLECLIP");
    uint16_t b = t->as[0], fc = t->as[3 * COOP_AS_LAYERS];
    const char *body = b && b < as_count ? as_names[b] : "", *face = fc && fc < as_count ? as_names[fc] : "";
    const char *idle = NULL;
    bool wait = !strncmp(body, "Wait", 4) && strncmp(body, "WaitAttention", 13);
    if (wait && !strcmp(face, "FaceRandomNemui")) idle = "CoopIdleSleepy";
    else if (wait && !strcmp(face, "FaceRandomRelaxUpper")) idle = "CoopIdleRelax";
    else if (wait && !strcmp(face, "FaceRandomKinnikujiman")) idle = "CoopIdleFlex";
    else if (wait && !strcmp(face, "FaceColdWaitRandom")) idle = "CoopColdFidget";
    else if (wait && !strcmp(face, "FaceHotWaitRandom")) idle = "CoopHotFidget";
    else if (!strncmp(body, "SquatWait", 9) && !strcmp(face, "FaceRandomWipeHand")) idle = "CoopIdleWipe";
    if (!on || idle == fig[f].idle) return;
    if (idle) {
        LOG("[coop] player %d: random idle %s: %s on the avatar and its puppets\n", fig[f].pid, face, idle);
        play_all(c, f, idle, 0, 0);
        play_all(c, f, idle, 1, 0);
    } else if (b && b < as_count) {  // (the fidget is over: the body's AS again, everyone in step)
        play_all(c, f, body, 0, 0);
        uint16_t u = t->as[COOP_AS_LAYERS];
        if (u && u < as_count) play_all(c, f, as_names[u], 1, 0);
    }
    fig[f].idle = idle;
}

// Phase lock (upstream astree_phase_lock; here 2026-11-28, user: "falta de sincronismo entre as partes na execucao do
// movimento, umas estao mais atrasadas que as outras"). The player keeps its layers in step itself every frame, and
// an armor piece follows its wearer's slot (FUN_710117282c), all through 0x70014a21dc(asDst, asSrc, slotDst, slotSrc,
// layerDst, layerSrc): the source instance's normalized phase set on the destination (it checks slot / layer counts
// and empty layers itself). The avatar and its puppets are separate AS instances that drift apart. Each frame: the
// avatar's 1.0 <- its 0.0 when both play the same AS, then every puppet layer <- the avatar's same layer when both play
// the same AS. LARECOMP_COOP_NO_PHASELOCK: off.
static void as_sync_layer(Cpu *c, uint64_t dst, uint64_t src, int sd, int ss, int ld, int ls) {
    uint64_t asd = in_window(dst) ? LD64(dst + ACTOR_AS) : 0, ass = in_window(src) ? LD64(src + ACTOR_AS) : 0;
    if (!in_window(asd) || !in_window(ass)) return;
    Cpu saved = *c;
    c->x[0] = asd, c->x[1] = ass, c->x[2] = (uint64_t)sd, c->x[3] = (uint64_t)ss, c->x[4] = (uint64_t)ld, c->x[5] = (uint64_t)ls;
    guest_call(c, G(A_AS_SYNC_LAYER));
    *c = saved;
}
#include "coop_astree.inc"

static void phase_lock(Cpu *c, int f) {
    static int on = -1;
    static unsigned locks;
    if (on < 0) on = !getenv("LARECOMP_COOP_NO_PHASELOCK"), LOG("[coop] phase lock (avatar layers + puppets in step) %s\n", on ? "on" : "off");
    uint64_t a = fig[f].o.actor;
    if (!on || !a) return;
    at_phase_upper(c, a);
    for (int k = 0; k < COOP_ARMOR_SLOTS; k++) {
        uint64_t p = fig[f].pup[k].frames >= 6 ? fig[f].pup[k].o.actor : 0;
        if (!p) continue;
        for (int s = 0; s < COOP_AS_SLOTS; s++)
            for (int l = 0; l < COOP_AS_LAYERS; l++) {
                const char *na = as_layer_name(as_layer_rec(a, s, l));
                if (at_clip_match(c, f, k + 1, a, p, s, l, na)) continue;
                if (!na[0] || strcmp(as_layer_name(as_layer_rec(p, s, l)), na)) continue;
                as_sync_layer(c, p, a, s, s, l, l);
                if (!locks++) LOG("[coop] phase lock: first puppet layer %d.%d (%s) synced to the avatar\n", s, l, na);
            }
    }
}

static void figure_animate(Cpu *c, int f, bool resync) {
    if (!fig[f].avatar) return;
    if (resync) memset(fig[f].as, 0, sizeof fig[f].as);  // (a new armor puppet: everyone plays again, in step)
    CoopAsTree t;
    double age = 0;
    coop_net_view(fig[f].pid);
    bool ok = coop_net_remote_astree(&t, &age);
    coop_net_view(-1);
    if (!ok || age > 1.0) return;
    at_targets(f);
    at_map(f, &t);
    bool asin = !getenv("LARECOMP_COOP_NO_ASIN");
    if (asin) asin_write(fig[f].o.actor, &t);
    for (int k = 0; k < COOP_ARMOR_SLOTS; k++)
        if (asin && fig[f].pup[k].o.actor && fig[f].pup[k].frames >= 6) asin_write(fig[f].pup[k].o.actor, &t);
    bool start[AS_N];
    at_starts_together(f, &t, start);
    for (int i = 0; i < AS_N; i++) {
        uint16_t idx = t.as[i];
        if (!start[i]) continue;
        fig[f].as[i] = idx, fig[f].seq[i] = t.seq[i];
        if (!idx) { stop_all(c, f, i / COOP_AS_LAYERS, i % COOP_AS_LAYERS); continue; }
        play_all(c, f, as_names[idx], i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
        if (i == 0 || i == COOP_AS_LAYERS) fig[f].idle = NULL;  // (the body played again: its idle clip too, if any)
    }
    if (avx_eat_frame(c, f, &t)) return;  // (eating from the menu: its own clips)
    idle_frame(c, f, &t);
    ended_guard(c, f);
    // A layer of the avatar or a puppet playing some other AS than its player's gets it again (upstream: an AS event
    // of the puppet can start another AS in a slot; an ended layer, "", is left alone: one-shots end by themselves).
    // LARECOMP_COOP_NO_RELAYER: off.
    static int relayer = -1;
    static unsigned relayer_said;
    if (relayer < 0) relayer = !getenv("LARECOMP_COOP_NO_RELAYER");
    for (int i = 0; relayer && i < AS_N; i++) {
        if (!fig[f].as[i] || fig[f].as[i] >= as_count) continue;
        int s = i / COOP_AS_LAYERS, l = i % COOP_AS_LAYERS;
        bool body = i == 0 || i == COOP_AS_LAYERS;
        if (body && fig[f].end.idle) continue;  // (holding its family's calm loop: ended_guard)
        static uint64_t next_try[FIGURES][AS_N];  // (at most every 15 frames a layer: a name that never matches is not
        if (net_frames < next_try[f][i]) continue;  //  restarted every frame)
        char alias[96];
        const char *want = as_alias(body && fig[f].idle ? fig[f].idle : as_names[fig[f].as[i]], alias);
        for (int k = -1; k < COOP_ARMOR_SLOTS; k++) {
            uint64_t a = k < 0 ? fig[f].o.actor : fig[f].pup[k].frames >= 6 ? fig[f].pup[k].o.actor : 0;
            if (!a) continue;
            const char *now = as_layer_name(as_layer_rec(a, s, l));
            if (!now[0] || !strcmp(now, want)) continue;
            if (relayer_said++ < 60)
                LOG("[coop] player %d: %d.%d of %s plays %s, not %s: replayed\n", fig[f].pid, s, l,
                    k < 0 ? "the avatar" : fig[f].pup[k].name, now, want);
            play_as(c, a, want, s, l);
            next_try[f][i] = net_frames + 15;
        }
    }
    at_horse_aim(c, f, &t);
    phase_lock(c, f);
    at_upper_weight(f);
}

// name tags, the map arrows, the death rule (runtime/coop_looks.inc, coop_map.inc; drawn by ui/coop_draw.mm)
#include "coop_anim.inc"
#include "coop_looks.inc"
#include "coop_map.inc"
#include "coop_world.inc"
#include "coop_enemies.inc"
#include "coop_target.inc"
#include "coop_foes.inc"
#include "coop_switches.inc"
#include "coop_water.inc"
#include "coop_objects.inc"
#include "coop_runes.inc"
#include "coop_bonus.inc"
#include "coop_share.inc"
#include "coop_marks.inc"
#include "coop_horse.inc"
#include "coop_arrows.inc"
#include "coop_shots.inc"
#include "coop_drops.inc"
#include "coop_eweapon.inc"
#include "coop_thrown.inc"
#include "coop_fauna.inc"
#include "coop_npc.inc"
#include "coop_trees.inc"
#include "coop_grass.inc"
#include "coop_fire.inc"
#include "coop_gusts.inc"
#include "coop_story.inc"
#include "coop_beast.inc"
#include "coop_castle.inc"
#include "coop_gyro.inc"
#include "coop_lightning.inc"
#include "coop_dish.inc"
#include "coop_avatar.inc"
#include "coop_entry.inc"
#include "coop_sign.inc"
#include "coop_beams.inc"
#include "coop_elem.inc"
#include "coop_ragdoll.inc"
#include "coop_stasisfx.inc"
#include "coop_avsnd.inc"
#include "coop_mounts.inc"
#include "coop_stasisfoe.inc"
#include "coop_flame.inc"
#include "coop_pvp.inc"
#include "coop_spawned.inc"
#include "coop_collide.inc"
#include "coop_evanim.inc"
#include "coop_tint.inc"
#include "coop_cheats.inc"

static void net_frame(Cpu *c, uint64_t pinfo, const float p[3]) {
    net_frames++;
    spawn_spent_ns = 0;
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
    s.flags |= COOP_FLAG_IN_WORLD;  // (net_frame runs only with a world up)
    weather_publish(c, &s);  // (host: its overworld weather; coop_world.inc)
    moon_publish(c, &s);     // (host: its red evenings and blood moon count)
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    // (not while our Link is dead: its armor actors go away, and it stood naked in the others' games until the reload)
    if (net_frames % 15 == 1 && in_window(pa) && !revive_holding() && !getenv("LARECOMP_COOP_NO_ARMOR")) armor_read(c, pa);
    memcpy(s.armor, my_armor, sizeof s.armor);
    if (in_window(pa) && !getenv("LARECOMP_COOP_NO_GEAR")) gear_read(c, pa, &s), at_slate_gear(&s);
    runes_publish(&s);
    if (in_window(pa)) avx_publish(c, pa, &s);
    s.flags |= celem_link_flags(c, pa);  // (coop_elem.inc: our Link's status for the others)
    stasisfx_publish(c, &s);
    stasisfoe_publish(c, &s);
    flame_publish(c, &s);
    canim_publish(pa, p, &s);  // (coop_anim.inc: what our Link is doing)
    arrows_publish(&s);        // (the arrow on our string; after canim: not a carried thing)
    coop_net_set_local(&s);
    astree_send(c, pinfo);
    rg_publish(c, pinfo);
    load_frame();                    // (a save load: coop_world.inc)
    time_frame(), weather_frame(c), moon_frame(c);  // (the host's clock and weather: coop_world.inc)
    horse_publish(c, pinfo, area);
    mounts_publish(c, pinfo, area);
    (void)enemy_hp_pct();            // (ENEMYHP: our setting out when hosting, also with no enemy near)
    enemies_frame(c, pinfo, p);      // (shared enemies: coop_enemies.inc)
    eweapon_frame(c);                // (what the enemies hold, loose weapons: coop_eweapon.inc)
    npc_publish();
    share_frame(c, pinfo, p);        // (shared chests, items and progress: coop_share.inc; after the figures' AS of last frame)
    drops_frame(c);                  // (items dropped by a player: coop_drops.inc)
    fauna_frame(c, pinfo, p);
    story_frame_all(c, pinfo, p);    // (shrine doors, cutscenes: coop_story.inc)
    castle_frame_all(c, p);
    dish_frame_all(c);
    lightning_frame(c), weather_hold_frame(c);
    // the others: a figure each, in our area, fresh within 3 s; none while our Link is dead (the game over screen and
    // the reload after Continue unload every actor - see revive_holding)
    uint32_t players = coop_net_players(3.0);
    bool hold = revive_holding();
    entry_frame(c, pa);
    sign_frame(c, pinfo);
    for (int i = 0; i < FIGURES; i++) {  // (figures whose player left, went elsewhere or is silent: removed)
        if (fig[i].pid < 0) continue;
        CoopState r;
        double age = 0;
        bool here = false;
        if ((players >> fig[i].pid & 1) && !hold) {
            coop_net_view(fig[i].pid);
            here = coop_net_get_remote(&r, &age) && r.area == area && age < ENTRY_SILENT_S;
            coop_net_view(-1);
        }
        if (!here && entry_leaving(c, i, pinfo, p)) continue;  // (stays a moment for its effect: coop_entry.inc)
        if (!here) {
            entry_forget(i);
            pups_drop(c, i, pinfo);
            if (owned_alive(&fig[i].o, pinfo)) despawn_now(c, fig[i].o.actor);
            LOG("[coop] player %d: figure removed\n", fig[i].pid);
            memset(&fig[i], 0, sizeof fig[i]), fig[i].pid = -1;
        }
    }
    for (int pid = 0; pid < 32 && !hold; pid++) {
        if (!(players >> pid & 1)) continue;
        CoopState r;
        double age = 0;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&r, &age);
        coop_net_view(-1);
        if (!ok || r.area != area || age > ENTRY_SILENT_S || !isfinite(r.pos[0]) || !isfinite(r.pos[1]) || !isfinite(r.pos[2])) continue;
        int f = -1, free_slot = -1;
        for (int i = 0; i < FIGURES; i++) {
            if (fig[i].pid == pid) f = i;
            if (fig[i].pid < 0 && free_slot < 0 && i < figures_max()) free_slot = i;
        }
        if (f < 0) {
            if (free_slot < 0) continue;  // (more players than figures)
            f = free_slot, fig[f].pid = pid;
            LOG("[coop] player %d: in our area\n", pid);
        }
        if (!owned_alive(&fig[f].o, pinfo)) {
            pups_drop(c, f, pinfo);
            // (2026-11-28: after a death and Continue the game unloads every actor; made again each frame, ours kept
            // the reload from ending (60 ms a frame of creates, the game stuck). Gone within a second: wait 2 s.)
            if (fig[f].born && net_frames - fig[f].born < 30) {
                fig[f].retry_frame = net_frames + 60, fig[f].born = 0;
                static unsigned quick_logs;
                if (quick_logs++ < 8) LOG("[coop] player %d: figure gone within a second; next try in 2 s\n", pid);
            }
            // (nor more than one figure of a player a second: a sender switching its area would make ours create each frame)
            static uint32_t made_frame[32];
            if (net_frames < fig[f].retry_frame || !spawn_turn() || (made_frame[pid] && net_frames - made_frame[pid] < 30)) continue;
            made_frame[pid] = net_frames;
            owned_set(&fig[f].o, spawn_now(c, figure_actor(), r.pos), pinfo);
            if (!fig[f].o.actor) { fig[f].retry_frame = net_frames + 60; continue; }
            fig[f].born = net_frames;
            fig[f].avatar = !strcmp(figure_actor(), AVATAR_ACTOR);
            memset(fig[f].as, 0, sizeof fig[f].as), memset(fig[f].seq, 0, sizeof fig[f].seq), fig[f].idle = NULL;
            if (fig[f].avatar) show_body(c, fig[f].o.actor);
            entry_new(f, r.pos, p);
        }
        float vp[3];
        memcpy(vp, r.pos, sizeof vp);
        if (story_calm_hide(f, vp)) vp[1] -= STORY_PARK_M;  // (it is in the cutscene our Link is in)
        entry_place(f, &r, vp, pinfo, p);
        write_mtx(fig[f].o.actor + ACTOR_MTX, vp, r.yaw);
        write_mtx(fig[f].o.actor + ACTOR_MTX2, vp, r.yaw);
        memcpy(fig[f].pos, r.pos, sizeof fig[f].pos), fig[f].yaw = r.yaw;
        horse_frame(c, f, pinfo);
        mounts_frame(c, f, pinfo);
        bool resync = armor_frame(c, f, &r, pinfo);
        gear_frame(c, f, &r, pinfo);
        figure_animate(c, f, resync);
        avx_frame(c, f, pinfo);
        tint_frame(c, f, pinfo);  // (SAVAGEWIND_COOP_TINT=1: the tunic in the player's colour, coop_tint.inc)
        celem_avatar(c, f, &r);
        flame_frame(c, f, &r, pinfo);
        ragdoll_frame(c, f, pinfo);
        stasisfx_frame(c, f, pinfo);
        avsnd_frame(c, f, pinfo);
        entry_effect(c, f, pinfo);
    }
    evanim_frame(pinfo);  // (figures keep animating while an event holds our Link: coop_evanim.inc)
    ccol_frame(c, pinfo, p);         // (the other players' bodies, after the figures: coop_collide.inc)
    beast_frame(c), gyro_frame(c);
    switches_frame(c, pinfo), water_frame(c, pinfo);      // (after the figures: doors read their AS)
    objects_frame(c, pinfo, p), runes_frame(c, pinfo, p);
    sfoe_frame(c);
    arrows_frame(c, pinfo, p), shots_frame(c, pinfo, p);  // (after the figures: they are the targets)
    thrown_frame(c, pinfo, p);       // (thrown weapons and sword beams in flight: coop_thrown.inc)
    pvp_frame(c, pinfo, p);
    gbm_frame(c, pinfo, p), cel_frame(c, pinfo, p);       // (Guardian beams, elemental status: coop_beams.inc, coop_elem.inc)
    trees_frame(c, pinfo, p), grass_frame(c, pinfo), coopfire_frame(c, pinfo), gusts_frame(c, pinfo, p);
    tags_frame(pinfo);
    revive_frame(pinfo, p, area);
    arrive_frame(pinfo, p, area);
    map_frame(c, pinfo, area), marks_frame(c);  // (marks_frame: coop_marks.inc, shared map markers, off by default)
    if (net_frames % 300 == 0) {
        uint32_t sent = 0, received = 0;
        bool known = false;
        coop_net_stats(&sent, &received, &known);
        int nf = 0;
        for (int i = 0; i < FIGURES; i++) nf += fig[i].pid >= 0 && fig[i].o.actor;
        LOG("[coop] net: %s, id %d, players %#x, %d figure%s, sent %u, received %u, us at %.1f %.1f %.1f, "
            "co-op %.2f ms a frame (max %.2f)\n",
            coop_net_is_host() ? "host" : "guest", coop_net_my_id(), players, nf, nf == 1 ? "" : "s", sent, received,
            p[0], p[1], p[2], frame_ns / 300 / 1e6, frame_ns_max / 1e6);
        frame_ns = frame_ns_max = 0;
    }
}

static atomic_uint_fast64_t world_ns;  // when our Link was last in a world (0: not in this boot)
uint64_t rt_coop_world_ns(void) { return atomic_load_explicit(&world_ns, memory_order_relaxed); }
static atomic_bool save_loaded;  // our Link is in a world (a save is loaded), also without the network (the menu: Create room)
bool rt_coop_save_loaded(void) { return atomic_load_explicit(&save_loaded, memory_order_relaxed); }
// Another scene is being loaded (into a shrine, out of it...): the game still has our Link and his old place for a while, but he
// plays no AS any more. A figure made then kept the loading screen up for good (the S23 taken into a shrine the host was already
// in, 2026-12-01; the reference had the same). Out of the world from the first frame without an AS or in another area until the
// area has stayed the same for SCENE_SETTLE_NS with our Link playing one.
#define SCENE_SETTLE_NS 2500000000ull
static bool scene_loading(uint64_t pinfo) {
    static uint32_t area;
    static uint64_t since;
    uint64_t now = plat_now_ns(), pa = LD64(pinfo + PINFO_PLAYER);
    uint32_t a = local_area();
    const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    bool first = !area;
    if (a != area || !as[0]) {
        if (!first && now - since > SCENE_SETTLE_NS) LOG("[coop] scene: %s\n", a != area ? "another area" : "our Link plays nothing: a scene is loading");
        area = a, since = now;
    }
    return now - since < SCENE_SETTLE_NS;
}
// For the touch controls (ui/touch_controls.mm) and the HUD (hle/widescreen.c), with or without co-op, 1.9.0 only: what Link
// rides now (0 nothing, 1 a horse or another animal, 2 the Master Cycle), by the AS he plays, and whether he is inside a
// Divine Beast. Looked at every 8th game frame, only while an option that asks is on.
static _Atomic int play_ride;
static _Atomic bool play_beast;
int rt_ride_state(void) { return atomic_load_explicit(&play_ride, memory_order_relaxed); }
bool rt_in_beast(void) { return atomic_load_explicit(&play_beast, memory_order_relaxed); }
static bool play_state_wanted(void) {
#ifdef __ANDROID__
    return g_settings.touch_controls && (g_settings.touch_ride || g_settings.touch_minimap_top);
#else
    return false;
#endif
}
static void play_state_frame(Cpu *c, uint64_t pinfo) {  // (pinfo 0: not in the world)
    static unsigned n;
    static int last = -1;
    if (pinfo && n++ % 8) return;
    int ride = 0;
    bool beast = false;
    if (pinfo && play_state_wanted()) {
        uint64_t t = LD64(G(A_MAP_TYPE) + 8), pa = LD64(pinfo + PINFO_PLAYER);
        beast = in_window(t) && !strcmp((const char *)(uintptr_t)t, "MainFieldDungeon");
        if (in_window(pa)) {
            char as[64];
            enemy_as_name(c, pa, as, sizeof as);
            int k = horse_riding_as(as) ? MOUNT_HORSE : mount_riding_kind(as, true);
            ride = k < 0 ? 0 : k == MOUNT_CYCLE ? 2 : 1;
        }
    }
    atomic_store_explicit(&play_ride, ride, memory_order_relaxed);
    atomic_store_explicit(&play_beast, beast, memory_order_relaxed);
    if (ride * 2 + beast != last) last = ride * 2 + beast, LOG("[play] riding %d, in a Divine Beast %d\n", ride, beast);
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
    if (c) code_matches();  // (looked at before a cheat file changes the code)
    if (c && coop_net_on()) cheatvm_pause();
    else if (c) cheatvm_frame();  // (cheat files, runtime/cheatvm.c: any game version, solo only; nothing when none is on)
    bool on = spawn || coop_net_on(), cheats = !coop_net_on() && cheats_any();  // (cheats: coop_cheats.inc, solo only)
    if (!c || (!on && !cheats && !rt_coop_wanted() && !play_state_wanted()) || !code_matches()) return;
    float p[3];
    uint64_t pinfo = player_pos(p);
    bool world = pinfo && !scene_loading(pinfo);
    atomic_store_explicit(&save_loaded, world, memory_order_relaxed);
    play_state_frame(c, world ? pinfo : 0);
    if (cheats && world) cheats_frame(c, pinfo);
    else cheats_not_in_world();
    if (!on) return;
    if (!world) {  // (loading, or the title screen)
        revive_world_gone(), map_not_in_world(), tags_store(NULL, 0), enemies_not_in_world(), share_not_in_world(), horse_not_in_world();
        arrows_not_in_world(), shots_not_in_world(), cop_not_in_world(), objects_not_in_world(), runes_not_in_world();
        drops_not_in_world(), story_not_in_world(), avx_not_in_world(), gbm_not_in_world(), cel_not_in_world();
        trees_not_in_world(), grass_not_in_world(), cfire_not_in_world(), gusts_not_in_world();
        beast_not_in_world(), gyro_not_in_world(), weather_hold_not_in_world();
        stasisfoe_not_in_world(), flame_not_in_world(), pvp_not_in_world(), entry_not_in_world(), sign_not_in_world();
        at_not_in_world(), ragdoll_not_in_world(), stasisfx_not_in_world(), avsnd_not_in_world(), mounts_not_in_world(), evanim_not_in_world(), tint_not_in_world();
        ccol_park_all(c, pinfo), ccol_not_in_world();
        if (coop_net_on()) coop_net_set_hour(-1), (void)enemy_hp_pct();  // (ENEMYHP: the host's setting out from the title too)
        return;
    }
    atomic_store_explicit(&world_ns, plat_now_ns(), memory_order_relaxed);
    if (spawn) p0_frame(c, spawn, pinfo, p);
    if (coop_net_on()) {
        uint64_t t0 = plat_now_ns();
        net_frame(c, pinfo, p);
        uint64_t dt = plat_now_ns() - t0;
        frame_ns += dt;
        if (dt > frame_ns_max) frame_ns_max = dt;
    }
}

RT_ON_RESET(coop_reset) {
    atomic_store(&play_ride, 0), atomic_store(&play_beast, false);
    ccol_reset(), tgt_reset(), marks_reset();
    atomic_store(&world_ns, 0), atomic_store(&save_loaded, false);
    memset(&p0, 0, sizeof p0);
    memset(fig, 0, sizeof fig);
    for (int i = 0; i < FIGURES; i++) fig[i].pid = -1;
    equip_out = bone_mem = 0, memset(my_armor, 0, sizeof my_armor), memset(held, 0, sizeof held);
    create_mem = anim_mem = 0, code_ok = -1, net_frames = last_speed_frame = 0;
    memset(as_inst_last, 0, sizeof as_inst_last), memset(as_idx_last, 0, sizeof as_idx_last);
    looks_reset(), map_reset(), world_reset(), enemies_reset(), share_reset(), horse_reset(), arrows_reset(), shots_reset(), thrown_reset();
    switches_reset(), water_reset(), objects_reset(), runes_reset();
    drops_reset(), eweapon_reset(), story_reset(), avx_reset(), gbm_reset(), cel_reset();
    trees_reset(), grass_reset(), cfire_reset(), gusts_reset();
    beast_reset(), castle_reset(), gyro_reset(), lightning_reset();
    stasisfoe_reset(), flame_reset(), pvp_reset(), entry_reset(), memset(entry_gone_h, 0, sizeof entry_gone_h), sign_reset();
    at_reset(), ragdoll_reset(), stasisfx_reset(), avsnd_reset(), mounts_reset(), evanim_reset(), tint_reset();
    cheats_not_in_world();
}
