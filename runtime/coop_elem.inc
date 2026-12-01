// Part of runtime/coop.c (included there, same translation unit): the elemental status (fire, ice, shock) of enemy shots
// and arrows that hit our Link, and of enemies, in every game. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-
// Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/elemarrow.inc (elemarrow_hit_ex,
// foe_elem, elemarrow_publish) and runtime/coop/elemfoe.inc (elemfoe_frame, elemfoe_visual, elemfoe_ice_look), with the
// avatar's half of avatarsnd.inc (the burning / frozen look of the other player's Link). Wire: the state flags
// COOP_FLAG_LINK_FIRE / ICE / SHOCK (protocol 95) and the enemy entry flags COOP_ENEMY_BURNING / FROZEN / SHOCKED (protocol
// 84), both already in coop_net.h / coop_net.c.
//
// Include after coop_enemies.inc, coop_arrows.inc, coop_shots.inc (proj_*, PROJ_*), coop_avatar.inc (avx_event_h, avx_live,
// avx_kill, avx_layer_time) and coop_runes.inc.
//
// 1. Our Link hit by an enemy's fire / ice / shock arrow or shot that the other game saw hit our avatar (coop_arrows.inc
//    arrow_foe_hit_ev, coop_shots.inc shot_hit_ev). After the plain hit (damage, reaction) the game's own status controller
//    (player + 0x2550, the object the player's constructor builds) is started with its function 0x7000cc41f4 (status, kind
//    2 burn / 3 freeze / 4 shock): the game burns, freezes or shocks our Link with its own ticks and sounds, uncapped (an
//    enemy's, not the friendly cap the reference puts on a friend's arrow). Not for a lethal hit, not while that status is
//    already on (the game owns it). Ice also keeps the chemical-contact bit (status + 0xa bit 4) the game clears at once for
//    a body with no ice contact, until the status ends (polled: released the frame it is over).
//    NOT PORTED: the reference's hle_override on the receiver's damage function (0x7000b8ebd4), which (a) capped a friend's
//    arrow (not needed here: coop_pvp.inc's friendly arrows give no elemental status) and (b) set the typed freeze reaction on the
//    ice request. Without it an ice hit starts the status and takes its damage, but the freeze pose may not play (risk).
// 2. What others see of our Link: celem_link_flags(pa) is put into the state packet (COOP_FLAG_LINK_*) for the statuses we
//    started in 1. The figure of a player whose state has them (celem_avatar) shows them as the reference does: the
//    "Chemical_Fire" effect, the ice material and "Frozen" / "Frozen_Start", the "ElectricShock" key. The stock avatar
//    (Dm_CoopLinkE) has no ELink set (coop_overlay.c removes it): the effects are then skipped (logged once per player)
//    and only the ice material shows. With a set (an overlay change) the effects appear without any change here.
// 3. Enemies (elemfoe.inc): the native burning (the actor's chemical, its function at vtable + 0x308, polled 4 times a
//    second per enemy) / frozen / shocked (the actor's status controller at actor + 0xe78, bits 2 / 3 / 4 of its u16 at +8)
//    of an enemy of the shared table, ours or our copy, goes in its entry of the packet (celem_enemy_flags, ORed into the
//    flags by enemy_entry). A started status is sent at least CEL_HOLD_NS (a freeze broken by the next hit lasts less than
//    a packet). The other game, when the enemy is loaded there, shows the mirror on its copy without a second hit or
//    damage: "Chemical_Fire" / "Frozen" / "ElectricShock" ELink effects on the enemy actor (handles kept, killed on end),
//    "Frozen_Start" on a freeze, and for a freeze on a following copy its animation held at the frame it was at plus the
//    ice material (the game's own uniform). Status that this game itself shows (native) is never shown twice and never
//    sent back from a mirror.
// Not ported: the dev command `coop elemfoe` (a probe), the friendly arrows' elemental status (coop_pvp.inc does not call
// celem_foe_hit: it is uncapped and could kill a friend).
//
// Polling and guest calls only (no function wrap), the same in Native and Recompiled mode. A save load / area change
// (proj_epoch) drops every pointer, handle and baseline without calling the game. Every guest pointer is checked with
// in_window and its vtable. 1.9.0 only: first words of each function are checked (cel_code_ok) and nothing is called when
// they differ. More than two players: the enemy flags come from every player that runs the enemy (coop_net_remote_enemy_
// elem merges them); the link statuses are shown for every figure; a hit on our Link comes only from the world partner
// (coop_arrows.inc / coop_shots.inc check that).
// Switches: SAVAGEWIND_COOP_FOE_ELEM=0 no status on our Link from enemy shots; SAVAGEWIND_COOP_ELEMARROW=0 our Link's
// status is not sent and the figures show none; SAVAGEWIND_COOP_ELEMFOE=0 no enemy status (sent or shown);
// SAVAGEWIND_COOP_ICELOOK=0 a frozen enemy copy keeps moving and has no ice material; SAVAGEWIND_COOP_ELEMHOLD=0 a started
// enemy status is sent only while it lasts.

