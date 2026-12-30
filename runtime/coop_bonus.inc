// Part of runtime/coop.c (included there before coop_share.inc, same translation unit): the bonus of a weapon, bow or shield (attack
// up, durability up, critical hit, long throw...) and its durability go along when it is shared: chests and placed weapons
// (coop_share.inc) and drops (coop_drops.inc). Without this the other player got a plain, new one.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/weaponbonus.inc (WEAPONBONUS, WEAPONLIFE). Not ported: its Shared inventory side (we have none) and
// the `coop bonus` dev command. The wire form (behind the name's NUL, ignored by older versions) is coop_net.c's coop_bonus_*.
// Different here: the new pouch entry is found by comparing the pouch before and after the add, not by the item table's base
// durability, which we do not read.
//
// Game facts (upstream's static analysis): a pouch entry keeps the bonus at +0x88 (kind) and +0x80 (amount), its durability in
// hundredths at +0x20. The add function A_POUCH_ADD calls A_POUCH_ADD_EX(mgr, name, count, NULL, NULL), whose last argument is a
// {kind, amount} pair. A durability bonus counts in whole points, but the add function sums it to the hundredths as it is: 35 + 12
// became 35.12. So the entry's durability is written again after the add: the sender's, or base + bonus from an older sender. A
// weapon lying in the world has the pair at +0xf98 / +0xf9c. Each copy then wears on its own. The Master Sword's durability
// recharges by itself: never shared.
// SAVAGEWIND_COOP_WEAPONBONUS=0: off (plain weapons, as before); SAVAGEWIND_COOP_WEAPONLIFE=0: the bonus only.
#define A_POUCH_MGR 0x7001e18570ull
#define A_POUCH_ADD 0x7000e81250ull
#define A_POUCH_ADD_EX 0x7000d94e88ull
#define POUCH_LIFE 0x20
#define POUCH_NAME 0x30
#define POUCH_BONUS_VALUE 0x80
#define POUCH_BONUS_KIND 0x88
#define ACTOR_BONUS_KIND 0xf98
#define ACTOR_BONUS_VALUE 0xf9c
#define BONUS_SNAP_MAX 96  // (20 weapons, 14 bows and 20 shields at most)
struct BonusSnap { int n; struct { uint64_t item; char name[48]; CoopBonus b; } e[BONUS_SNAP_MAX]; };  // every weapon in our pouch
static struct BonusSnap bonus_prev;  // (belongs to pouch_prev, coop_share.inc)
static uint64_t bonus_mem;           // guest scratch: the {kind, amount} pair (reset on reboot)
static uint64_t world_safestring(const char *text);                       // (coop_share.inc)
static bool pouch_life_set(Cpu *c, uint64_t item, int32_t life);          // (coop_dish.inc)

static bool bonus_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_WEAPONBONUS", &on); }
static bool bonus_life_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_WEAPONLIFE", &on); }
static bool bonus_weapon(const char *name) { return !strncmp(name, "Weapon_", 7); }
static bool bonus_same(const CoopBonus *a, const CoopBonus *b) { return a->kind == b->kind && a->value == b->value; }

static int bonus_take(const char *src, size_t cap, CoopBonus out[COOP_BONUS_MAX]) {  // (what came with an event's name)
    int n = bonus_on() ? coop_bonus_unpack(src, cap, out) : 0;
    if (!bonus_life_on()) {
        for (int i = 0; i < n; i++) out[i].life = 0;
        while (n && !out[n - 1].kind) n--;
    }
    return n;
}
// Every weapon of our pouch with its bonus and durability
static void bonus_snap(struct BonusSnap *s) {
    s->n = 0;
    uint64_t mgr = bonus_on() ? LD64(G(A_POUCH_MGR)) : 0;
    if (!in_window(mgr)) return;
    uint64_t head = mgr + 0x68, node = LD64(head + 8);
    for (int step = 0; step < 1000 && in_window(node) && node != head && s->n < BONUS_SNAP_MAX; step++, node = LD64(node + 8)) {
        uint64_t item = node - 8, np = LD64(item + POUCH_NAME);
        if (!in_window(np) || !bonus_weapon((const char *)(uintptr_t)np)) continue;
        CoopBonus b = {LD32(item + POUCH_BONUS_KIND), (int32_t)LD32(item + POUCH_BONUS_VALUE), 0};
        if (!coop_bonus_ok(&b)) b = (CoopBonus){0, 0, 0};
        snprintf(s->e[s->n].name, sizeof s->e[0].name, "%.47s", (const char *)(uintptr_t)np);
        int32_t life = (int32_t)LD32(item + POUCH_LIFE);
        if (bonus_life_on() && life > 0 && life <= COOP_BONUS_LIFE_MAX && strcmp(s->e[s->n].name, "Weapon_Sword_070")) b.life = life;
        s->e[s->n].item = item, s->e[s->n++].b = b;
    }
}
// The `name` weapons in a and not in b, those with a bonus first. Copies are paired one to one: first the same durability, then
// any with the same bonus (a weapon wears between two looks); plain ones only when their durability is known.
static int bonus_diff(const struct BonusSnap *a, const struct BonusSnap *b, const char *name, CoopBonus out[COOP_BONUS_MAX]) {
    bool used[BONUS_SNAP_MAX] = {false}, paired[BONUS_SNAP_MAX] = {false};
    int n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < a->n; i++) {
            if (paired[i] || strcmp(a->e[i].name, name)) continue;
            int j = 0;
            while (j < b->n && (used[j] || strcmp(b->e[j].name, name) || !bonus_same(&a->e[i].b, &b->e[j].b) ||
                                (!pass && a->e[i].b.life != b->e[j].b.life))) j++;
            if (j < b->n) used[j] = paired[i] = true;
        }
    for (int plain = 0; plain < 2; plain++)
        for (int i = 0; i < a->n && n < COOP_BONUS_MAX; i++)
            if (!paired[i] && !strcmp(a->e[i].name, name) && (a->e[i].b.kind ? 0 : 1) == plain && (!plain || a->e[i].b.life)) out[n++] = a->e[i].b;
    return n;
}
// What the weapon named in dst gained since bonus_prev goes behind that name, next to the ones already there
static void bonus_note_gain(char *dst, size_t cap, const struct BonusSnap *now) {
    if (!bonus_on() || !bonus_weapon(dst)) return;
    CoopBonus all[2 * COOP_BONUS_MAX];
    int n = bonus_take(dst, cap, all), got = bonus_diff(now, &bonus_prev, dst, all + n);
    if (got) coop_bonus_pack(dst, cap, all, n + got);
}
// Our `name` weapons as they are now into the "before" snapshot (a received one is not ours to send back)
static void bonus_sync(const char *name) {
    if (!bonus_on() || !bonus_weapon(name)) return;
    static struct BonusSnap cur;
    bonus_snap(&cur);
    int n = 0;
    for (int i = 0; i < bonus_prev.n; i++)
        if (strcmp(bonus_prev.e[i].name, name)) bonus_prev.e[n++] = bonus_prev.e[i];
    for (int i = 0; i < cur.n && n < BONUS_SNAP_MAX; i++)
        if (!strcmp(cur.e[i].name, name)) bonus_prev.e[n++] = cur.e[i];
    bonus_prev.n = n;
}

