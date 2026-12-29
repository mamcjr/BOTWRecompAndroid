// Part of runtime/coop.c (included there, same translation unit; after coop_enemies.inc and coop_switches.inc): campfires,
// cooking pots, firewood bundles and torch stands lit / put out in one game are lit / put out in the others too; grass set on
// fire in one game burns at the same spot in the others.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/fire.inc (fire_*, part 1) and runtime/coop/grassfire.inc (gf_*). Not ported: the `coop fire` /
// `coop grassfire` dev commands, and part 2 of fire.inc, the flame of a burning weapon in a hand (COOP_FLAG_BURNING /
// COOP_FLAG_BLUE_FIRE: a flame effect on the weapon puppet and the torch-contact lighting): it needs the weapon puppet's effect
// set (ELink) and the sender's chemical state of its own weapon, which the avatar here does not have (coop_avatar.inc leaves the
// weapon-puppet effects out too).
// Wire: COOP_EV_FIRE 27 (CoopFire) and COOP_EV_GRASSFIRE 28 (CoopGrassFire), coop_net.h, validated there by coop_fire_ok /
// coop_grassfire_ok; reliable world events, so the host relays them to every other world player: up to 4 players.
//
// Fire objects (SAVAGEWIND_COOP_FIRE=0: off). Every one of these actors has a chemical component (actor vfunc +0x308, like the
// puzzle torches of coop_switches.inc, which are left to it): FireWood / SignalFireWood (AI FireWood), FireWoodFromBundle (what a
// lit bundle turns into), Obj_FireWoodBundle, Item_CookSet* (the pot's fire is its own chemical), FidObj / FldObj / TwnObj torch
// stands, and the 47 blue-flame lanterns on the way to the two labs, 18 in Hateno and 29 in Akkala
// (SAVAGEWIND_COOP_FIRELANTERN=0: not these; see cfire_lantern).
// The chemical's element state: byte +0xc0 (current) / +0xc1 (requested), 2 = fire; extinguish 0x70010f1f44 acts when one
// of them is 2; ignite 0x70010f1ab4(chm, blue, 2, 0, 1, 0) lights a burnable chemical (bit 0 of *(chm+0x20)+0x1f0).
// A fire object whose state changes in our game by itself (flint, a fire arrow, a torch, rain, wind...) is sent (map HashId, or
// the position for run-time ones); the other games light / put out their own copy with the same calls, at any distance: an event
// for an object that is not loaded there waits (15 min; a run-time one 60 s) and is applied when it loads (each event once, then
// each game's fire lives on its own: a fire put out by rain in one game is sent as such). First sight of an object (a load) is
// never sent, nor a change in its first 15 s (campfires that light themselves on load), nor one within 2.5 s of applying theirs.
//
// Grass fire (SAVAGEWIND_COOP_GRASSFIRE=0: off). Not actors: the chemical system keeps a grid of 1.5 m terrain cells around the
// player (128 x 128 pointer slots at mgr+8, origin cell mgr+0x22c40 / 44, active cells: count +0x20008, capacity +0x2000c, array
// +0x20010; mgr = *(*(*(ChemicalMgr+0x360)+0x138)+0x30), ChemicalMgr = *(0x7001e57bd8)). A cell: +8 flags (bit 0 live), +0xc centre,
// +0x18 / +0x1c absolute cell, +0x30 fire level (1 burning, 2 burnt); its update makes a burning cell heat its neighbours: that is
// the spread. A cell that starts burning with no burning / burnt cell of ours (or one another player sent) within 3 cells in the
// last 30 s is a new fire ("seed"), sent with its position (4 a second at most); the receiver creates and heats the 3 x 3 cells
// there with the game's own calls (retried 6 s while that spot is outside its grid), and the cells it lights count as known fire,
// so nothing echoes back. Each game's grass fire hurts only that game's own Link.
// Only polling and guest calls, no function hooks: the same in Recompiled and Native mode. The code is checked word by word
// (1.9.0 only); every game pointer is checked with in_window and dropped on a load / area change (cop_gate's generation).
#define CFIRE_A_IGNITE 0x70010f1ab4ull
#define CFIRE_A_EXTINGUISH 0x70010f1f44ull
#define CGF_A_CHM_MGR 0x7001e57bd8ull
#define CGF_A_TOUCH 0x70013a2648ull    // (mgr, const u32 rel[2]): create / refresh the cell
#define CGF_A_CELL 0x70013a1648ull     // (mgr, const u32 rel[2]) -> cell or 0
#define CGF_A_HEAT 0x70013a3800ull     // (s0 heat, cell, w1 flag): fire level += heat (max 1)
#define CGF_A_FIELD_OK 0x7001491f40ull // (*(mgr+0x22c28)) -> bit 0: the field may burn now
#define CFIRE_MAX 96
#define CFIRE_PEND 32
#define CFIRE_SCAN_NS 500000000ull
#define CFIRE_NEAR_M 2.5f
#define CFIRE_ECHO_NS 2500000000ull
#define CFIRE_SETTLE_NS 15000000000ull
#define CFIRE_WAIT_NS 900000000000ull
#define CFIRE_WAIT_RT_NS 60000000000ull
#define CGF_CELL_M 1.5f
#define CGF_REC 8192  // (power of two)
#define CGF_PEND 16
#define CGF_NEAR 3
#define CGF_KEEP_NS 30000000000ull
#define CGF_SCAN_NS 100000000ull
#define CGF_WAIT_NS 6000000000ull
#define CGF_SEND_MAX 4
#define CGF_CELLS_MAX 4096  // active cells looked at in one scan