#define CEL_A_START 0x7000cc41f4ull        // (status controller, kind): kind 2 burn, 3 freeze, 4 shock
#define CEL_A_DAMAGE 0x7000b8ebd4ull       // (the receiver's vtable + 0x168 function: checked by address only)
#define CEL_A_ICE_MATERIAL 0x700124da60ull // (0, model, s0 = ratio): the game's ice uniform
#define CEL_A_AS_SET_FRAME 0x70014a2424ull // (as, slot, layer, default arg, 0, s0 = frame)
#define CEL_A_AS_SET_FRAME_ARG 0x7001d66e68ull
#define CEL_A_FX_KILL 0x700056d010ull
#define CEL_A_XLINK 0x700159f00cull
#define CEL_LINK_STATUS 0x2550
#define CEL_LINK_STATUS_VT 0x7001cd76e0ull
#define CEL_FOE_STATUS 0xe78               // actor init 0x700057b148 stores the controller made by vfunc +0x590
#define CEL_FOE_STATUS_VT 0x7001cbab98ull
#define CEL_FIRST 2
#define CEL_ICE 3
#define CEL_COUNT 3
#define CEL_KEEP_CHEM 0x04
#define CEL_HOLD_NS 800000000ull
#define CEL_PEND_NS 500000000ull           // a hit asked for longer ago than this is dropped

static const char *const cel_names[CEL_COUNT] = {"burning", "frozen", "shocked"};
static const uint8_t cel_link_flag[CEL_COUNT] = {COOP_FLAG_LINK_FIRE, COOP_FLAG_LINK_ICE, COOP_FLAG_LINK_SHOCK};
static const struct { uint32_t flag; const char *name, *effect; } cel_fx[CEL_COUNT] = {
    {COOP_ENEMY_BURNING, "fire", "Chemical_Fire"},
    {COOP_ENEMY_FROZEN, "ice", "Frozen"},
    {COOP_ENEMY_SHOCKED, "shock", "ElectricShock"},
};

static int cel_foe_hit_c = -1, cel_link_c = -1, cel_foe_c = -1, cel_ice_c = -1, cel_hold_c = -1;
static bool cel_link_on(void) { return proj_sw("SAVAGEWIND_COOP_ELEMARROW", &cel_link_c); }
static bool cel_foe_hit_on(void) { return proj_sw("SAVAGEWIND_COOP_FOE_ELEM", &cel_foe_hit_c); }
static bool cel_foe_on(void) { return proj_sw("SAVAGEWIND_COOP_ELEMFOE", &cel_foe_c); }

static bool cel_link_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CEL_A_START)) == 0x7100143fu && LD32(G(CEL_A_DAMAGE)) == 0x79442408u;
        if (!ok) LOG("[coop] elem: 1.9.0's status code differs: our Link's status off\n");
    }
    return ok > 0;
}
static bool cel_foe_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CEL_A_ICE_MATERIAL)) == 0xb9403828u && LD32(G(CEL_A_AS_SET_FRAME)) == 0xb940b808u &&
             LD32(G(CEL_A_FX_KILL)) == 0xa9bd7bfdu && LD32(G(CEL_A_XLINK)) == 0xb4000060u;
        if (!ok) LOG("[coop] elem: 1.9.0's effect code differs: enemy status and the looks off\n");
    }
    return ok > 0;
}

