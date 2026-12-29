// Part of runtime/coop.c (included there after coop_fire.inc and coop_avatar.inc, same translation unit): the flame of a burning
// weapon in a player's hand (a lit torch, a wooden weapon or tree branch set alight, a fire-arrow-lit stick...). Ported from
// SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/fire.inc part 2 (fire_held_*, fire_torch_*), the piece coop_fire.inc left out.
//
// Wire: none new. CoopState.flags COOP_FLAG_BURNING (protocol 82: the weapon in the sender's hand burns) and COOP_FLAG_BLUE_FIRE
// (98: with the game's blue flame) are in coop_net.h and validated in coop_net.c (packet_valid); nothing set them until now.
// Sender (flame_publish, net_frame, after gear_read has filled s->gear): the weapon our Link holds (held[COOP_GEAR_WEAPON],
// on a hand bone or the right forearm, the same piece gear_read sends) has a chemical component (actor vfunc +0x308: coop_fire.inc's
// cfire_chem); its state byte +0xc0 / +0xc1 == 2 is fire (cfire_burning), bit 20 of the word at +0xc the blue flame (the native
// effect selector 0x70011827ac reads it). Polled 4 times a second (a guest call), kept between polls.
// Receiver (flame_frame, per figure, after gear_frame): while the player's state says BURNING and its weapon puppet
// (fig[f].gear[COOP_GEAR_WEAPON], a Dm_CoopW_* / Dm_CoopSword actor) is in its hand, the game's own flame effect is started on the
// puppet with its XLink ("Chemical_Fire", "Chemical_BlueFire" for blue, handle kept, killed when it stops or the puppet changes),
// as the reference does and as coop_elem.inc does for a burning enemy. Torch contact: when OUR weapon in hand is within
// TORCH_CONTACT_M (0.5 m) of the other player's burning tip and is not burning, wet or suppressed, it is lit with coop_fire.inc's
// cfire_set (the game's own ignite call), so one player can light the other's torch.
//
// NEEDS the weapon puppet to have an effect set: the same as coop_avsnd.inc's weapon-puppet effects (SAVAGEWIND_COOP_WEAPONFX) and
// coop_elem.inc's burning figure. coop_overlay.c gives every gear puppet ElinkUser "Dummy" (make_puppet: !keep_model), which has
// no "Chemical_Fire" key. The reference's tools/Co-op/build_overlay.py (2026-11-16) gives the melee weapon puppets their real
// weapon's ElinkUser (PUPPET_ELINK: Sword_* / Lsword_* / Spear_* from the real actor's ActorLink). Without that overlay change
// nothing shows here; the log says so once ("the weapon puppet has no effect set"). The sender half and the contact lighting
// work without it (the contact lighting needs the puppet's matrix only).
// The contact lighting gives our weapon the other's colour (a blue flame stays blue: it lights the Hateno lanterns). The flame
// colour shown: SAVAGEWIND_COOP_FLAMEKIND=0 shows red always.
// Not ported: the dev commands (`coop fire held ...`).
// More than two players: per figure (up to FIGURES). Rules: nothing is sent or applied while a save loads (load_on); a load or a
// new puppet drops the handles (the effects went with the scene); no actor is made or deleted here; 1.9.0 only (cfire_code_ok:
// the ignite / extinguish words, the XLink call as in coop_avatar.inc).
// SAVAGEWIND_COOP_FIRETORCH=0: neither sent nor shown. SAVAGEWIND_COOP_TORCHLIGHT=0: no contact lighting. SAVAGEWIND_COOP_FIRE=0
// (coop_fire.inc's) turns everything here off too.

enum { FLAME_OUT, FLAME_RED, FLAME_BLUE };
#define TORCH_CONTACT_M 0.5f
#define FLAME_POLL_NS 250000000ull
#define FLAME_CONTACT_COOL_NS 500000000ull

static bool flame_on(void) {
    static int on = -1;
    return cfire_on() && avx_sw("SAVAGEWIND_COOP_FIRETORCH", &on);
}
static bool flame_hand(int bone) { return bone == COOP_BONE_WEAPON_R || bone == COOP_BONE_WEAPON_L || bone == COOP_BONE_ARM_R; }
static const char *flame_kind_name(int kind) { return kind == FLAME_BLUE ? "blue" : kind == FLAME_RED ? "red" : "out"; }
static int flame_held_kind(uint64_t chm) {
    if (!cfire_burning(chm)) return FLAME_OUT;
    return LD32(chm + 0xc) & (1u << 20) ? FLAME_BLUE : FLAME_RED;
}