static int cfire_c = -1, cgf_c = -1;
static bool cfire_on(void) { return cop_on("SAVAGEWIND_COOP_FIRE", &cfire_c); }
static bool cgf_on(void) { return cop_on("SAVAGEWIND_COOP_GRASSFIRE", &cgf_c); }
static bool cfire_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CFIRE_A_IGNITE)) == 0xa9bb7bfdu && LD32(G(CFIRE_A_EXTINGUISH)) == 0xa9be7bfdu;
        if (!ok) LOG("[coop] fire: 1.9.0's code differs: off\n");
    }
    return ok > 0;
}
static bool cgf_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CGF_A_TOUCH)) == 0xa9bd7bfdu && LD32(G(CGF_A_CELL)) == 0xb9400028u && LD32(G(CGF_A_HEAT)) == 0x39402008u &&
             LD32(G(CGF_A_FIELD_OK)) == 0x39402008u;
        if (!ok) LOG("[coop] grassfire: 1.9.0's code differs: off\n");
    }
    return ok > 0;
}
static bool cfire_fn_ok(uint64_t fn) { return fn >= G(0x7000000000ull) && fn < G(0x7003000000ull); }

// ---- fire objects
// The blue-flame lanterns of Hateno and Akkala: each keeps its light in a saved flag, "MainField_TwnObj_AncientCandlePoleRoofOff_A_01_" and its
// HashId. One lit by another player gets its flag here at once, so it is lit here too when it loads, however far away we are now.
// (The game draws a lantern whose flag is set as lit, but its chemical only burns once Link is a few metres away: that is the
// save's light, not the player's, and is not sent.)
#define CFIRE_LANTERN_FLAG "MainField_TwnObj_AncientCandlePoleRoofOff_A_01_%u"
static int cfire_lantern_c = -1;
static bool cfire_lantern(const char *n) { return strstr(n, "AncientCandlePole") && cop_on("SAVAGEWIND_COOP_FIRELANTERN", &cfire_lantern_c); }
static bool cfire_lantern_saved(uint32_t hash) {
    char flag[80];
    snprintf(flag, sizeof flag, CFIRE_LANTERN_FLAG, hash);
    return gdt_get_bool(flag) == 1;
}
static bool cfire_name(const char *n) {
    if (csw_is_torch(n) || !strncmp(n, "Dm_", 3) || !strncmp(n, "Weapon_", 7) || strstr(n, "Die") || strstr(n, "AreaTag") ||
        strstr(n, "_Far")) return false;  // (_Far: the distant copy, never the real fire)
    if (strstr(n, "FireWood") || !strncmp(n, "Item_CookSet", 12) || cfire_lantern(n)) return true;
    return (!strncmp(n, "FidObj_", 7) || !strncmp(n, "FldObj_", 7) || !strncmp(n, "TwnObj_", 7)) && strstr(n, "Torch");
}
static int cfire_want(const char *n) { return cfire_name(n) ? 0 : -1; }
static struct CFire {
    uint64_t actor, unit;
    uint32_t unit_id, hash;
    char name[48];
    float pos[3];
    bool on, seen, blue, saved;  // (saved: a lantern whose flag was set at the last scan)
    uint64_t found_ns, injected_ns;
} cfires[CFIRE_MAX];
static int cfire_n;
static struct { uint32_t hash, area; float pos[3]; bool want, blue, flag_done; uint8_t tries; uint64_t until_ns, try_ns; } cfire_pend[CFIRE_PEND];
static uint64_t cfire_area_since, cfire_next_ns;
static uint32_t cfire_gen;
static Cpu *cfire_cur;

