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
// P2: the other player's Link (Dm_CoopLinkE, runtime/coop_overlay.c builds it from the player's files at boot).
// Animation: 0x700149f250(AS controller = actor+0x560, SafeString *name, slot, layer, 1) with s0 = s1 = -1 plays an
// AS of the actor's list by name (what the AI's play helper does). Link's model hides material groups until the
// player code shows them: 0x700126ba4c(*(0x7001d66c98), model = *(actor+0x4e0), 0, 1) shows them all.
#define A_PLAY_AS 0x700149f250ull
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
#define HAIR_ARMOR "Armor_Default_Head"  // (no head armor: Link's hair is this "armor", not part of his body model)

// The first instructions of the functions, as in 1.9.0: nothing is called when the code differs
static const struct { uint64_t addr; uint32_t word; } expect[] = {
    {A_CREATE_NOW, 0xa9be7bfd},    // stp x29, x30, [sp, #-0x20]!
    {A_PARAMS_INIT, 0x52801882},   // mov w2, #0xc4
    {A_PARAMS_ADD, 0x79c00408},    // ldrsh w8, [x0, #2]
    {A_DELETE_ACTOR, 0xa9bb7bfd},  // stp x29, x30, [sp, #-0x50]!
    {A_PLAY_AS, 0xf9406c08},       // ldr x8, [x0, #0xd8]
    {A_MATERIAL_GROUPS, 0xb9403828},  // ldr w8, [x1, #0x38]
    {A_EQUIP_GET, 0xa9bd7bfd},     // stp x29, x30, [sp, #-0x30]!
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

// ---- P2: the AS (animation) each slot / layer plays, sent by name index; the figure plays the same by name.
// The index table is the player's AS list names sorted (coop/overlay/coop_astree.txt: both phones build it the same
// way from the same game version's files); 0 = none.
#define OVERLAY_DIR "coop/overlay"
static char *as_data, *str_data, *armor_data;
static const char *armor_names[1024];
static int armor_count;
static const char *as_names[COOP_AS_NAME_COUNT], *as_strings[COOP_AS_STRING_COUNT];
static int as_count, str_count;

bool rt_coop_wanted(void) {
    const char *port = getenv("SAVAGEWIND_COOP_PORT"), *peer = getenv("SAVAGEWIND_COOP_PEER");
    const char *ov = getenv("LARECOMP_COOP_OVERLAY");
    return ((port && *port) || (peer && *peer)) && !(ov && !strcmp(ov, "0"));
}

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

static void astree_send(uint64_t pinfo) {
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(pa) || !astree_names_load()) return;
    CoopAsTree t;
    memset(&t, 0, sizeof t);
    if (!getenv("LARECOMP_COOP_NO_ASIN")) asin_read(pa, &t);
    for (int i = 0; i < AS_N; i++) {
        uint64_t rec = as_layer_rec(pa, i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
        uint64_t inst = rec ? LD64(rec + 0x18) : 0;
        uint16_t idx = (uint16_t)as_index(as_layer_name(rec));
        if (idx && idx == as_idx_last[i] && inst && as_inst_last[i] && inst != as_inst_last[i]) as_seq[i]++;  // (again)
        as_idx_last[i] = idx, as_inst_last[i] = inst;
        t.as[i] = idx, t.seq[i] = as_seq[i];
    }
    coop_net_set_astree(&t);
}

static uint64_t anim_mem;  // guest SafeString + name for A_PLAY_AS (the game copies the name)
static void play_as(Cpu *c, uint64_t actor, const char *name, int slot, int layer) {
    uint64_t as = LD64(actor + ACTOR_AS);
    size_t n = strlen(name);
    if (!in_window(as) || n >= 0xc0) return;
    if (!anim_mem) anim_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    if (!anim_mem) return;
    memcpy((void *)(uintptr_t)(anim_mem + 0x40), name, n + 1);
    ST64(anim_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(anim_mem + 8, anim_mem + 0x40);
    Cpu saved = *c;
    float m1 = -1.0f;
    memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
    memcpy(&c->v[0], &m1, 4), memcpy(&c->v[1], &m1, 4);
    c->x[0] = as, c->x[1] = anim_mem, c->x[2] = (uint64_t)slot, c->x[3] = (uint64_t)layer, c->x[4] = 1;
    guest_call(c, G(A_PLAY_AS));
    *c = saved;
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

// The puppet for an armor name ("" when the overlay has none)
static void armor_puppet(const char *armor, char out[48]) {
    out[0] = 0;
    if (!armor[0]) return;
    char p[48];
    snprintf(p, sizeof p, "Dm_CoopA_%.31s", armor);
    int lo = 0, hi = armor_count - 1;  // (no empty entry first in this table)
    while (lo <= hi) {
        int mid = (lo + hi) / 2, r = strcmp(p, armor_names[mid]);
        if (!r) { memcpy(out, p, sizeof p); return; }
        if (r < 0) hi = mid - 1;
        else lo = mid + 1;
    }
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
static struct {
    int pid;  // the player it stands for (-1: free)
    Owned o;
    uint64_t retry_frame;
    float pos[3], yaw;
    bool avatar;        // (Dm_CoopLinkE, not the stand-in)
    Pup pup[COOP_ARMOR_SLOTS];
    uint16_t as[AS_N];  // what it was told to play, per slot / layer
    uint8_t seq[AS_N];
} fig[FIGURES];
static uint64_t net_frames, last_speed_frame;
static float last_pos[3];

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

static void pups_drop(Cpu *c, int f, uint64_t pinfo) {
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        if (owned_alive(&fig[f].pup[i].o, pinfo)) despawn_now(c, fig[f].pup[i].o.actor);
        memset(&fig[f].pup[i], 0, sizeof fig[f].pup[i]);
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
            if (!want[0] || net_frames < p->retry_frame) continue;
            owned_set(&p->o, spawn_now(c, want, fig[f].pos), pinfo);
            if (!p->o.actor) { p->retry_frame = net_frames + 60; continue; }
            memcpy(p->name, want, sizeof want);
        }
        if (++p->frames == 6) ready = changed = true;  // (its AS controller and model are up by then)
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX), (void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX), 48);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX2), (void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX2), 48);
    }
    if (changed) outfit_apply(c, f);
    return ready;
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
    bool asin = !getenv("LARECOMP_COOP_NO_ASIN");
    if (asin) asin_write(fig[f].o.actor, &t);
    for (int k = 0; k < COOP_ARMOR_SLOTS; k++)
        if (asin && fig[f].pup[k].o.actor && fig[f].pup[k].frames >= 6) asin_write(fig[f].pup[k].o.actor, &t);
    for (int i = 0; i < AS_N; i++) {
        uint16_t idx = t.as[i];
        if (idx >= as_count || (idx == fig[f].as[i] && t.seq[i] == fig[f].seq[i])) continue;
        fig[f].as[i] = idx, fig[f].seq[i] = t.seq[i];
        if (!idx) continue;
        play_as(c, fig[f].o.actor, as_names[idx], i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
        for (int k = 0; k < COOP_ARMOR_SLOTS; k++)
            if (fig[f].pup[k].o.actor && fig[f].pup[k].frames >= 6)
                play_as(c, fig[f].pup[k].o.actor, as_names[idx], i / COOP_AS_LAYERS, i % COOP_AS_LAYERS);
    }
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
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (net_frames % 15 == 1 && in_window(pa) && !getenv("LARECOMP_COOP_NO_ARMOR")) armor_read(c, pa);
    memcpy(s.armor, my_armor, sizeof s.armor);
    coop_net_set_local(&s);
    astree_send(pinfo);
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
            pups_drop(c, i, pinfo);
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
            pups_drop(c, f, pinfo);
            if (net_frames < fig[f].retry_frame) continue;
            owned_set(&fig[f].o, spawn_now(c, figure_actor(), r.pos), pinfo);
            if (!fig[f].o.actor) { fig[f].retry_frame = net_frames + 60; continue; }
            fig[f].avatar = !strcmp(figure_actor(), AVATAR_ACTOR);
            memset(fig[f].as, 0, sizeof fig[f].as), memset(fig[f].seq, 0, sizeof fig[f].seq);
            if (fig[f].avatar) show_body(c, fig[f].o.actor);
        }
        write_mtx(fig[f].o.actor + ACTOR_MTX, r.pos, r.yaw);
        write_mtx(fig[f].o.actor + ACTOR_MTX2, r.pos, r.yaw);
        memcpy(fig[f].pos, r.pos, sizeof fig[f].pos), fig[f].yaw = r.yaw;
        bool resync = armor_frame(c, f, &r, pinfo);
        figure_animate(c, f, resync);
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
    equip_out = 0, memset(my_armor, 0, sizeof my_armor);
    create_mem = anim_mem = 0, code_ok = -1, net_frames = last_speed_frame = 0;
    memset(as_inst_last, 0, sizeof as_inst_last), memset(as_idx_last, 0, sizeof as_idx_last);
}