// ---- sender
static struct { uint64_t actor; uint32_t id; int kind; uint64_t next_ns; bool hand; } flame_tx;
static void flame_publish(Cpu *c, CoopState *s) {
    flame_tx.hand = false;
    if (!flame_on() || !(s->flags & COOP_FLAG_IN_WORLD) || load_on || !share_in_world() || !cfire_code_ok()) {
        flame_tx.kind = FLAME_OUT, flame_tx.actor = 0;
        return;
    }
    const CoopGear *g = &s->gear[COOP_GEAR_WEAPON];
    const Held *w = &held[COOP_GEAR_WEAPON];
    if (!flame_hand(g->bone) || !g->name[0] || strncmp(g->name, w->name, sizeof g->name) || !held_alive(w)) {
        flame_tx.kind = FLAME_OUT, flame_tx.actor = 0;
        return;
    }
    flame_tx.hand = true;
    uint64_t now = plat_now_ns();
    if (flame_tx.actor != w->actor || flame_tx.id != w->id) {  // (another weapon: look at once)
        flame_tx.actor = w->actor, flame_tx.id = w->id, flame_tx.kind = FLAME_OUT, flame_tx.next_ns = 0;
    }
    if (now >= flame_tx.next_ns) {
        flame_tx.next_ns = now + FLAME_POLL_NS;
        int kind = flame_held_kind(cfire_chem(c, w->actor));
        if (kind != flame_tx.kind) {
            static unsigned said;
            if (said++ < 40) LOG("[coop] flame: our %s now %s\n", w->name, flame_kind_name(kind));
            flame_tx.kind = kind;
        }
    }
    if (flame_tx.kind != FLAME_OUT) s->flags |= COOP_FLAG_BURNING;
    if (flame_tx.kind == FLAME_BLUE) s->flags |= COOP_FLAG_BLUE_FIRE;
}

// ---- receiver
typedef struct { uint64_t h, actor; uint32_t id, loads; int kind; bool playing, said_noset; uint64_t contact_ns; } FlameFig;
static FlameFig flf[FIGURES];