static uint64_t cfire_chem(Cpu *c, uint64_t a) {
    uint64_t vt = LD64(a), fn = in_window(vt) && in_window(vt + 0x310) ? LD64(vt + 0x308) : 0;
    if (!cfire_fn_ok(fn)) return 0;
    Cpu saved = *c;
    c->x[0] = a;
    guest_call(c, fn);
    uint64_t chm = c->x[0];
    *c = saved;
    return in_window(chm) && in_window(chm + 0x198) ? chm : 0;
}
static bool cfire_burning(uint64_t chm) { return chm && (LD8(chm + 0xc0) == 2 || LD8(chm + 0xc1) == 2); }
static bool cfire_blue(uint64_t chm) { return chm && (LD32(chm + 0xc) & (1u << 20)); }  // (its state word: the blue flame's effects)
static bool cfire_alive(const struct CFire *f) { return cop_alive(f->actor, f->unit, f->unit_id) && in_window(f->actor + 0x1000); }
// Light (on) / put out our copy with the game's own chemical calls; false: it has no chemical / is not burnable
static bool cfire_set(Cpu *c, uint64_t chm, bool on, bool blue) {
    if (!chm) return false;
    Cpu saved = *c;
    if (on) {
        uint64_t p = LD64(chm + 0x20);
        if (!in_window(p) || !in_window(p + 0x1f8) || !(LD32(p + 0x1f0) & 1) || (LD8(chm + 0xbe) & 1)) return false;
        c->x[0] = chm, c->x[1] = blue || (LD32(p + 0x1f0) & (1u << 21)) != 0;  // (the native blue-fire input)
        c->x[2] = 2, c->x[3] = 0, c->x[4] = 1, c->x[5] = 0;
        guest_call(c, G(CFIRE_A_IGNITE));
    } else {
        c->x[0] = chm;
        guest_call(c, G(CFIRE_A_EXTINGUISH));
    }
    *c = saved;
    return true;
}
static void cfire_seen(uint64_t a, const char *name) {
    Cpu *c = cfire_cur;
    uint32_t uid = LD32(a + PROC_ID);
    for (int i = 0; i < cfire_n; i++)
        if (cfires[i].actor == a && cfires[i].unit_id == uid) { cfires[i].seen = true; return; }
    if (cfire_n == CFIRE_MAX || !in_window(a + 0x1000)) return;
    uint64_t chm = cfire_chem(c, a), now = plat_now_ns();
    struct CFire *f = &cfires[cfire_n++];
    memset(f, 0, sizeof *f);
    f->actor = a, f->unit = LD64(a + PROC_UNIT), f->unit_id = uid, f->hash = actor_hash(c, a), f->seen = true;
    snprintf(f->name, sizeof f->name, "%s", name);
    f->pos[0] = cop_f(a + ACTOR_MTX + 12), f->pos[1] = cop_f(a + ACTOR_MTX + 28), f->pos[2] = cop_f(a + ACTOR_MTX + 44);
    f->on = cfire_burning(chm), f->blue = f->on && cfire_blue(chm);
    f->saved = cfire_lantern(name) && cfire_lantern_saved(f->hash);
    f->found_ns = now;
    // A run-time fire (no HashId) already burning when it appears is a bundle that was just lit here (it becomes
    // FireWoodFromBundle) - unless we lit it for another player (an event near it is pending / just applied).
    if (f->on && !f->hash && strstr(name, "FromBundle") && now - cfire_area_since > 5000000000ull) {
        bool theirs = false;
        for (int k = 0; k < CFIRE_PEND; k++) {
            float dx = cfire_pend[k].pos[0] - f->pos[0], dy = cfire_pend[k].pos[1] - f->pos[1], dz = cfire_pend[k].pos[2] - f->pos[2];
            theirs |= cfire_pend[k].until_ns && dx * dx + dy * dy + dz * dz < 25.0f;
        }
        if (!theirs) f->found_ns = 0;  // (cfire_scan sends it)
        else f->injected_ns = now;
    }
}
static void cfire_send(struct CFire *f, uint32_t area) {
    CoopFire e;
    memset(&e, 0, sizeof e);
    e.hash = f->hash, e.area = area, e.on = f->on;
    if (f->on && f->blue && cfire_lantern(f->name)) e.flags = COOP_FIRE_BLUE;  // (only these: an older phone refuses the flag)
    memcpy(e.pos, f->pos, 12);
    bool ok = coop_fire_ok(&e) && coop_net_send_event(COOP_EV_FIRE, &e, sizeof e);
    LOG("[coop] fire: %s %u %s here at %.1f %.1f %.1f: %s\n", f->name, f->hash, f->on ? (f->blue ? "lit (blue)" : "lit") : "put out", f->pos[0], f->pos[1], f->pos[2],
        ok ? "sent" : "NOT sent (no peer / queue full)");
}
static struct CFire *cfire_match(uint32_t hash, const float pos[3]) {
    struct CFire *best = NULL;
    float bd = CFIRE_NEAR_M * CFIRE_NEAR_M;
    for (int i = 0; i < cfire_n; i++) {
        struct CFire *f = &cfires[i];
        if (!cfire_alive(f)) continue;
        if (hash) {
            if (f->hash == hash) return f;
            continue;
        }
        float dx = f->pos[0] - pos[0], dy = f->pos[1] - pos[1], dz = f->pos[2] - pos[2], d = dx * dx + dy * dy + dz * dz;
        if (d < bd) bd = d, best = f;
    }
    return best;
}
static void cfire_pending(Cpu *c, uint32_t here, uint64_t now) {
    for (int k = 0; k < CFIRE_PEND; k++) {
        if (!cfire_pend[k].until_ns) continue;
        if (now > cfire_pend[k].until_ns) {
            LOG("[coop] fire: %u (another player's) never matched here; dropped\n", cfire_pend[k].hash);
            cfire_pend[k].until_ns = 0;
            continue;
        }
        if (cfire_pend[k].area != here) continue;
        if (cfire_pend[k].want && cfire_pend[k].blue && cfire_pend[k].hash && !cfire_pend[k].flag_done) {
            char flag[80];
            snprintf(flag, sizeof flag, CFIRE_LANTERN_FLAG, cfire_pend[k].hash);
            cfire_pend[k].flag_done = true;
            if (cop_on("SAVAGEWIND_COOP_FIRELANTERN", &cfire_lantern_c) && gdt_get_bool(flag) == 0)  // (-1: not one of them)
                LOG("[coop] fire: lantern %u lit by another player: its saved flag %s\n", cfire_pend[k].hash,
                    gdt_set_bool(c, flag, true) ? "set here" : "REFUSED");
        }
        struct CFire *f = cfire_match(cfire_pend[k].hash, cfire_pend[k].pos);
        if (!f) continue;
        bool cur = cfire_burning(cfire_chem(c, f->actor));
        if (cur == cfire_pend[k].want) {
            LOG("[coop] fire: %s %u %s here too\n", f->name, f->hash, cur ? "lit" : "out");
            f->on = cur, f->injected_ns = now;
            cfire_pend[k].until_ns = 0;
            continue;
        }
        if (now - cfire_pend[k].try_ns < 1000000000ull) continue;
        if (cfire_pend[k].tries >= 4) {
            LOG("[coop] fire: %s %u still %s here after %d tries; giving up\n", f->name, f->hash, cur ? "lit" : "out", cfire_pend[k].tries);
            cfire_pend[k].until_ns = 0;
            continue;
        }
        cfire_pend[k].tries++, cfire_pend[k].try_ns = now;
        f->injected_ns = now;
        bool ok = cfire_set(c, cfire_chem(c, f->actor), cfire_pend[k].want, cfire_pend[k].blue);
        LOG("[coop] fire: %s %u: another player's fire %s here%s\n", f->name, f->hash,
            cfire_pend[k].want ? (cfire_pend[k].blue ? "lit (blue)" : "lit") : "put out",
            ok ? "" : " (FAILED: no burnable chemical)");
        if (!ok) cfire_pend[k].until_ns = 0;
    }
}
static void cfire_scan(Cpu *c, uint32_t here, uint64_t now) {
    if (now < cfire_next_ns) return;
    cfire_next_ns = now + CFIRE_SCAN_NS;
    for (int i = 0; i < cfire_n; i++) cfires[i].seen = false;
    cfire_cur = c;
    cop_walk(c, cfire_want, cfire_seen);
    for (int i = 0; i < cfire_n; i++) {
        struct CFire *f = &cfires[i];
        if (!f->seen || !cfire_alive(f)) { cfires[i--] = cfires[--cfire_n]; continue; }
        if (!f->found_ns) {  // (a run-time fire lit here: cfire_seen)
            f->found_ns = now;
            cfire_send(f, here);
            continue;
        }
        uint64_t chm = cfire_chem(c, f->actor);
        if (!chm) continue;
        bool cur = cfire_burning(chm), blue = cur && cfire_blue(chm), saved = f->saved;
        f->saved = cfire_lantern(f->name) && cfire_lantern_saved(f->hash);
        if (cur == f->on && (blue == f->blue || !cfire_lantern(f->name))) continue;  // (a lantern's colour can come a scan later)
        f->on = cur, f->blue = blue;
        bool ours = now - f->injected_ns > CFIRE_ECHO_NS && now - f->found_ns > CFIRE_SETTLE_NS && !(cur && saved);
        LOG("[coop] fire: %s %u now %s%s\n", f->name, f->hash, cur ? (blue ? "burning blue" : "burning") : "out", ours ? " (here)" : "");
        if (ours) cfire_send(f, here);
    }
    cfire_pending(c, here, now);
}