// The ice look: the game's own uniform on a model (what native freeze sets), without queuing damage
static void cel_ice_material(Cpu *c, uint64_t actor, bool show) {
    uint64_t model = in_window(actor) ? LD64(actor + ACTOR_MODEL) : 0;
    if (!in_window(model + 0x40) || !in_window(LD64(model + 0x40))) return;
    float ratio = show ? 1.0f : 0.0f;
    Cpu saved = *c;
    memcpy(&c->v[0], &ratio, sizeof ratio);
    c->x[0] = 0;
    c->x[1] = model;
    guest_call(c, G(CEL_A_ICE_MATERIAL));
    *c = saved;
}
static void cel_as_set_frame(Cpu *c, uint64_t actor, int slot, int layer, float frame) {
    uint64_t as = in_window(actor) ? LD64(actor + ACTOR_AS) : 0;
    if (!in_window(as)) return;
    Cpu saved = *c;
    memset(&c->v[0], 0, 16);
    memcpy(&c->v[0], &frame, 4);
    c->x[0] = as, c->x[1] = (uint64_t)slot, c->x[2] = (uint64_t)layer, c->x[3] = LD64(G(CEL_A_AS_SET_FRAME_ARG)), c->x[4] = 0;
    guest_call(c, G(CEL_A_AS_SET_FRAME));
    *c = saved;
}

// ======== 1. our Link hit by an enemy's elemental shot / arrow
static struct {
    uint64_t player, receiver;
    uint32_t unit_id;
    unsigned owned;  // statuses we started (bit per CEL_* index)
    bool keep_ice;
} cel_link;
static struct { unsigned want; uint64_t ns; } cel_pend;  // asked for by the hit events (bit per index), done by cel_frame

static uint64_t cel_link_status(uint64_t pa) {
    uint64_t status = in_window(pa) ? pa + CEL_LINK_STATUS : 0;
    return status && in_window(status + 0x20) && LD64(status) == G(CEL_LINK_STATUS_VT) && LD64(status + 0x10) == pa ? status : 0;
}
static void cel_ice_release(uint64_t status) {
    if (cel_link.keep_ice && status) ST8(status + 0xa, LD8(status + 0xa) & ~CEL_KEEP_CHEM);
    cel_link.keep_ice = false;
}
// Called by the hit events (game thread) right after the plain hit that was not lethal and not blocked; arrow: a
// COOP_ARROW_FIRE / ICE / SHOCK type (COOP_ARROW_FIRE + (COOP_SHOT_class - COOP_SHOT_FIRE) for a shot).
static void celem_foe_hit(unsigned arrow) {
    if (!cel_foe_hit_on() || arrow < COOP_ARROW_FIRE || arrow > COOP_ARROW_SHOCK) return;
    cel_pend.want |= 1u << (arrow - COOP_ARROW_FIRE);
    cel_pend.ns = plat_now_ns();
}
static void cel_link_apply(Cpu *c, uint64_t pa, unsigned i) {
    uint64_t status = cel_link_status(pa), r = in_window(pa) ? LD64(pa + PROJ_RECEIVER) : 0;
    if (!status || !in_window(r) || (int)LD32(pa + PROJ_LIFE) <= 0) return;
    uint64_t vt = LD64(r);
    if (!in_window(vt) || LD64(vt + 0x168) != G(CEL_A_DAMAGE) || LD64(r + 0x18) != pa) return;
    unsigned kind = i + CEL_FIRST;
    if (LD16(status + 8) & (1u << kind)) return;  // (the game owns any status already in progress)
    if (cel_link.player != pa || cel_link.receiver != r || cel_link.unit_id != LD32(pa + PROC_ID)) {
        memset(&cel_link, 0, sizeof cel_link);
        cel_link.player = pa, cel_link.receiver = r, cel_link.unit_id = LD32(pa + PROC_ID);
    }
    cel_link.owned |= 1u << i;
    if (kind == CEL_ICE && !(LD8(status + 0xa) & CEL_KEEP_CHEM)) {
        // 0x7000b8818c normally clears ice as soon as the body has no ice contact: kept until the freeze ends
        ST8(status + 0xa, LD8(status + 0xa) | CEL_KEEP_CHEM);
        cel_link.keep_ice = true;
    }
    Cpu saved = *c;
    c->x[0] = status;
    c->x[1] = kind;
    guest_call(c, G(CEL_A_START));
    *c = saved;
    bool active = (LD16(status + 8) & (1u << kind)) != 0;
    if (active) {
        LOG("[coop] elem: our Link %s (an enemy's shot)\n", cel_names[i]);
    } else {
        cel_link.owned &= ~(1u << i);
        if (kind == CEL_ICE) cel_ice_release(status);
    }
}
// The statuses of our Link, as state flags (net_frame, with the state packet): those the game started itself too (the heat of a
// Divine Beast, a fire he walked into, a frozen lake: the user missed the flames on the other phone, 2026-12-01), and his body
// burning (its chemical state, polled 4 times a second); the end of those we started is polled here
static uint8_t celem_own_flags(uint64_t pa);
static uint8_t celem_link_flags(Cpu *c, uint64_t pa) {
    if (!cel_link_on() || !cel_link_code_ok()) return 0;
    static uint64_t next_ns;
    static bool burns;
    uint64_t now = plat_now_ns(), st = cel_link_status(pa);
    uint8_t flags = celem_own_flags(pa);
    unsigned active = st ? (LD16(st + 8) >> CEL_FIRST) & ((1u << CEL_COUNT) - 1) : 0;
    for (unsigned i = 0; i < CEL_COUNT; i++)
        if (active & (1u << i)) flags |= cel_link_flag[i];
    if (now >= next_ns) {
        next_ns = now + 250000000ull;
        bool was = burns;
        burns = in_window(pa) && !load_on && cfire_code_ok() && cfire_burning(cfire_chem(c, pa));
        if (burns != was) LOG("[coop] elem: our Link's body %s\n", burns ? "burns" : "burns no more");
    }
    if (burns) flags |= COOP_FLAG_LINK_FIRE;
    return flags;
}
static uint8_t celem_own_flags(uint64_t pa) {
    if (!cel_link.owned) return 0;
    uint64_t status = pa == cel_link.player ? cel_link_status(pa) : 0;
    uint8_t flags = 0;
    if (!status || LD32(pa + PROC_ID) != cel_link.unit_id) {
        memset(&cel_link, 0, sizeof cel_link);
        return 0;
    }
    unsigned active = (LD16(status + 8) >> CEL_FIRST) & ((1u << CEL_COUNT) - 1);
    if (!(active & (1u << (CEL_ICE - CEL_FIRST)))) cel_ice_release(status);
    for (unsigned i = 0; i < CEL_COUNT; i++) {
        if (!(cel_link.owned & (1u << i))) continue;
        if (active & (1u << i)) flags |= cel_link_flag[i];
        else LOG("[coop] elem: our Link's %s ended\n", cel_names[i]);
    }
    cel_link.owned &= active;
    return flags;
}