// ---- a weapon lying in the world (its durability travels in CoopDrop.life)
static bool bonus_actor_get(uint64_t a, const char *name, CoopBonus *b) {
    if (!bonus_on() || !bonus_weapon(name) || !in_window(a)) return false;
    *b = (CoopBonus){LD32(a + ACTOR_BONUS_KIND), (int32_t)LD32(a + ACTOR_BONUS_VALUE), 0};
    return coop_bonus_ok(b);
}
static void bonus_actor_set(uint64_t a, const CoopBonus *b) {
    CoopBonus now = {LD32(a + ACTOR_BONUS_KIND), (int32_t)LD32(a + ACTOR_BONUS_VALUE), 0};
    if ((now.kind || now.value) && !coop_bonus_ok(&now)) return;  // (not what we expect there: left alone)
    ST32(a + ACTOR_BONUS_KIND, b->kind), ST32(a + ACTOR_BONUS_VALUE, (uint32_t)b->value);
}

// `count` of `name` into our pouch, the first n as described
static void pouch_add(Cpu *c, const char *name, int count, const CoopBonus *b, int n) {
    static int code_ok = -1;  // (first instructions as 1.9.0 has them)
    if (code_ok < 0) {
        code_ok = LD32(G(A_POUCH_ADD_EX)) == 0xd10283ffu && LD32(G(A_POUCH_ADD_EX) + 4) == 0xa9047bfdu;
        if (!code_ok) LOG("[coop] bonus: 1.9.0's code differs: plain weapons\n");
    }
    uint64_t mgr = LD64(G(A_POUCH_MGR));
    if (n && !bonus_mem) bonus_mem = (uint64_t)(uintptr_t)hle_alloc(16);
    if (!code_ok || !bonus_mem || !in_window(mgr)) n = 0;
    for (int i = 0; i < n && count > 0; i++, count--) {
        static struct BonusSnap was, is;
        uint64_t s = world_safestring(name), made = 0;
        if (!s) return;
        bonus_snap(&was);
        ST32(bonus_mem, b[i].kind), ST32(bonus_mem + 4, (uint32_t)b[i].value);
        Cpu saved = *c;
        c->x[0] = mgr, c->x[1] = s, c->x[2] = 1, c->x[3] = 0, c->x[4] = b[i].kind ? bonus_mem : 0;
        guest_call(c, G(A_POUCH_ADD_EX));
        *c = saved;
        bonus_snap(&is);
        for (int k = 0; k < is.n && !made; k++) {
            int j = 0;
            while (j < was.n && was.e[j].item != is.e[k].item) j++;
            if (j == was.n && !strcmp(is.e[k].name, name) && bonus_same(&is.e[k].b, &b[i])) made = is.e[k].item;
        }
        // (no new entry: the pouch is full, see give_shared_item)
        int32_t has = made ? (int32_t)LD32(made + POUCH_LIFE) : 0, extra = b[i].kind & 2 ? b[i].value : 0;
        int32_t want = b[i].life > 0 ? b[i].life : has - extra + extra * 100;
        if (made && bonus_life_on() && has > extra && extra <= 100000 && want != has && strcmp(name, "Weapon_Sword_070") &&
            !pouch_life_set(c, made, want)) want = has;
        LOG("[coop] bonus: %s kind %08x amount %d, durability %d -> %d%s\n", name, b[i].kind, b[i].value, has, made ? want : 0,
            made ? "" : " (no new entry: pouch full?)");
    }
    uint64_t s = count > 0 ? world_safestring(name) : 0;
    if (!s) return;
    Cpu saved = *c;
    c->x[0] = s, c->x[1] = (uint64_t)(uint32_t)count;
    guest_call(c, G(A_POUCH_ADD));
    *c = saved;
}