// ---- grass fire
// Cells we know burned (ours and theirs): a hash set of absolute cells with the time first seen burning (expired entries are
// reused on insert and skipped on lookup)
static struct { int32_t gx, gz; uint64_t t; } cgf_rec[CGF_REC];
static struct { float pos[3]; uint32_t area; uint64_t until_ns, try_ns; int tries; } cgf_pend[CGF_PEND];
static uint64_t cgf_buf;  // guest scratch: the rel cell argument
static uint64_t cgf_next_ns, cgf_sec_ns;
static int cgf_sent_sec;

static uint64_t cgf_mgr(void) {
    uint64_t chm = LD64(G(CGF_A_CHM_MGR));
    if (!in_window(chm) || !in_window(chm + 0xa60) || !(LD8(chm + 0xa58) & 2)) return 0;
    uint64_t a = LD64(chm + 0x360);
    if (!in_window(a) || !in_window(a + 0x140)) return 0;
    uint64_t h = LD64(a + 0x138);
    if (!in_window(h) || !in_window(h + 0x38)) return 0;
    uint64_t m = LD64(h + 0x30);
    if (!in_window(m) || !in_window(m + 0x22c50) || !in_window(LD64(m + 0x22c28)) || !in_window(LD64(m + 0x22c30))) return 0;
    return m;
}
static int32_t cgf_cell_of(float v) { return (int32_t)floorf(v / CGF_CELL_M); }
static uint32_t cgf_slot(int32_t gx, int32_t gz) { return ((uint32_t)gx * 73856093u ^ (uint32_t)gz * 19349663u) & (CGF_REC - 1); }
// When this cell was first seen burning (0: not known / expired)
static uint64_t cgf_seen(int32_t gx, int32_t gz, uint64_t now) {
    for (uint32_t i = cgf_slot(gx, gz), k = 0; k < CGF_REC; i = (i + 1) & (CGF_REC - 1), k++) {
        if (!cgf_rec[i].t) return 0;  // (never used: the end of the chain)
        if (cgf_rec[i].gx == gx && cgf_rec[i].gz == gz) return now - cgf_rec[i].t <= CGF_KEEP_NS ? cgf_rec[i].t : 0;
    }
    return 0;
}
static uint64_t cgf_last_ns;
static void cgf_remember(int32_t gx, int32_t gz, uint64_t now) {
    cgf_last_ns = now;
    uint32_t free_at = CGF_REC;
    for (uint32_t i = cgf_slot(gx, gz), k = 0; k < CGF_REC; i = (i + 1) & (CGF_REC - 1), k++) {
        if (cgf_rec[i].t && cgf_rec[i].gx == gx && cgf_rec[i].gz == gz) { cgf_rec[i].t = now; return; }
        if (free_at == CGF_REC && (!cgf_rec[i].t || now - cgf_rec[i].t > CGF_KEEP_NS)) free_at = i;
        if (!cgf_rec[i].t) break;
    }
    if (free_at == CGF_REC) return;  // (full of live fire: then nothing more is sent, which is the safe side)
    cgf_rec[free_at].gx = gx, cgf_rec[free_at].gz = gz, cgf_rec[free_at].t = now;
}
// Known fire within `near` cells (the cell itself included)?
static bool cgf_known(int32_t gx, int32_t gz, int near, uint64_t now) {
    for (int dx = -near; dx <= near; dx++)
        for (int dz = -near; dz <= near; dz++)
            if (cgf_seen(gx + dx, gz + dz, now)) return true;
    return false;
}
// Create + heat the 3 x 3 cells around pos with the game's own calls. Returns how many burn now (-1: outside the grid).
static int cgf_light(Cpu *c, uint64_t m, const float pos[3], uint64_t now) {
    if (!cgf_buf) cgf_buf = (uint64_t)(uintptr_t)hle_alloc(0x10);
    if (!cgf_buf) return -1;
    int32_t cx = cgf_cell_of(pos[0]), cz = cgf_cell_of(pos[2]);
    int32_t ox = (int32_t)LD32(m + 0x22c40), oz = (int32_t)LD32(m + 0x22c44);
    int burning = 0, inside = 0;
    for (int dx = -1; dx <= 1; dx++)
        for (int dz = -1; dz <= 1; dz++) {
            uint32_t rx = (uint32_t)(cx + dx - ox), rz = (uint32_t)(cz + dz - oz);
            if (rx >= 0x80 || rz >= 0x80) continue;
            inside++;
            ST32(cgf_buf, rx), ST32(cgf_buf + 4, rz);
            Cpu saved = *c;
            c->x[0] = m, c->x[1] = cgf_buf;
            guest_call(c, G(CGF_A_TOUCH));
            *c = saved;
            c->x[0] = m, c->x[1] = cgf_buf;
            guest_call(c, G(CGF_A_CELL));
            uint64_t cell = c->x[0];
            *c = saved;
            if (!in_window(cell) || !in_window(cell + 0x38) || !(LD8(cell + 8) & 1)) continue;
            cgf_remember(cx + dx, cz + dz, now);
            float heat = 1.0f;
            ST8(cell + 8, LD8(cell + 8) | 2);  // (heated this frame: as the game's heat step does)
            if (cop_f(cell + 0x30) < 0) cop_stf(cell + 0x30, 0);
            memset(&c->v[0], 0, 16);
            memcpy(&c->v[0], &heat, 4);
            c->x[0] = cell, c->x[1] = 0;
            guest_call(c, G(CGF_A_HEAT));
            *c = saved;
            if (cop_f(cell + 0x30) >= 1.0f) burning++;
        }
    return inside ? burning : -1;
}
static void cgf_send(const float pos[3], uint32_t area) {
    CoopGrassFire e;
    memset(&e, 0, sizeof e);
    e.area = area;
    memcpy(e.pos, pos, 12);
    bool ok = coop_grassfire_ok(&e) && coop_net_send_event(COOP_EV_GRASSFIRE, &e, sizeof e);
    LOG("[coop] grassfire: grass caught fire here at %.1f %.1f %.1f: %s\n", pos[0], pos[1], pos[2], ok ? "sent" : "NOT sent (no peer / queue full)");
}
static void cgf_frame(Cpu *c, uint32_t here, uint64_t now) {
    if (now < cgf_next_ns) return;
    cgf_next_ns = now + CGF_SCAN_NS;
    if (now - cgf_sec_ns > 1000000000ull) cgf_sec_ns = now, cgf_sent_sec = 0;
    uint64_t m = cgf_mgr();
    if (!m) return;
    // (1.) New fires here: cells burning now that no known fire is next to
    int n = (int)LD32(m + 0x20008), cap = (int)LD32(m + 0x2000c);
    uint64_t arr = LD64(m + 0x20010);
    if (n > 0 && n <= cap && cap <= 16384 && in_window(arr) && in_window(arr + 8ull * (uint64_t)cap)) {
        if (n > CGF_CELLS_MAX) n = CGF_CELLS_MAX;
        for (int i = 0; i < n; i++) {
            uint64_t cell = LD64(arr + 8ull * (uint64_t)i);
            if (!in_window(cell) || !in_window(cell + 0x38) || !(LD8(cell + 8) & 1)) continue;
            float lv = cop_f(cell + 0x30);
            if (!(lv >= 1.0f && lv < 2.0f)) continue;
            int32_t gx = (int32_t)LD32(cell + 0x18), gz = (int32_t)LD32(cell + 0x1c);
            if (cgf_seen(gx, gz, now)) continue;  // (burning since an earlier scan)
            bool known = cgf_known(gx, gz, CGF_NEAR, now);
            cgf_remember(gx, gz, now);
            if (known) continue;
            float pos[3] = {cop_f(cell + 0xc), cop_f(cell + 0x10), cop_f(cell + 0x14)};
            if (cgf_sent_sec < CGF_SEND_MAX && isfinite(pos[0]) && isfinite(pos[1]) && isfinite(pos[2])) cgf_sent_sec++, cgf_send(pos, here);
        }
    }
    // (2.) Another player's new fires: light them here
    for (int k = 0; k < CGF_PEND; k++) {
        if (!cgf_pend[k].until_ns) continue;
        if (now > cgf_pend[k].until_ns) {
            LOG("[coop] grassfire: another player's fire at %.1f %.1f %.1f did not catch here (%d tries); dropped\n", cgf_pend[k].pos[0],
                cgf_pend[k].pos[1], cgf_pend[k].pos[2], cgf_pend[k].tries);
            cgf_pend[k].until_ns = 0;
            continue;
        }
        if (cgf_pend[k].area != here || now - cgf_pend[k].try_ns < 500000000ull) continue;
        cgf_pend[k].try_ns = now, cgf_pend[k].tries++;
        int b = cgf_light(c, m, cgf_pend[k].pos, now);
        if (b > 0) {
            LOG("[coop] grassfire: another player's fire at %.1f %.1f %.1f burns here too (%d cells)\n", cgf_pend[k].pos[0], cgf_pend[k].pos[1],
                cgf_pend[k].pos[2], b);
            cgf_pend[k].until_ns = 0;
        }
    }
}