// ======== 2. the figures: the status of the other players' Links
static struct {
    uint64_t born;           // fig[f].born the state belongs to
    uint64_t actor;
    uint64_t fire_h, ice_h, shock_h;  // effect handles (guest memory, 0x20 each)
    bool fire_shown, ice_shown, said_noset;
    uint8_t shock_was;
} cel_av[FIGURES];
static void cel_av_stop(Cpu *c, uint64_t *h) {
    if (*h) avx_kill(c, *h);
    if (*h) memset((void *)(uintptr_t)*h, 0, 0x20);
}
// (net_frame, after avx_frame of figure f): rs is the player's state, a CoopState heard within 0.5 s
static void celem_avatar(Cpu *c, int f, const CoopState *rs) {
    if (f < 0 || f >= FIGURES || !cel_link_on() || !cel_foe_code_ok() || !proj_ready) return;
    uint64_t actor = fig[f].o.actor;
    if (cel_av[f].born != fig[f].born || cel_av[f].actor != actor) {  // (a new figure: the old one's effects went with it)
        if (cel_av[f].fire_h) memset((void *)(uintptr_t)cel_av[f].fire_h, 0, 0x20);
        if (cel_av[f].ice_h) memset((void *)(uintptr_t)cel_av[f].ice_h, 0, 0x20);
        if (cel_av[f].shock_h) memset((void *)(uintptr_t)cel_av[f].shock_h, 0, 0x20);
        cel_av[f].fire_shown = cel_av[f].ice_shown = cel_av[f].said_noset = false, cel_av[f].shock_was = 0;
        cel_av[f].born = fig[f].born, cel_av[f].actor = actor;
    }
    if (!fig[f].avatar || !in_window(actor)) return;
    uint8_t elem = rs ? rs->flags & COOP_FLAG_LINK_ELEM : 0;
    if (!elem && !cel_av[f].fire_shown && !cel_av[f].ice_shown && !cel_av[f].shock_was) return;
    bool fire = elem & COOP_FLAG_LINK_FIRE, ice = elem & COOP_FLAG_LINK_ICE, shock = elem & COOP_FLAG_LINK_SHOCK;
    if (fire != cel_av[f].fire_shown) {
        cel_av_stop(c, &cel_av[f].fire_h);
        if (fire) {
            if (!cel_av[f].fire_h) cel_av[f].fire_h = (uint64_t)(uintptr_t)hle_alloc(0x20);
            bool ok = cel_av[f].fire_h && (memset((void *)(uintptr_t)cel_av[f].fire_h, 0, 0x20), true) &&
                      avx_event_h(c, actor, "Chemical_Fire", 0, cel_av[f].fire_h);
            if (!ok && !cel_av[f].said_noset) cel_av[f].said_noset = true, LOG("[coop] elem: player %d's figure has no effect set: no fire effect\n", fig[f].pid);
            else if (ok) LOG("[coop] elem: player %d's figure burning %s\n", fig[f].pid, avx_live(cel_av[f].fire_h) ? "started" : "no live effect");
        }
        cel_av[f].fire_shown = fire;
    }
    if (ice != cel_av[f].ice_shown) {
        cel_av_stop(c, &cel_av[f].ice_h);
        cel_ice_material(c, actor, ice);
        if (ice) {
            if (!cel_av[f].ice_h) cel_av[f].ice_h = (uint64_t)(uintptr_t)hle_alloc(0x20);
            if (cel_av[f].ice_h) {
                memset((void *)(uintptr_t)cel_av[f].ice_h, 0, 0x20);
                avx_event(c, actor, "Frozen_Start", 0);
                avx_event_h(c, actor, "Frozen", 0, cel_av[f].ice_h);
            }
            LOG("[coop] elem: player %d's figure frozen\n", fig[f].pid);
        }
        cel_av[f].ice_shown = ice;
    }
    if (shock != (cel_av[f].shock_was != 0)) {
        cel_av_stop(c, &cel_av[f].shock_h);  // (the sparks go on until they are ended)
        if (shock && !cel_av[f].shock_h) cel_av[f].shock_h = (uint64_t)(uintptr_t)hle_alloc(0x20);
        if (shock && cel_av[f].shock_h) {
            memset((void *)(uintptr_t)cel_av[f].shock_h, 0, 0x20);
            avx_event_h(c, actor, "ElectricShock", 0, cel_av[f].shock_h);
        }
        cel_av[f].shock_was = shock;
    }
}