static void flame_stop(Cpu *c, FlameFig *a) {
    if (a->playing) {
        avx_kill(c, a->h);  // (checks the generation itself)
        static unsigned said;
        if (said++ < 40) LOG("[coop] flame: the other player's weapon flame off\n");
    }
    if (a->h) memset((void *)(uintptr_t)a->h, 0, 0x20);
    a->playing = false, a->actor = 0, a->id = 0, a->kind = FLAME_OUT;
}
static float flame_tip_offset(const char *name) {
    // The torch head is about +0.85 m along the weapon's z axis; a branch 0.9; for the rest the exposed end.
    if (!strcmp(name, "Weapon_Sword_043")) return 0.85f;
    if (!strcmp(name, "Weapon_Sword_044")) return 0.9f;
    if (!strncmp(name, "Weapon_Lsword_", 14)) return 1.0f;
    if (!strncmp(name, "Weapon_Spear_", 13)) return 1.5f;
    return 0.65f;
}
static float flame_tip_delta(const Held *w, uint64_t puppet, const char *source, float delta[3]) {
    const float *local = (const float *)(uintptr_t)(w->actor + ACTOR_MTX);
    const float *remote = (const float *)(uintptr_t)(puppet + ACTOR_MTX);
    float lz = flame_tip_offset(w->name), rz = flame_tip_offset(source);
    for (int i = 0; i < 3; i++)
        delta[i] = remote[i * 4 + 3] + remote[i * 4 + 2] * rz - (local[i * 4 + 3] + local[i * 4 + 2] * lz);
    return delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
}
// (our weapon in hand touches the other player's burning tip: it catches, as in the game with a torch)
static void flame_contact(Cpu *c, FlameFig *a, uint64_t puppet, const CoopGear *g, bool blue, uint64_t now) {
    static int on = -1;
    const Held *w = &held[COOP_GEAR_WEAPON];
    if (!avx_sw("SAVAGEWIND_COOP_TORCHLIGHT", &on) || !flame_tx.hand || !held_alive(w) || now < a->contact_ns) return;
    float delta[3];
    float d2 = flame_tip_delta(w, puppet, g->name, delta);
    if (!(d2 <= TORCH_CONTACT_M * TORCH_CONTACT_M)) return;
    a->contact_ns = now + FLAME_CONTACT_COOL_NS;
    uint64_t chm = cfire_chem(c, w->actor);
    // (the native contact path 0x70010f0a48 starts from a neutral chemical state and checks water and suppression)
    if (!chm || LD8(chm + 0xc0) || LD8(chm + 0xc1) || LDF32(chm + 0x190) > 0.75f || LDF32(chm + 0x18c) > 0.0f ||
        (LDF32(chm + 0xd0) > 0.2f && LD8(chm + 0xd4) != 2)) return;
    if (cfire_set(c, chm, true, blue) && cfire_burning(chm))
        LOG("[coop] flame: contact lit our %s %s at %.3f m\n", w->name, flame_kind_name(flame_held_kind(chm)), sqrtf(d2));
}
// (net_frame, per figure, after gear_frame; rs is the player's fresh state)
static void flame_frame(Cpu *c, int f, const CoopState *rs, uint64_t pinfo) {
    static int colour = -1;
    FlameFig *a = &flf[f];
    if (load_count != a->loads) {  // (a save load: the effects went with the scene; the handles' memory stays)
        if (a->h) memset((void *)(uintptr_t)a->h, 0, 0x20);
        a->playing = false, a->actor = 0, a->id = 0, a->kind = FLAME_OUT, a->loads = load_count;
    }
    Pup *p = &fig[f].gear[COOP_GEAR_WEAPON];
    const CoopGear *g = &rs->gear[COOP_GEAR_WEAPON];
    bool want = flame_on() && cfire_code_ok() && !load_on && share_in_world() && fig[f].avatar &&
                (rs->flags & COOP_FLAG_IN_WORLD) && (rs->flags & COOP_FLAG_BURNING) && rs->area == local_area() &&
                flame_hand(g->bone) && p->o.actor && p->frames >= 3 && !strncmp(p->name, "Dm_Coop", 7) &&
                owned_alive(&p->o, pinfo);
    if (!want) {
        if (a->kind != FLAME_OUT) flame_stop(c, a);
        return;
    }
    uint64_t puppet = p->o.actor, now = plat_now_ns();
    if (colour < 0) colour = avx_sw("SAVAGEWIND_COOP_FLAMEKIND", &colour) ? 1 : 0;
    int native = rs->flags & COOP_FLAG_BLUE_FIRE ? FLAME_BLUE : FLAME_RED;
    flame_contact(c, a, puppet, g, native == FLAME_BLUE, now);
    int kind = colour ? native : FLAME_RED;
    uint32_t id = LD32(puppet + PROC_ID);
    if (a->kind != kind || a->actor != puppet || a->id != id || (a->playing && !avx_live(a->h))) flame_stop(c, a);
    if (a->kind == kind) return;
    if (!avx_user(puppet, AVX_ELINK)) {
        if (!a->said_noset) a->said_noset = true, LOG("[coop] flame: the weapon puppet has no effect set (overlay): no flame shown\n");
        return;
    }
    if (!a->h) a->h = (uint64_t)(uintptr_t)hle_alloc(0x20);
    if (!a->h) return;
    memset((void *)(uintptr_t)a->h, 0, 0x20);
    const char *key = kind == FLAME_BLUE ? "Chemical_BlueFire" : "Chemical_Fire";
    bool ok = avx_event_h(c, puppet, key, 0, a->h);
    a->playing = ok && avx_live(a->h);
    a->actor = puppet, a->id = id, a->kind = kind;
    static unsigned said;
    if (said++ < 40) LOG("[coop] flame: player %d's weapon burns: %s on %s %s\n", fig[f].pid, key, p->name, a->playing ? "playing" : "unavailable");
}
// (pups_drop: the figure goes) its flame ends with it
static void flame_drop(Cpu *c, int f) {
    if (flf[f].kind != FLAME_OUT || flf[f].playing) flame_stop(c, &flf[f]);
}
// (no world: the scene and its effects are gone) and (coop_reset: guest memory is gone)
static void flame_not_in_world(void) {
    for (int f = 0; f < FIGURES; f++) {
        if (flf[f].h) memset((void *)(uintptr_t)flf[f].h, 0, 0x20);
        uint64_t h = flf[f].h;
        memset(&flf[f], 0, sizeof flf[f]);
        flf[f].h = h;
    }
    memset(&flame_tx, 0, sizeof flame_tx);
}
static void flame_reset(void) {
    memset(flf, 0, sizeof flf);
    memset(&flame_tx, 0, sizeof flame_tx);
}