// ---- events (share_frame's event loop, game thread): queued here, applied by cfire_frame
static void cfire_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c, (void)origin;
    uint64_t now = plat_now_ns();
    if (type == COOP_EV_FIRE) {
        if (!cfire_on() || !cfire_code_ok() || len != (int)sizeof(CoopFire)) return;
        CoopFire e;
        memcpy(&e, data, sizeof e);
        if (!coop_fire_ok(&e)) { LOG("[coop] fire: bad event dropped\n"); return; }
        int k = -1;
        for (int i = 0; i < CFIRE_PEND && k < 0; i++) {
            if (!cfire_pend[i].until_ns) continue;
            float dx = cfire_pend[i].pos[0] - e.pos[0], dy = cfire_pend[i].pos[1] - e.pos[1], dz = cfire_pend[i].pos[2] - e.pos[2];
            if (e.hash ? cfire_pend[i].hash == e.hash : (!cfire_pend[i].hash && dx * dx + dy * dy + dz * dz < 1.0f)) k = i;
        }
        for (int i = 0; i < CFIRE_PEND && k < 0; i++)
            if (!cfire_pend[i].until_ns) k = i;
        if (k < 0) {  // (full: the oldest goes)
            k = 0;
            for (int i = 1; i < CFIRE_PEND; i++)
                if (cfire_pend[i].until_ns < cfire_pend[k].until_ns) k = i;
        }
        cfire_pend[k].hash = e.hash, cfire_pend[k].area = e.area, cfire_pend[k].want = e.on, cfire_pend[k].tries = 0;
        cfire_pend[k].blue = e.on && (e.flags & COOP_FIRE_BLUE), cfire_pend[k].flag_done = false;
        memcpy(cfire_pend[k].pos, e.pos, 12);
        cfire_pend[k].try_ns = 0, cfire_pend[k].until_ns = now + (e.hash ? CFIRE_WAIT_NS : CFIRE_WAIT_RT_NS);
        LOG("[coop] fire: player %d's %u at %.1f %.1f %.1f is %s (applied when it is here)\n", origin, e.hash, e.pos[0], e.pos[1], e.pos[2],
            e.on ? (cfire_pend[k].blue ? "lit (blue)" : "lit") : "out");
    } else if (type == COOP_EV_GRASSFIRE) {
        if (!cgf_on() || !cgf_code_ok() || len != (int)sizeof(CoopGrassFire)) return;
        CoopGrassFire e;
        memcpy(&e, data, sizeof e);
        if (!coop_grassfire_ok(&e)) { LOG("[coop] grassfire: bad event dropped\n"); return; }
        if (e.area != local_area()) return;
        // known fire there already (both games lit it, e.g. from a shared campfire): nothing to do
        int32_t gx = cgf_cell_of(e.pos[0]), gz = cgf_cell_of(e.pos[2]);
        bool known = cgf_known(gx, gz, 1, now);
        LOG("[coop] grassfire: player %d's grass caught fire at %.1f %.1f %.1f%s\n", origin, e.pos[0], e.pos[1], e.pos[2],
            known ? " (burning here already)" : "");
        if (known) return;
        cgf_remember(gx, gz, now);  // (what we light there is theirs: not sent back)
        int k = 0;
        for (int i = 0; i < CGF_PEND; i++) {
            if (!cgf_pend[i].until_ns) { k = i; break; }
            if (cgf_pend[i].until_ns < cgf_pend[k].until_ns) k = i;
        }
        memcpy(cgf_pend[k].pos, e.pos, 12);
        cgf_pend[k].area = e.area, cgf_pend[k].until_ns = now + CGF_WAIT_NS, cgf_pend[k].try_ns = 0, cgf_pend[k].tries = 0;
    }
}