// ======== 3. enemies
static struct CelFoe {
    uint32_t hash, unit_id;
    uint32_t native, remote, shown, send, recent;  // COOP_ENEMY_BURNING / FROZEN / SHOCKED bits
    uint64_t recent_ns, status, chem_ns;
    bool ice_held, burning;
    float ice_frame;
} cel_foe[ENEMY_TABLE];
static uint64_t cel_handles;  // ENEMY_TABLE * CEL_COUNT handles of 0x20 bytes (guest memory, allocated once)

static uint64_t cel_foe_status(uint64_t actor) {
    uint64_t field = actor + CEL_FOE_STATUS;
    if (!in_window(field + 8)) return 0;
    uint64_t status = LD64(field);
    // (the short controller some actor types have is another vtable)
    if ((status & 7) || !in_window(status) || !in_window(status + 0x18)) return 0;
    return LD64(status) == G(CEL_FOE_STATUS_VT) && LD64(status + 0x10) == actor ? status : 0;
}
// The actor's chemical (its vtable + 0x308 function): burning when byte +0xc0 or +0xc1 is 2. A guest call: polled only.
static bool cel_burning(Cpu *c, uint64_t a) {
    uint64_t vt = LD64(a), fn = in_window(vt) ? LD64(vt + 0x308) : 0;
    if (fn < G(0x7000000000ull) || fn >= G(0x7001600000ull)) return false;
    Cpu saved = *c;
    c->x[0] = a;
    guest_call(c, fn);
    uint64_t chm = c->x[0];
    *c = saved;
    return in_window(chm) && in_window(chm + 0x190) && (LD8(chm + 0xc0) == 2 || LD8(chm + 0xc1) == 2);
}
static uint64_t cel_handle(int idx, unsigned i) {
    return cel_handles + ((uint64_t)idx * CEL_COUNT + i) * 0x20;
}
// Show (bit set) / end the mirror effects of enemy idx so that `show` is what is up
static void cel_visual(Cpu *c, int idx, struct Enemy *e, uint32_t show) {
    struct CelFoe *s = &cel_foe[idx];
    uint32_t changed = show ^ s->shown;
    if (!changed) return;
    if (show && !cel_handles) {
        cel_handles = (uint64_t)(uintptr_t)hle_alloc(ENEMY_TABLE * CEL_COUNT * 0x20);
        if (cel_handles) memset((void *)(uintptr_t)cel_handles, 0, ENEMY_TABLE * CEL_COUNT * 0x20);
    }
    if (!cel_handles) return;
    for (unsigned i = 0; i < CEL_COUNT; i++) {
        uint32_t flag = cel_fx[i].flag;
        if (!(changed & flag)) continue;
        uint64_t h = cel_handle(idx, i);
        if (show & flag) {
            if (!e->actor || !enemy_alive(e)) continue;
            static uint64_t retry_ns[ENEMY_TABLE];
            uint64_t t = plat_now_ns();
            if (t < retry_ns[idx]) continue;
            memset((void *)(uintptr_t)h, 0, 0x20);
            if (!avx_event_h(c, e->actor, cel_fx[i].effect, 0, h)) { retry_ns[idx] = t + 250000000ull; continue; }  // (no effect set on it)
            if (flag == COOP_ENEMY_FROZEN) avx_event(c, e->actor, "Frozen_Start", 0);
            s->shown |= flag;
            LOG("[coop] elem: %s %u mirror %s %s\n", e->name, e->hash, cel_fx[i].name,
                avx_live(h) ? "started" : "requested (no live effect)");
        } else {
            avx_kill(c, h);
            memset((void *)(uintptr_t)h, 0, 0x20);
            s->shown &= ~flag;
            LOG("[coop] elem: %s %u mirror %s ended\n", e->name, e->hash, cel_fx[i].name);
        }
    }
}
static void cel_ice_look(Cpu *c, struct Enemy *e, struct CelFoe *s, bool show, bool native) {
    if (!proj_sw("SAVAGEWIND_COOP_ICELOOK", &cel_ice_c) || (!show && !s->ice_held)) return;
    if (show) {
        if (!s->ice_held) {
            uint64_t time = avx_layer_time(c, as_layer_rec(e->actor, 0, 0));
            s->ice_frame = time ? LDF32(time + 4) : 0.0f;
        }
        if (isfinite(s->ice_frame)) cel_as_set_frame(c, e->actor, 0, 0, s->ice_frame);
    }
    if (!native) cel_ice_material(c, e->actor, show);
    if (s->ice_held != show) LOG("[coop] elem: %s %u ice look %s\n", e->name, e->hash, show ? "started" : "ended");
    s->ice_held = show;
}
static void cel_foe_drop(Cpu *c, int idx, struct Enemy *e, bool restore) {
    struct CelFoe *s = &cel_foe[idx];
    if (restore && s->ice_held && e->actor && enemy_alive(e) && e->unit_id == s->unit_id)
        cel_ice_look(c, e, s, false, s->native & COOP_ENEMY_FROZEN);
    if (s->shown && cel_handles) cel_visual(c, idx, e, 0);
    memset(s, 0, sizeof *s);
}