// Every game frame (net_frame, after the figures)
static void coopfire_frame(Cpu *c, uint64_t pinfo) {
    (void)pinfo;
    bool fire = cfire_on() && cfire_code_ok(), gf = cgf_on() && cgf_code_ok();
    if (!fire && !gf) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != cfire_gen) {
        cfire_gen = cop_g.gen;
        if (cfire_n) LOG("[coop] fire: %d forgotten (area change or load)\n", cfire_n);
        cfire_n = 0, cfire_area_since = now, cfire_next_ns = 0;
        memset(cgf_rec, 0, sizeof cgf_rec);
    }
    if (!ok || load_on || framepace_in_menu()) return;
    if (!coop_net_world_players(5.0)) return;
    if (fire && enemies_ready()) cfire_scan(c, here, now);
    if (gf) cgf_frame(c, here, now);
    // (the cells' table never empties by itself and its chains grow: cleared once the last fire is long out)
    if (cgf_last_ns && now - cgf_last_ns > CGF_KEEP_NS) memset(cgf_rec, 0, sizeof cgf_rec), cgf_last_ns = 0;
}

// (rt_coop_frame: no world: loading, or the title screen)
static void cfire_not_in_world(void) {
    cfire_n = 0, cfire_gen = 0;
    memset(cgf_rec, 0, sizeof cgf_rec);
}
// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void cfire_reset(void) {
    cfire_not_in_world();
    memset(cfire_pend, 0, sizeof cfire_pend), memset(cgf_pend, 0, sizeof cgf_pend);
    cgf_buf = 0, cfire_next_ns = cgf_next_ns = 0;
}