// What enemy_entry ORs into the entry's flags: the native status (and the held recent one) of the enemy we last saw
static uint32_t celem_enemy_flags(const struct Enemy *e) {
    int idx = (int)(e - enemies);
    if (idx < 0 || idx >= ENEMY_TABLE || !cel_foe_on()) return 0;
    const struct CelFoe *s = &cel_foe[idx];
    return s->hash == e->hash && s->unit_id == e->unit_id ? s->send & COOP_ENEMY_ELEM_MASK : 0;
}

static void cel_foe_frame(Cpu *c, int idx, struct Enemy *e, uint64_t now, bool poll, bool others) {
    struct CelFoe *s = &cel_foe[idx];
    bool alive = others && e->hash && e->actor && e->last > 0 && enemy_alive(e);
    uint32_t uid = alive ? e->unit_id : 0;
    if (uid != s->unit_id || (uid && e->hash != s->hash)) {
        cel_foe_drop(c, idx, e, true);
        s->hash = e->hash, s->unit_id = uid;
        s->status = uid ? cel_foe_status(e->actor) : 0;
    }
    if (!uid) return;
    uint32_t native = 0;
    if (poll && now >= s->chem_ns) s->burning = cel_burning(c, e->actor), s->chem_ns = now + 250000000ull;
    if (s->burning) native |= COOP_ENEMY_BURNING;
    uint16_t flags = in_window(s->status) && LD64(s->status) == G(CEL_FOE_STATUS_VT) ? LD16(s->status + 8) : 0;
    for (unsigned i = 0; i < CEL_COUNT; i++) {
        uint32_t flag = cel_fx[i].flag;
        if (flags & (1u << (i + CEL_FIRST))) native |= flag;
        if ((native ^ s->native) & flag)
            LOG("[coop] elem: %s %u native %s %s\n", e->name, e->hash, cel_fx[i].name, native & flag ? "started" : "ended");
    }
    // A freeze broken by the next hit can last less than one enemy packet, so the other player never saw it: a flag that
    // started is sent for at least CEL_HOLD_NS.
    uint32_t started = native & ~s->native;
    if (started && proj_sw("SAVAGEWIND_COOP_ELEMHOLD", &cel_hold_c)) s->recent |= started, s->recent_ns = now;
    if (s->recent && now - s->recent_ns > CEL_HOLD_NS) s->recent = 0;
    s->native = native;
    s->send = native | s->recent;
    uint32_t remote = coop_net_remote_enemy_elem(e->hash);
    if (remote != s->remote) {
        LOG("[coop] elem: %s %u received flags %x\n", e->name, e->hash, remote);
        s->remote = remote;
    }
    uint32_t show = remote & ~native;
    cel_ice_look(c, e, s, (show & COOP_ENEMY_FROZEN) && e->following, native & COOP_ENEMY_FROZEN);
    cel_visual(c, idx, e, show);
}

static void cel_forget(void) {  // (a load / an area change: its actors and effects are gone, nothing is called)
    memset(cel_foe, 0, sizeof cel_foe);
    if (cel_handles) memset((void *)(uintptr_t)cel_handles, 0, ENEMY_TABLE * CEL_COUNT * 0x20);
    memset(&cel_link, 0, sizeof cel_link), memset(&cel_pend, 0, sizeof cel_pend);
    for (int f = 0; f < FIGURES; f++) {
        if (cel_av[f].fire_h) memset((void *)(uintptr_t)cel_av[f].fire_h, 0, 0x20);
        if (cel_av[f].ice_h) memset((void *)(uintptr_t)cel_av[f].ice_h, 0, 0x20);
        if (cel_av[f].shock_h) memset((void *)(uintptr_t)cel_av[f].shock_h, 0, 0x20);
        cel_av[f].born = cel_av[f].actor = 0, cel_av[f].fire_shown = cel_av[f].ice_shown = false, cel_av[f].shock_was = 0;
    }
}

// Every frame with a world up (net_frame, after shots_frame, so that the hits of this frame are applied in it)
static void cel_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    (void)me;
    static uint32_t epoch_seen;
    uint64_t now = plat_now_ns();
    bool ready = proj_tick();
    if (epoch_seen != proj_epoch) epoch_seen = proj_epoch, cel_forget();
    if (!ready) return;
    if (cel_pend.want) {  // (the plain hit was written by the event this frame; the status follows it in the same frame)
        uint64_t pa = LD64(pinfo + PINFO_PLAYER);
        if (cel_link_code_ok() && now - cel_pend.ns < CEL_PEND_NS && in_window(pa))
            for (unsigned i = 0; i < CEL_COUNT; i++)
                if (cel_pend.want & (1u << i)) cel_link_apply(c, pa, i);
        cel_pend.want = 0;
    }
    if (!cel_foe_on() || !cel_foe_code_ok()) {
        for (int i = 0; i < enemy_count && i < ENEMY_TABLE; i++)
            if (cel_foe[i].unit_id || cel_foe[i].shown) cel_foe_drop(c, i, &enemies[i], true);
        return;
    }
    bool others = coop_net_players(3.0) != 0;
    static unsigned frame;
    frame++;
    for (int i = 0; i < enemy_count && i < ENEMY_TABLE; i++)
        cel_foe_frame(c, i, &enemies[i], now, (frame + (unsigned)i) % 8 == 0, others);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void cel_not_in_world(void) { cel_forget(); }

// (coop_reset: the game rebooted, its actors and guest memory are gone: nothing is touched)
static void cel_reset(void) {
    memset(cel_foe, 0, sizeof cel_foe);
    memset(&cel_link, 0, sizeof cel_link), memset(&cel_pend, 0, sizeof cel_pend);
    memset(cel_av, 0, sizeof cel_av);
    cel_handles = 0;
}
