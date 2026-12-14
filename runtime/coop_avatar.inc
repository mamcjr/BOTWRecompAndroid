// Part of runtime/coop.c (included there after coop_shots.inc, same translation unit; needs coop_world.inc's load_on /
// load_count, coop_share.inc's share_in_world / share_paused, coop_looks.inc's framepace_in_event): the polish on the other
// players' Links. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the
// Savage Wind Recomp contributors): runtime/coop/aim.inc, avatarsnd.inc, avatarfx.inc, eat.inc, champ.inc and the parts of
// avatar.inc named below. Everything is per figure (fig[f]: every other player, not only the partner).
//
// What is here, by how visible it is:
//  1. Aim (aim.inc): the sender sends where its look-at object aims (CoopState aim_*); each figure's Spine_1 is turned
//     that way by a bone-modifier node of our own on the avatar and on each of its armor puppets (the game applies the nodes
//     right after the animation). The figure draws the bow / throws / rune aims with the body leaning, as the player does.
//  2. Hurt flash (avatar.inc): COOP_FLAG_HURT rises when the sender's red damage colour is on; the figure and its armor puppets
//     fade the same red (uk_damage_color through the model's own setter).
//  3. Footsteps and landing sounds (avatarsnd.inc): while a figure is within AVX_STEP_NEAR_M of our Link, a helper actor
//     "PlayerFootStep" (the game's own, with the sound set of the player's footsteps) is put on the foot that lands and fires
//     the key; the ground comes from the sender's effect-set properties (COOP_ASTREE_FX), translated to the sound set's own
//     numbers by values learned from our own player. Works with the stock overlay (no sound set on the avatar needed).
//  4. Held items from the inventory (avatar.inc): the sender sends the CarryBox gear and up to COOP_HELD_ITEMS items in box
//     space; the figure shows Dm_CoopW_<item> puppets there. NEEDS those puppets in the overlay (see the report): without
//     them nothing shows.
//  5. Eating / drinking from the menu (eat.inc): the sender finds its pause-menu Link (PauseMenuPlayer) playing UseItem and
//     sends the case; the figure plays CoopEat<case> (single-clip AS the overlay has) until it ends. avx_eat_frame must be
//     called by figure_animate (it has to suppress the normal AS loop meanwhile).
//  6. Effects and sounds that need the avatar to have an effect set (ELink Player_GameRom) or a sound set (SLink): the sent
//     properties are written into them (fx_write / snd_write), water splash key, charge sparkles and the spin swirl,
//     Champion abilities (champ.inc), shock / freeze sounds, sword swing sounds on the weapon puppet. Each step checks the
//     actor has the set and does nothing when it has not: the stock Dm_CoopLinkE has none (coop_overlay.c removes "elink").
//  7. The hood folding the ears (avatar.inc ears_frame): needs coop/overlay/coop_ear_rotate.txt (armor name + degrees,
//     the overlay does not write it yet); inert without it.
//  8. The paraglider's wing-tip trails (avatar.inc glider_tail_key): the "Tail" key fired on the glider puppet after four
//     frames of a glide; the puppet is replaced when the glide ends (its effects go with it).
//
// Left out: ragdoll pose (ragdoll.inc: 22 bone modifiers per figure and per armor puppet, never freed, built on the
// reference's per-avatar model state; the avatar keeps the stiff pose when tumbling), swim ripples (InWater: the reference
// never got it to show), weapon-puppet effects (Blur_Default / SpearAttack), the elemental status visuals (nothing here sets
// COOP_FLAG_LINK_*), the burning torch (COOP_FLAG_BURNING) and the tunic colour (avatar.inc looks). The AS inputs are written
// once at the start of a frame, not again after the NPC class's own update (no hook).
//
// Rules: nothing is sent, applied or touched while a save loads (load_on) or before the world has been up for
// SHARE_SETTLE_NS; a save load or a new actor drops every per-figure state (the nodes are never reused: an actor still being
// deleted may hold ours in its list); no actor is made or deleted during an event or a menu. Game code: 1.9.0 only
// (coop.c's code_matches); the bone-modifier calls are first-word checked below, the others are as the reference has them.
// Switches (SAVAGEWIND_COOP_<NAME>=0 turns one off, as the reference): AIM, HURT_FLASH, SOUNDS, STEPS, SWINGSND, STATUSFX,
// HELDITEMS, EAT, CHAMP, EARS, FXPROPS, SPLASH, CHARGEFX, GLIDERTAILKEY, SNDENUM.
//
// Game side (1.9.0): the actor's look-at object = **(actor + 0x5a0): +0x18 world target, +0x9c u16 bit 0x10 battle mode,
// +0xe4 u32 bit 2 look request / 0x40 no yaw / 0x80 no pitch, +0x28 node count, +0x30 nodes of 0x180 bytes (+0x134 yaw,
// +0x138 pitch, radians). The bone-modifier node (0x140 bytes here; ctor 0x10966cc, name 0x1096be4, add 0x1533770(actor,
// node, 0), del 0x1096e48(node, actor + 0x4d8)): +8 = 1 once bound to its bone, +0x68 its 3x4 bone-local matrix. XLink: the
// actor's handle at +0x568, +0x48 the effect user instance, +0x50 the sound one (property defs *(ui+0x30), values ui+0x70,
// dirty bits ui+0x68); 0x159f00c(actor, key, 0 effects / 1 sounds / 2 both, handle) fires a key; an effect handle is
// {effect *, generation} (live when effect+0x20 == generation), 0x56d010(handle) kills it. The player: +0x1da4 float
// damage-colour frames left, +0x88 the carried actor, +0x1f94 spin-charge level, +0x1cd0 / 0x1cd4 / 0x1ccc Urbosa / Daruk /
// Revali counts (timers +0x1e10 / 0x1e04 / 0x1df8, Mipha's +0x1e1c, Revali's launch byte +0x1cbe), the champion effect
// handles +0x2350 / 0x2360 / 0x2370 / 0x2380. A model unit's damage colour: 0x124d110(0, model, float[4] *).

#define AVX_BMOD_CTOR 0x70010966ccull
#define AVX_BMOD_NAME 0x7001096be4ull
#define AVX_BMOD_ADD 0x7001533770ull
#define AVX_BMOD_DEL 0x7001096e48ull
#define AVX_XLINK_EVENT 0x700159f00cull
#define AVX_FX_KILL 0x700056d010ull
#define AVX_DAMAGE_COLOR 0x700124d110ull
#define AVX_AS_RES_CTX 0x70014a4d3cull
#define AVX_ELINK 0x48
#define AVX_SLINK 0x50
#define AVX_TYPE_FLOAT 2
#define AVX_STEP_NEAR_M 40.0f
#define AVX_AIM_UP_MAX 50.0f  // (Player_Link.bbonectrl battle limits: up 50, down 70, sideways 45)
#define AVX_AIM_DOWN_MAX 70.0f
#define AVX_AIM_SIDE_MAX 45.0f
#define AVX_HURT_NS 800000000ull  // (24 frames at the game's 30 fps)
#define AVX_EAT_KIND 62           // (UseItemSelector's AS input kind)
#define AVX_HANDLES 7             // (effect handles of 0x20 bytes per figure: champion 0..3, one-shot 4, spin 5, shock 6)
#define AVX_EAR_ROWS 160

static bool avx_sw(const char *env, int *cache) {  // (on unless "=0", read once)
    if (*cache < 0) {
        const char *e = getenv(env);
        *cache = !(e && !strcmp(e, "0"));
    }
    return *cache;
}
#define AVX_ON(name) ({ static int avx_c_ = -1; avx_sw("SAVAGEWIND_COOP_" name, &avx_c_); })

static float avx_f32(uint64_t a) { float f; memcpy(&f, (const void *)(uintptr_t)a, 4); return f; }
static bool avx_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

// The bone-modifier functions as 1.9.0 has them (the reference's ears_on check); false: aim and ears stay off.
static bool avx_bmod_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(AVX_BMOD_CTOR)) == 0xa9be7bfdu && LD32(G(AVX_BMOD_NAME)) == 0x39402008u && LD32(G(AVX_BMOD_ADD)) == 0x2a0203e8u;
        if (!ok) LOG("[coop] avatar: the bone-modifier code differs: aim and ears off\n");
    }
    return ok;
}

// ---- small maths
static void avx_orthonormal(float r[9]) {  // (the rotation's columns made orthonormal again)
    float x[3] = {r[0], r[3], r[6]}, y[3] = {r[1], r[4], r[7]}, z[3] = {r[2], r[5], r[8]};
    float n = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    if (!(n > 1e-4f)) return;
    for (int i = 0; i < 3; i++) z[i] /= n;
    float d = y[0] * z[0] + y[1] * z[1] + y[2] * z[2];
    for (int i = 0; i < 3; i++) y[i] -= d * z[i];
    n = sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
    if (!(n > 1e-4f)) return;
    for (int i = 0; i < 3; i++) y[i] /= n;
    x[0] = y[1] * z[2] - y[2] * z[1], x[1] = y[2] * z[0] - y[0] * z[2], x[2] = y[0] * z[1] - y[1] * z[0];
    for (int i = 0; i < 3; i++) r[i * 3] = x[i], r[i * 3 + 1] = y[i], r[i * 3 + 2] = z[i];
}
// Rotation by ang radians about the unit axis u through point p, as a 3x4 matrix.
static void avx_rot_about(const float u[3], float ang, const float p[3], float o[12]) {
    float cs = cosf(ang), sn = sinf(ang), t = 1 - cs, x = u[0], y = u[1], z = u[2];
    float r[9] = {t * x * x + cs, t * x * y - sn * z, t * x * z + sn * y,
                  t * x * y + sn * z, t * y * y + cs, t * y * z - sn * x,
                  t * x * z - sn * y, t * y * z + sn * x, t * z * z + cs};
    for (int i = 0; i < 3; i++) {
        o[i * 4] = r[i * 3], o[i * 4 + 1] = r[i * 3 + 1], o[i * 4 + 2] = r[i * 3 + 2];
        o[i * 4 + 3] = p[i] - (r[i * 3] * p[0] + r[i * 3 + 1] * p[1] + r[i * 3 + 2] * p[2]);
    }
}

// ---- state
typedef struct { uint64_t node, actor; uint32_t id; int tries; bool on, failed; } AvNode;
typedef struct { uint64_t ui; int idx[COOP_FX_PROPS], type[COOP_FX_PROPS], found; } AvMap;
typedef struct {
    uint64_t actor;  // the avatar actor this state is for (a new one, or a save load: all dropped)
    uint32_t id, loads;
    // aim
    AvNode aim, aim_pup[COOP_ARMOR_SLOTS];
    float aim_pitch, aim_yaw, aim_az, aim_d[12];
    bool aim_have_d;
    uint64_t aim_ns;
    // ears
    AvNode ear[2];
    char ear_shown[40];
    // hurt flash
    bool hurt_was, hurt_lit;
    uint64_t hurt_ns;
    // held items
    Pup held[COOP_HELD_ITEMS];
    // the paraglider's trails
    uint64_t gt_actor;
    uint32_t gt_id;
    int gt_frames;
    bool gt_fired;
    // effect / sound sets
    AvMap fxmap, sndmap, stepmap;
    bool swim_was;
    // footsteps
    Pup step;
    float st_floor[2], st_prev_pos[3];
    bool st_up[2];
    uint64_t st_last_ns[2], st_land_ns, st_prev_ns;
    uint16_t st_as;
    uint8_t st_seq;
    // swings, status
    uint16_t sw_was[2];
    uint8_t sw_seq[2], ss_was;
    // charge sparkles
    bool cf_armed;
    unsigned cf_last;
    uint8_t cf_seq_was;
    uint16_t cf_as_was;
    // champion abilities
    bool ch_on[4], ch_init;
    uint8_t ch_count;
    uint16_t ch_use_was;
    uint64_t ch_retry[4];
} AvFig;
static AvFig avf[FIGURES];
static uint64_t avx_hmem[FIGURES];  // (effect handles: guest memory, never freed)
static uint64_t avx_key_mem, avx_color_mem;
static AvMap avx_fxp, avx_sndp;     // our own player's effect and sound sets (the ground numbers are learned from them)
static struct { int n; int32_t e[48], s[48]; } avx_enum[COOP_FX_PROPS];
static const char *const avx_fx_names[COOP_FX_PROPS] = {
    "サブマテリアル", "パラセイル中の高度", "マテリアル", "モデル表示状態", "上昇気流", "受けている風の上向きの強さ",
    "受ける風の強さ", "地面の濡れ具合", "垂直速度", "壁登り角度", "水マテリアル", "水平速度", "深さ(Rea)", "滝の中",
    "濡れ具合", "状態", "盾サーフィン時の盾角度", "速度"};

typedef struct {  // (what one figure's pass shares)
    Cpu *c;
    int f;
    uint64_t pinfo, actor, now;
    CoopState r;
    CoopAsTree t;
    double age, tage;
    bool have, have_t, quiet;
} AvCtx;

static uint64_t avx_handle(int f, int k) {
    if (!avx_hmem[f]) avx_hmem[f] = (uint64_t)(uintptr_t)hle_alloc(0x20 * AVX_HANDLES);
    return avx_hmem[f] ? avx_hmem[f] + (uint64_t)k * 0x20 : 0;
}
static const char *avx_body_as(const AvCtx *x) {
    return x->have_t && x->t.as[0] && x->t.as[0] < as_count ? as_names[x->t.as[0]] : "";
}

// ---- XLink: property sets and events
static uint64_t avx_user(uint64_t actor, unsigned off) {
    uint64_t lh = in_window(actor) ? LD64(actor + 0x568) : 0, ui = in_window(lh) ? LD64(lh + off) : 0;
    return in_window(ui) && in_window(LD64(ui + 0x30)) && in_window(LD64(ui + 0x70)) ? ui : 0;
}
// Where our names sit in a user instance's property table (cached by instance); false: none of them.
static bool avx_map(uint64_t ui, AvMap *m, const char *who) {
    if (!ui) return false;
    if (m->ui == ui) return m->found > 0;
    memset(m, 0, sizeof *m);
    m->ui = ui;
    uint64_t tb = LD64(ui + 0x30), defs = LD64(tb + 0x48);
    unsigned n = LD32(tb + 0x44) & 0xffff;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        m->idx[i] = -1;
        for (unsigned j = 0; j < n && j < 256 && in_window(defs); j++) {
            uint64_t d = LD64(defs + j * 8), nm = in_window(d) ? LD64(d + 0x10) : 0;
            if (in_window(nm) && !strcmp((const char *)(uintptr_t)nm, avx_fx_names[i])) {
                m->idx[i] = (int)j, m->type[i] = (int)LD32(d + 0x60), m->found++;
                break;
            }
        }
    }
    LOG("[coop] avatar fx: %s set %llx: %d of %d properties found (%u defined)\n", who, (unsigned long long)ui, m->found,
        COOP_FX_PROPS, n);
    return m->found > 0;
}
// The type of property i as the sent value has it: the avatar's own set when it has one, else our player's (the same set)
static int avx_ftype(const AvFig *a, int i) {
    if (a->fxmap.ui && a->fxmap.idx[i] >= 0) return a->fxmap.type[i];
    return avx_fxp.found > 0 && avx_fxp.idx[i] >= 0 ? avx_fxp.type[i] : -1;
}
// The sent values into one mapped set (by name)
static void avx_write(const AvMap *m, const CoopAsTree *t) {
    uint64_t ui = m->ui, vals = LD64(ui + 0x70), dirty = 0;
    if (!in_window(vals)) return;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        int k = m->idx[i];
        if (k < 0 || k >= 64 || !(t->fx_mask >> i & 1)) continue;
        uint32_t v = t->fx[i];
        if (m->type[i] == AVX_TYPE_FLOAT) {
            float fv;
            memcpy(&fv, &v, 4);
            if (!isfinite(fv)) continue;
        }
        if (LD32(vals + (uint64_t)k * 4) != v) ST32(vals + (uint64_t)k * 4, v), dirty |= 1ull << (k & 63);
    }
    if (dirty) ST64(ui + 0x68, LD64(ui + 0x68) | dirty);
}
// One property of a set by name: its index (-1: none) and type
static int avx_prop(uint64_t ui, const char *name, int *type) {
    if (!ui) return -1;
    uint64_t tb = LD64(ui + 0x30), defs = in_window(tb) ? LD64(tb + 0x48) : 0;
    unsigned n = in_window(tb) ? LD32(tb + 0x44) & 0xffff : 0;
    for (unsigned j = 0; j < n && j < 64 && in_window(defs); j++) {
        uint64_t d = LD64(defs + j * 8), nm = in_window(d) ? LD64(d + 0x10) : 0;
        if (in_window(nm) && !strcmp((const char *)(uintptr_t)nm, name)) {
            if (type) *type = (int)LD32(d + 0x60);
            return (int)j;
        }
    }
    return -1;
}
static void avx_set_raw(uint64_t ui, int k, uint32_t v) {
    uint64_t vals = LD64(ui + 0x70);
    if (k < 0 || k >= 64 || !in_window(vals) || LD32(vals + (uint64_t)k * 4) == v) return;
    ST32(vals + (uint64_t)k * 4, v);
    ST64(ui + 0x68, LD64(ui + 0x68) | 1ull << (k & 63));
}
static void avx_set_float(uint64_t ui, const char *name, float fv) {
    int type = -1, k = avx_prop(ui, name, &type);
    if (k < 0 || !isfinite(fv)) return;
    uint32_t v;
    if (type == AVX_TYPE_FLOAT) memcpy(&v, &fv, 4);
    else v = (uint32_t)(int32_t)fv;
    avx_set_raw(ui, k, v);
}
static void avx_set_int(uint64_t ui, const char *name, int32_t val) {
    int type = -1, k = avx_prop(ui, name, &type);
    if (k < 0) return;
    uint32_t v = (uint32_t)val;
    if (type == AVX_TYPE_FLOAT) {
        float fv = (float)val;
        memcpy(&v, &fv, 4);
    }
    avx_set_raw(ui, k, v);
}
// mode 0: the effect set, 1: the sound set, 2: both (what the user instances there are). False: nothing to fire at.
static bool avx_event_h(Cpu *c, uint64_t actor, const char *key, int mode, uint64_t handle) {
    if (!avx_key_mem) avx_key_mem = (uint64_t)(uintptr_t)hle_alloc(0x80);
    if (!avx_key_mem || !in_window(actor) || strlen(key) >= 0x80) return false;
    bool e = avx_user(actor, AVX_ELINK) != 0, snd = avx_user(actor, AVX_SLINK) != 0;
    if (mode == 0 ? !e : mode == 1 ? !snd : !(e || snd)) return false;
    if (mode == 2 && !(e && snd)) mode = e ? 0 : 1;
    memcpy((void *)(uintptr_t)avx_key_mem, key, strlen(key) + 1);
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = avx_key_mem, c->x[2] = (uint64_t)mode, c->x[3] = handle;
    guest_call(c, G(AVX_XLINK_EVENT));
    *c = saved;
    return true;
}
static bool avx_event(Cpu *c, uint64_t actor, const char *key, int mode) { return avx_event_h(c, actor, key, mode, 0); }
static uint64_t avx_live(uint64_t h) {  // (an effect handle carries a generation from the effect pool)
    if (!h || !in_window(h)) return 0;
    uint64_t fx = LD64(h);
    return in_window(fx) && in_window(fx + 0x194) && LD32(fx + 0x20) == LD32(h + 8) ? fx : 0;
}
static void avx_kill(Cpu *c, uint64_t h) {
    if (!avx_live(h)) return;
    Cpu saved = *c;
    c->x[0] = h;
    guest_call(c, G(AVX_FX_KILL));  // (checks the id itself)
    *c = saved;
}

// ---- our own player's sets: the sound set numbers the grounds differently from the effect set (the sent values are the
// sender's effect set's); learned from our own player, whose two sets hold both numbers of the ground he stands on.
static bool avx_ground_prop(int i) {
    return !strcmp(avx_fx_names[i], "マテリアル") || !strcmp(avx_fx_names[i], "サブマテリアル") || !strcmp(avx_fx_names[i], "水マテリアル");
}
static void avx_learn(uint64_t pa) {
    if (!AVX_ON("SNDENUM") || !AVX_ON("SOUNDS") || !in_window(pa) || !avx_map(avx_user(pa, AVX_ELINK), &avx_fxp, "player") ||
        !avx_map(avx_user(pa, AVX_SLINK), &avx_sndp, "player sound"))
        return;
    uint64_t ev = LD64(avx_fxp.ui + 0x70), sv = LD64(avx_sndp.ui + 0x70);
    if (!in_window(ev) || !in_window(sv)) return;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        int ke = avx_fxp.idx[i], ks = avx_sndp.idx[i];
        if (ke < 0 || ks < 0 || avx_fxp.type[i] == AVX_TYPE_FLOAT || avx_sndp.type[i] == AVX_TYPE_FLOAT) continue;
        int32_t e = (int32_t)LD32(ev + (uint64_t)ke * 4), s = (int32_t)LD32(sv + (uint64_t)ks * 4);
        int j;
        for (j = 0; j < avx_enum[i].n && avx_enum[i].e[j] != e; j++) {}
        if (j < avx_enum[i].n) {
            avx_enum[i].s[j] = s;  // (both sets update in the same frame: the last pair wins)
            continue;
        }
        if (j >= 48) continue;
        avx_enum[i].e[j] = e, avx_enum[i].s[j] = s, avx_enum[i].n++;
        static unsigned said;
        if (said++ < 40) LOG("[coop] avatar snd: %s: effect value %d = sound value %d (learned from our player)\n", avx_fx_names[i], e, s);
    }
}
// The tree's values as the sound set `m` numbers them (whole-number properties translated)
static void avx_translate(const AvFig *a, const AvMap *m, const CoopAsTree *t, CoopAsTree *out) {
    *out = *t;
    if (!AVX_ON("SNDENUM")) return;
    uint64_t sv = in_window(avx_sndp.ui) ? LD64(avx_sndp.ui + 0x70) : 0;
    if (!in_window(sv)) sv = 0;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        if (m->idx[i] < 0 || !(t->fx_mask >> i & 1)) continue;
        int st = avx_ftype(a, i);
        if (st < 0) { out->fx_mask &= ~(1u << i); continue; }
        bool sent_float = st == AVX_TYPE_FLOAT, want_float = m->type[i] == AVX_TYPE_FLOAT;
        if (sent_float && want_float) continue;
        if (sent_float != want_float) {  // (a float in one set, a whole number in the other)
            float fv;
            if (sent_float) memcpy(&fv, &t->fx[i], 4), out->fx[i] = (uint32_t)(int32_t)(isfinite(fv) && fabsf(fv) <= 1000000.0f ? fv : 0);
            else fv = (float)(int32_t)t->fx[i], memcpy(&out->fx[i], &fv, 4);
            continue;
        }
        int32_t e = (int32_t)t->fx[i];
        int j;
        for (j = 0; j < avx_enum[i].n && avx_enum[i].e[j] != e; j++) {}
        if (j < avx_enum[i].n) out->fx[i] = (uint32_t)avx_enum[i].s[j];
        else if (avx_ground_prop(i) && sv && avx_sndp.idx[i] >= 0) out->fx[i] = LD32(sv + (uint64_t)avx_sndp.idx[i] * 4);  // (ours: the partner is near)
        else out->fx_mask &= ~(1u << i);
    }
}
// The sent effect property `name` as a float (false: not sent, or not a float)
static bool avx_rx_float(const AvFig *a, const AvCtx *x, const char *name, float *out) {
    if (!x->have_t || !(x->t.flags & COOP_ASTREE_FX)) return false;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        if (strcmp(avx_fx_names[i], name)) continue;
        if (!(x->t.fx_mask >> i & 1) || avx_ftype(a, i) != AVX_TYPE_FLOAT) return false;
        memcpy(out, &x->t.fx[i], 4);
        return isfinite(*out);
    }
    return false;
}
// The sent whole-number property `name` in the sound set's numbers (false: unknown)
static bool avx_rx_snd_enum(const AvFig *a, const AvCtx *x, const char *name, int32_t *out) {
    if (!x->have_t || !(x->t.flags & COOP_ASTREE_FX)) return false;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        if (strcmp(avx_fx_names[i], name)) continue;
        int st = avx_ftype(a, i);
        if (!(x->t.fx_mask >> i & 1) || st < 0 || st == AVX_TYPE_FLOAT) return false;
        int32_t e = (int32_t)x->t.fx[i];
        if (!AVX_ON("SNDENUM")) { *out = e; return true; }
        for (int j = 0; j < avx_enum[i].n; j++)
            if (avx_enum[i].e[j] == e) { *out = avx_enum[i].s[j]; return true; }
        return false;
    }
    return false;
}

// ---- bone-modifier nodes (the game applies them after the animation: bone world matrix M -> M * D, D at node+0x68)
static uint64_t avx_node_make(Cpu *c, const char *bone) {
    size_t len = strlen(bone);
    if (len >= 0x30) return 0;
    uint64_t m = (uint64_t)(uintptr_t)hle_alloc(0x140);
    if (!m) return 0;
    memset((void *)(uintptr_t)m, 0, 0x140);
    Cpu saved = *c;
    c->x[0] = m;
    guest_call(c, G(AVX_BMOD_CTOR));
    *c = saved;
    memcpy((void *)(uintptr_t)(m + 0x110), bone, len + 1);  // (the name and its SafeString: kept by pointer)
    ST64(m + 0x100, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(m + 0x108, m + 0x110);
    c->x[0] = m, c->x[1] = m + 0x100;
    guest_call(c, G(AVX_BMOD_NAME));
    *c = saved;
    return m;
}
// Links a node for `bone` into `actor`'s list; true when bound. A new actor gets a node of its own (an old actor, still
// being deleted, may hold ours in its list: the memory is never reused). A model without the bone is tried three times.
static bool avx_node_link(Cpu *c, AvNode *n, uint64_t actor, const char *bone) {
    uint32_t id = LD32(actor + PROC_ID);
    if (n->actor != actor || n->id != id) memset(n, 0, sizeof *n), n->actor = actor, n->id = id;
    if (n->on) return true;
    if (n->failed) return false;
    if (!n->node && !(n->node = avx_node_make(c, bone))) {
        n->failed = true;
        return false;
    }
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = n->node, c->x[2] = 0;
    guest_call(c, G(AVX_BMOD_ADD));
    *c = saved;
    n->on = LD8(n->node + 8) != 0;
    if (!n->on) n->node = 0, n->failed = ++n->tries >= 3 ? true : false;
    return n->on;
}
// An actor that is gone (or not ours any more) keeps the node in its own list: the node is abandoned (never reused).
static void avx_node_unlink(Cpu *c, AvNode *n, bool actor_ok) {
    if (n->on && actor_ok) {
        Cpu saved = *c;
        c->x[0] = n->node, c->x[1] = n->actor + 0x4d8;
        guest_call(c, G(AVX_BMOD_DEL));
        *c = saved;
        n->on = false;
    } else if (n->on) {
        memset(n, 0, sizeof *n);
    }
}

// ---- 1. aim
static uint64_t avx_look_obj(uint64_t actor) {
    uint64_t h = in_window(actor) ? LD64(actor + 0x5a0) : 0, o = in_window(h) ? LD64(h) : 0;
    return in_window(o) && in_window(o + 0x100) ? o : 0;
}
// The chest (Spine_2, else 1.2 m above the actor) and the body's horizontal forward / right (unit) from its matrix.
static bool avx_aim_frame_of(Cpu *c, uint64_t actor, float chest[3], float fwd[3], float right[3]) {
    const float *m = (const float *)(uintptr_t)(actor + ACTOR_MTX);
    float b[12];
    if (bone_matrix(c, actor, "Spine_2", b)) chest[0] = b[3], chest[1] = b[7], chest[2] = b[11];
    else chest[0] = m[3], chest[1] = m[7] + 1.2f, chest[2] = m[11];
    float fl = sqrtf(m[2] * m[2] + m[10] * m[10]);
    if (!(fl > 1e-3f) || !isfinite(chest[0] + chest[1] + chest[2])) return false;
    fwd[0] = m[2] / fl, fwd[1] = 0, fwd[2] = m[10] / fl;
    right[0] = fwd[2], right[1] = 0, right[2] = -fwd[0];
    return true;
}
// (sender) the player's aim, or aim_flags 0. The game turns only its battle spine node, hardly sideways; the angles it
// applied to that node are sent (the direction to the target gave wild yaws when aiming steeply).
static void avx_local_aim(Cpu *c, uint64_t pa, CoopState *s) {
    s->aim_pitch = 0, s->aim_yaw = 0, s->aim_flags = 0;
    uint64_t o = AVX_ON("AIM") && avx_bmod_ok() ? avx_look_obj(pa) : 0;
    if (!o) return;
    uint32_t f = LD32(o + 0xe4);
    if (!(f & 2) || !(LD16(o + 0x9c) & 0x10)) return;
    float t[3], ch[3], fw[3], rt[3];
    memcpy(t, (void *)(uintptr_t)(o + 0x18), 12);
    if (!isfinite(t[0] + t[1] + t[2]) || !avx_aim_frame_of(c, pa, ch, fw, rt)) return;
    float d[3] = {t[0] - ch[0], t[1] - ch[1], t[2] - ch[2]};
    float h = sqrtf(d[0] * d[0] + d[2] * d[2]);
    if (!(h + fabsf(d[1]) > 0.1f)) return;
    float pitch = atan2f(d[1], h) * 57.29578f, yaw = atan2f(d[0] * rt[0] + d[2] * rt[2], d[0] * fw[0] + d[2] * fw[2]) * 57.29578f;
    float az = yaw;  // (the aim's direction from the body's heading, degrees)
    int cnt = (int)LD32(o + 0x28);
    uint64_t arr = LD64(o + 0x30);
    float best = -1;
    for (int k = 0; in_window(arr) && in_window(arr + 0x180 * 8) && k < cnt && k < 8; k++) {
        float ny = avx_f32(arr + (uint64_t)k * 0x180 + 0x134), np = avx_f32(arr + (uint64_t)k * 0x180 + 0x138);
        if (!isfinite(ny) || !isfinite(np) || fabsf(ny) > 3.2f || fabsf(np) > 3.2f) continue;
        if (fabsf(ny) + fabsf(np) > best) best = fabsf(ny) + fabsf(np), pitch = np * 57.29578f, yaw = ny * 57.29578f;
    }
    pitch = pitch > 90 ? 90 : pitch < -90 ? -90 : pitch;
    yaw = yaw > 127 ? 127 : yaw < -127 ? -127 : yaw;
    // (horseback, the game's no-yaw flag: the spine only tips, about an axis turned toward the aim; aim_yaw carries that
    // azimuth / 2)
    if (f & 0x40) yaw = az * 0.5f;
    s->aim_pitch = (int8_t)lrintf(pitch), s->aim_yaw = (int8_t)lrintf(yaw);
    s->aim_flags = COOP_AIM_ON | (f & 0x80 ? 0 : COOP_AIM_PITCH) | (f & 0x40 ? 0 : COOP_AIM_YAW);
}

static void avx_aim_unlink(AvCtx *x, AvFig *a) {
    avx_node_unlink(x->c, &a->aim, true);
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        Pup *p = &fig[x->f].pup[i];
        avx_node_unlink(x->c, &a->aim_pup[i], p->o.actor == a->aim_pup[i].actor && owned_alive(&p->o, x->pinfo));
    }
    a->aim_have_d = false;
}
static void avx_aim_pups(AvCtx *x, AvFig *a, const float dn[12]) {
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        Pup *p = &fig[x->f].pup[i];
        if (!p->o.actor || p->frames < 6 || !owned_alive(&p->o, x->pinfo)) continue;
        if (avx_node_link(x->c, &a->aim_pup[i], p->o.actor, "Spine_1"))  // (no Spine_1 in its model: left alone)
            memcpy((void *)(uintptr_t)(a->aim_pup[i].node + 0x68), dn, 48);
    }
}
// Receiver: D = M^-1 * R * M, R = the aim's turn about the bone's origin (pitch about the body's right, then yaw about up).
// The bone as read already carries last frame's D, so M = read * D_prev^-1 (else the turn feeds back on itself).
static void avx_aim_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("AIM") || !avx_bmod_ok()) return;
    Cpu *c = x->c;
    int pitch = 0, yaw = 0, fl = 0;
    if (x->have && x->age < 0.5) pitch = x->r.aim_pitch, yaw = x->r.aim_yaw, fl = x->r.aim_flags;
    double dt = a->aim_ns && x->now > a->aim_ns ? (x->now - a->aim_ns) / 1e9 : 1 / 60.0;
    a->aim_ns = x->now;
    float k = (float)(dt * 12 > 1 ? 1 : dt * 12);
    float tp = (fl & COOP_AIM_ON) && (fl & COOP_AIM_PITCH) ? (float)pitch : 0, ty = (fl & COOP_AIM_ON) && (fl & COOP_AIM_YAW) ? (float)yaw : 0;
    tp = tp > AVX_AIM_UP_MAX ? AVX_AIM_UP_MAX : tp < -AVX_AIM_DOWN_MAX ? -AVX_AIM_DOWN_MAX : tp;
    ty = ty > AVX_AIM_SIDE_MAX ? AVX_AIM_SIDE_MAX : ty < -AVX_AIM_SIDE_MAX ? -AVX_AIM_SIDE_MAX : ty;
    if (!a->aim.on) a->aim_pitch = 0, a->aim_yaw = 0;
    a->aim_pitch += (tp - a->aim_pitch) * k, a->aim_yaw += (ty - a->aim_yaw) * k;
    float taz = (fl & COOP_AIM_ON) && !(fl & COOP_AIM_YAW) ? 2.0f * (float)yaw : 0, daz = taz - a->aim_az;
    daz -= 360.0f * floorf((daz + 180.0f) / 360.0f);  // (the short way round)
    if (!a->aim.on) a->aim_az = taz;
    else a->aim_az += daz * k;
    a->aim_az -= 360.0f * floorf((a->aim_az + 180.0f) / 360.0f);
    if (!(fl & COOP_AIM_ON)) {  // (eased back to straight: off)
        if (a->aim.on && fabsf(a->aim_pitch) < 0.5f && fabsf(a->aim_yaw) < 0.5f) avx_aim_unlink(x, a);
        if (!a->aim.on) return;
    } else if (!avx_node_link(c, &a->aim, x->actor, "Spine_1")) {
        return;
    }
    float sp[12], inv[12], ch[3], fw[3], rt[3], r1[12], r2[12], r[12], t1[12], d[12], dinv[12], rd[12];
    if (!bone_matrix(c, x->actor, "Spine_1", rd) || !avx_aim_frame_of(c, x->actor, ch, fw, rt)) {
        avx_aim_unlink(x, a);  // (no good bone: off rather than a stale turn)
        return;
    }
    if (a->aim_have_d && mtx_inv(a->aim_d, dinv)) mtx_mul(rd, dinv, sp);
    else memcpy(sp, rd, sizeof sp);
    if (!mtx_inv(sp, inv)) return;
    float o[3] = {sp[3], sp[7], sp[11]}, up[3] = {0, 1, 0};
    if (a->aim_az != 0) {  // (horseback: tip about the aim's own side axis)
        float ca = cosf(a->aim_az / 57.29578f), sa = sinf(a->aim_az / 57.29578f);
        float af[3] = {ca * fw[0] + sa * rt[0], 0, ca * fw[2] + sa * rt[2]};
        rt[0] = af[2], rt[1] = 0, rt[2] = -af[0];
    }
    avx_rot_about(rt, -a->aim_pitch / 57.29578f, o, r1);  // (about up x fwd a positive angle tips forward down)
    avx_rot_about(up, a->aim_yaw / 57.29578f, o, r2);
    mtx_mul(r2, r1, r);
    mtx_mul(inv, r, t1);
    mtx_mul(t1, sp, d);
    float r9[9] = {d[0], d[1], d[2], d[4], d[5], d[6], d[8], d[9], d[10]};
    avx_orthonormal(r9);  // (a pure turn: no scale creeping in)
    float dn[12] = {r9[0], r9[1], r9[2], 0, r9[3], r9[4], r9[5], 0, r9[6], r9[7], r9[8], 0};
    for (int i = 0; i < 12; i++)
        if (!isfinite(dn[i])) { avx_aim_unlink(x, a); return; }
    memcpy((void *)(uintptr_t)(a->aim.node + 0x68), dn, sizeof dn);
    memcpy(a->aim_d, dn, sizeof dn);
    avx_aim_pups(x, a, dn);
    a->aim_have_d = true;
    static unsigned said;
    if ((fl & COOP_AIM_ON) && said++ % 240 == 0)
        LOG("[coop] avatar aim: player %d spine pitch %.0f yaw %.0f (sent %d %d flags %d)\n", fig[x->f].pid, a->aim_pitch, a->aim_yaw, pitch, yaw, fl);
}

// ---- 7. ears under a hood: ArmorHead.EarRotate of the head armor the other player wears (degrees x y z), turned into the
// Ear_L / Ear_R bones by two nodes of our own. The table comes from the overlay's coop_ear_rotate.txt.
static struct { int rows; struct { char name[40]; float deg[3]; } row[AVX_EAR_ROWS]; } avx_ears = {.rows = -1};
static void avx_ears_load(void) {
    avx_ears.rows = 0;
    FILE *fp = fopen(OVERLAY_DIR "/coop_ear_rotate.txt", "r");
    char line[160];
    while (fp && avx_ears.rows < AVX_EAR_ROWS && fgets(line, sizeof line, fp)) {
        char n[64];
        float dx, dy, dz;
        if (sscanf(line, "%63s %f %f %f", n, &dx, &dy, &dz) == 4 && strlen(n) < sizeof avx_ears.row[0].name && isfinite(dx) &&
            isfinite(dy) && isfinite(dz) && fabsf(dx) <= 180 && fabsf(dy) <= 180 && fabsf(dz) <= 180) {
            snprintf(avx_ears.row[avx_ears.rows].name, sizeof avx_ears.row[0].name, "%s", n);
            avx_ears.row[avx_ears.rows].deg[0] = dx, avx_ears.row[avx_ears.rows].deg[1] = dy, avx_ears.row[avx_ears.rows].deg[2] = dz;
            avx_ears.rows++;
        }
    }
    if (fp) fclose(fp);
    LOG("[coop] avatar ears: %d head armors fold the ears%s\n", avx_ears.rows, fp ? "" : " (no coop_ear_rotate.txt in the overlay)");
}
static void avx_ears_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("EARS") || !avx_bmod_ok()) return;
    if (avx_ears.rows < 0) avx_ears_load();
    if (!avx_ears.rows) return;
    const float *deg = NULL;
    const char *head = x->have ? x->r.armor[0] : "";
    for (int i = 0; i < avx_ears.rows && head[0]; i++)
        if (!strcmp(avx_ears.row[i].name, head)) deg = avx_ears.row[i].deg;
    if (!deg && !a->ear[0].on) return;  // (never folded: nothing to undo, no node made)
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (deg) {
        const float rad = 3.14159265f / 180;
        float sx = sinf(deg[0] * rad), sy = sinf(deg[1] * rad), sz = sinf(deg[2] * rad);
        float cx = cosf(deg[0] * rad), cy = cosf(deg[1] * rad), cz = cosf(deg[2] * rad);
        float rot[12] = {cy * cz, sx * sy * cz - sz * cx, sx * sz + sy * cx * cz, 0,
                         sz * cy, cx * cz + sz * sx * sy, -(sx * cz) + sy * sz * cx, 0,
                         -sy, sx * cy, cx * cy, 0};
        memcpy(m, rot, sizeof m);
    }
    if (strcmp(a->ear_shown, deg ? head : "")) {
        snprintf(a->ear_shown, sizeof a->ear_shown, "%s", deg ? head : "");
        LOG("[coop] avatar ears: player %d: %s\n", fig[x->f].pid, deg ? head : "not folded");
    }
    static const char *const bones[2] = {"Ear_L", "Ear_R"};
    for (int k = 0; k < 2; k++)
        if (avx_node_link(x->c, &a->ear[k], x->actor, bones[k])) memcpy((void *)(uintptr_t)(a->ear[k].node + 0x68), m, sizeof m);
}

// ---- 2. the red hurt flash: the player's damage colour fades 24 frames from (1, 0.15, 0.1, 0.5)
static void avx_model_color(Cpu *c, uint64_t actor, const float col[4]) {
    uint64_t model = in_window(actor) ? LD64(actor + ACTOR_MODEL) : 0;
    if (!in_window(model) || !in_window(LD64(model + 0x40)) || (int)LD32(model + 0x38) <= 0) return;
    if (!avx_color_mem) avx_color_mem = (uint64_t)(uintptr_t)hle_alloc(0x10);
    if (!avx_color_mem) return;
    memcpy((void *)(uintptr_t)avx_color_mem, col, 16);
    Cpu saved = *c;
    c->x[0] = 0, c->x[1] = model, c->x[2] = avx_color_mem;
    guest_call(c, G(AVX_DAMAGE_COLOR));
    *c = saved;
}
static void avx_hurt_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("HURT_FLASH")) return;
    bool hurt = x->have && (x->r.flags & COOP_FLAG_HURT);
    if (hurt && !a->hurt_was) {
        a->hurt_ns = x->now;
        static unsigned said;
        if (said++ < 40) LOG("[coop] avatar: player %d was hurt: red flash\n", fig[x->f].pid);
    }
    a->hurt_was = hurt;
    float t = a->hurt_ns ? (float)((double)(x->now - a->hurt_ns) / AVX_HURT_NS) : 1.0f;
    bool on = t < 1.0f;
    if (!on && !a->hurt_lit) return;
    float col[4] = {0, 0, 0, 0};  // (after the fade: cleared once)
    if (on) col[0] = 1.0f, col[1] = 0.15f, col[2] = 0.1f, col[3] = (1.0f - t) * 0.5f;
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        Pup *p = &fig[x->f].pup[i];
        if (p->o.actor && p->frames >= 6 && owned_alive(&p->o, x->pinfo)) avx_model_color(x->c, p->o.actor, col);
    }
    avx_model_color(x->c, x->actor, col);
    a->hurt_lit = on;
}

// ---- 4. held items from the inventory (sender)
static struct { uint64_t actor, unit; uint32_t id; char name[32]; } avx_held_tx[COOP_HELD_ITEMS];
static int avx_held_n;
static uint64_t avx_held_box, avx_held_scan_ns;
static int avx_held_want(const char *n) {
    return (!strncmp(n, "Item_", 5) && strcmp(n, "Item_Conductor")) || !strncmp(n, "Animal_", 7) || !strncmp(n, "BeeHome", 7) ||
                   !strncmp(n, "Obj_", 4)
               ? 1
               : -1;
}
static void avx_held_seen(uint64_t a, const char *name) {
    uint64_t box = avx_held_box;
    if (avx_held_n >= COOP_HELD_ITEMS || a == box) return;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX), *b = (const float *)(uintptr_t)(box + ACTOR_MTX);
    float dx = m[3] - b[3], dy = m[7] - b[7], dz = m[11] - b[11];
    if (dx * dx + dy * dy + dz * dz > 0.8f * 0.8f || LD8(a + PROC_STATE) == 3) return;
    int i = avx_held_n++;
    avx_held_tx[i].actor = a, avx_held_tx[i].unit = LD64(a + PROC_UNIT), avx_held_tx[i].id = LD32(a + PROC_ID);
    snprintf(avx_held_tx[i].name, sizeof avx_held_tx[i].name, "%s", name);
}
static bool avx_alive3(uint64_t actor, uint64_t unit, uint32_t id) {
    if (!in_window(actor) || !in_window(unit)) return false;
    return LD32(unit + UNIT_ID) == id && LD64(unit + UNIT_ACTOR) == actor && LD8(actor + PROC_STATE) != 3;
}
// The player's carried actor (+0x88): when it is the invisible "CarryBox" that holds items taken out of the pouch, it is
// sent as the CARRIED gear on Spine_2 and each item near it goes in box space (scan every 0.3 s). Other carried props
// (barrels, bombs, rocks: shared objects, coop_objects.inc) are not sent here.
static void avx_carry_publish(Cpu *c, uint64_t pa, CoopState *s) {
    if (!AVX_ON("HELDITEMS")) return;
    uint64_t carried = LD64(pa + 0x88);
    if (!in_window(carried) || !in_window(carried + 0x500) || LD8(carried + PROC_STATE) == 3) { avx_held_n = 0, avx_held_box = 0; return; }
    static uint64_t carried_said;
    if (carried != carried_said) {
        carried_said = carried;
        LOG("[coop] avatar: our Link carries %.40s\n", (const char *)(uintptr_t)(carried + 0x1c));
    }
    if (strncmp((const char *)(uintptr_t)(carried + 0x1c), COOP_CARRY_BOX, sizeof COOP_CARRY_BOX)) return;
    float inv[12];
    if (!bone_have[COOP_BONE_SPINE_2] || !mtx_inv(bone_now[COOP_BONE_SPINE_2], inv)) return;
    CoopGear *g = &s->gear[COOP_GEAR_CARRIED];
    snprintf(g->name, sizeof g->name, "%s", COOP_CARRY_BOX);
    g->bone = COOP_BONE_SPINE_2;
    mtx_mul(inv, (const float *)(uintptr_t)(carried + ACTOR_MTX), g->rel);
    uint64_t now = plat_now_ns();
    if (carried != avx_held_box || now >= avx_held_scan_ns) {
        avx_held_box = carried, avx_held_scan_ns = now + 300000000ull, avx_held_n = 0;
        memset(avx_held_tx, 0, sizeof avx_held_tx);
        walk_actors(c, pa, avx_held_want, avx_held_seen);
    }
    float binv[12];
    if (!mtx_inv((const float *)(uintptr_t)(carried + ACTOR_MTX), binv)) return;
    for (int i = 0; i < avx_held_n; i++) {
        if (!avx_alive3(avx_held_tx[i].actor, avx_held_tx[i].unit, avx_held_tx[i].id)) continue;
        const float *m = (const float *)(uintptr_t)(avx_held_tx[i].actor + ACTOR_MTX);
        float q[3];
        for (int r = 0; r < 3; r++) q[r] = binv[r * 4] * m[3] + binv[r * 4 + 1] * m[7] + binv[r * 4 + 2] * m[11] + binv[r * 4 + 3];
        if (!isfinite(q[0] + q[1] + q[2]) || fabsf(q[0]) >= 5 || fabsf(q[1]) >= 5 || fabsf(q[2]) >= 5) continue;
        snprintf(s->held[i].name, sizeof s->held[i].name, "%s", avx_held_tx[i].name);
        memcpy(s->held[i].pos, q, sizeof q);
        float sc = avx_f32(avx_held_tx[i].actor + ACTOR_SCALE);  // (an amber in the hands: 0.41)
        s->held[i].scale = sc > 0 && sc <= 4 ? sc : 1;
    }
}

// A puppet of ours for `want` ("": none): made / replaced / kept; true when it is there to be placed. During an event or a
// menu nothing is made or deleted.
static bool avx_pup_need(AvCtx *x, Pup *p, const char *want) {
    bool alive = owned_alive(&p->o, x->pinfo);
    if (alive && strcmp(p->name, want)) {
        if (x->quiet) return false;
        despawn_now(x->c, p->o.actor), alive = false;
    }
    if (!alive) {
        memset(&p->o, 0, sizeof p->o), p->name[0] = 0, p->frames = 0;
        if (!want[0] || x->quiet || net_frames < p->retry_frame) return false;
        owned_set(&p->o, spawn_now(x->c, want, fig[x->f].pos), x->pinfo);
        if (!p->o.actor) { p->retry_frame = net_frames + 60; return false; }
        snprintf(p->name, sizeof p->name, "%s", want);
    }
    p->frames++;
    return true;
}
// (receiver) a model of each held item in the CarryBox's space, on the box's bone of the figure
static void avx_held_frame(AvCtx *x, AvFig *a) {
    static unsigned said;
    const CoopGear *box = x->have && AVX_ON("HELDITEMS") ? &x->r.gear[COOP_GEAR_CARRIED] : NULL;
    bool ok = box && !strcmp(box->name, COOP_CARRY_BOX) && box->bone > COOP_BONE_NONE && box->bone < COOP_BONE_COUNT;
    float bm[12], bw[12];
    bool have_bm = false;
    for (int i = 0; i < COOP_HELD_ITEMS; i++) {
        Pup *p = &a->held[i];
        char want[48] = "";
        if (ok && x->r.held[i].name[0]) {
            snprintf(want, sizeof want, "Dm_CoopW_%.27s", x->r.held[i].name);
            if (!(astree_names_load() && in_table(gear_names, gear_count, want))) {
                if (said++ < 20) LOG("[coop] avatar: no puppet %s for a held item (the overlay lacks it)\n", want);
                want[0] = 0;
            }
        }
        if (!avx_pup_need(x, p, want)) continue;
        if (!have_bm) {
            have_bm = bone_matrix(x->c, x->actor, bone_names[box->bone], bm);
            if (have_bm) mtx_mul(bm, box->rel, bw);
        }
        if (!have_bm) continue;
        float m[12];
        memcpy(m, bw, sizeof m);
        const float *q = x->r.held[i].pos;
        for (int r = 0; r < 3; r++) m[r * 4 + 3] = bw[r * 4] * q[0] + bw[r * 4 + 1] * q[1] + bw[r * 4 + 2] * q[2] + bw[r * 4 + 3];
        float sc = x->r.held[i].scale > 0 ? x->r.held[i].scale : 1, sv[3] = {sc, sc, sc};
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_SCALE), sv, sizeof sv);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX), m, sizeof m);
        memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX2), m, sizeof m);
    }
}

// ---- 8. the paraglider's wing-tip trails: the glider puppet keeps the paraglider's effect set; its "Tail" key is fired by
// the game's glider AI, which the puppet lacks. Four frames into a glide, once; the glide over, the puppet is replaced.
static void avx_glider_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("GLIDERTAILKEY")) return;
    Pup *p = &fig[x->f].gear[COOP_GEAR_GLIDER];
    if (!p->o.actor || !owned_alive(&p->o, x->pinfo)) { a->gt_actor = 0, a->gt_fired = false; return; }
    if (a->gt_actor != p->o.actor || a->gt_id != LD32(p->o.actor + PROC_ID))
        a->gt_actor = p->o.actor, a->gt_id = LD32(p->o.actor + PROC_ID), a->gt_frames = 0, a->gt_fired = false;
    bool gliding = avx_starts(avx_body_as(x), "Parashawl");
    if (!gliding) {
        a->gt_frames = 0;
        if (a->gt_fired && !x->quiet) {
            LOG("[coop] avatar: player %d's glide is over: the paraglider puppet is replaced (its trails end with it)\n", fig[x->f].pid);
            despawn_now(x->c, p->o.actor);
            memset(p, 0, sizeof *p);
            a->gt_actor = 0, a->gt_fired = false;
        }
        return;
    }
    if (a->gt_fired || ++a->gt_frames < 4) return;
    bool ok = avx_event(x->c, p->o.actor, "Tail", 0);
    a->gt_fired = ok;
    static unsigned said;
    if (said++ < 20) LOG("[coop] avatar: player %d's paraglider trails: %s\n", fig[x->f].pid, ok ? "on (effect key Tail)" : "no effect set on the puppet");
}

// ---- 6. effects and sounds: the sent properties into the avatar's own sets, the water splash, charge sparkles, swirl
static void avx_fx_frame(AvCtx *x, AvFig *a) {
    if (!x->have_t || !(x->t.flags & COOP_ASTREE_FX)) return;
    uint64_t eu = avx_user(x->actor, AVX_ELINK);
    if (eu && AVX_ON("FXPROPS") && avx_map(eu, &a->fxmap, "avatar effect")) avx_write(&a->fxmap, &x->t);
    uint64_t su = AVX_ON("SOUNDS") ? avx_user(x->actor, AVX_SLINK) : 0;
    if (su && avx_map(su, &a->sndmap, "avatar sound")) {
        CoopAsTree tt;
        avx_translate(a, &a->sndmap, &x->t, &tt);
        avx_write(&a->sndmap, &tt);
    }
}
static void avx_splash_frame(AvCtx *x, AvFig *a) {
    const char *n = avx_body_as(x);
    bool swim = avx_starts(n, "Swim") && !strstr(n, "Dead");
    if (swim && !a->swim_was && AVX_ON("SPLASH")) {
        bool ok = avx_event(x->c, x->actor, "ReactionWater_In", 0);
        static unsigned said;
        if (said++ < 30) LOG("[coop] avatar: player %d went into the water: splash %s\n", fig[x->f].pid, ok ? "fired" : "no effect set");
    }
    a->swim_was = swim;
}
static bool avx_charge_hold(const char *as) { return avx_starts(as, "CutChargeWait") || avx_starts(as, "CutChargeMove"); }
// The game fires "ChargeLvUp" by code at each level of the spin charge, and "Kaitengiri_<lv + 1>" (one-handed swords only)
// when the spin starts; the sender sends the level (CoopAsTree charge_lv)
static void avx_charge_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("CHARGEFX") || !x->have_t || !x->have) return;
    const char *as = avx_body_as(x);
    unsigned lv = x->t.charge_lv;
    bool holding = avx_charge_hold(as);
    static unsigned said;
    if (holding && !lv) a->cf_armed = true;
    if (a->cf_armed && lv > a->cf_last && (holding || !strcmp(as, "CutCharge") || !strcmp(as, "CutChargeF"))) {
        bool ok = avx_event(x->c, x->actor, "ChargeLvUp", 0);
        if (said++ < 40) LOG("[coop] avatar: player %d's charge level %u -> %u: ChargeLvUp %s\n", fig[x->f].pid, a->cf_last, lv, ok ? "fired" : "no effect set");
    }
    a->cf_armed &= holding;
    a->cf_last = holding ? lv : 0;
    uint16_t as0 = x->t.as[0];
    bool spin = !holding && (!strcmp(as, "CutCharge") || !strcmp(as, "CutChargeF"));  // (the release: the spin / thrust)
    bool fresh = spin && (as0 != a->cf_as_was || x->t.seq[0] != a->cf_seq_was);
    a->cf_as_was = as0, a->cf_seq_was = x->t.seq[0];
    if (!fresh || strncmp(x->r.gear[COOP_GEAR_WEAPON].name, "Weapon_Sword_", 13)) return;
    uint64_t h = avx_handle(x->f, 5);
    if (!h) return;
    avx_kill(x->c, h);
    memset((void *)(uintptr_t)h, 0, 0x20);
    char key[32];
    snprintf(key, sizeof key, "Kaitengiri_%u", (lv > 2 ? 2 : lv) + 1);
    bool ok = avx_event_h(x->c, x->actor, key, 0, h);
    if (said++ < 40) LOG("[coop] avatar: player %d's spin: %s %s\n", fig[x->f].pid, key, ok ? "fired" : "no effect set");
}

// ---- 3. footsteps (and the landing), swings, shock / ice sounds
static const char *avx_swing_key(const char *as) {
    if (!strcmp(as, "CutS2")) return "PlayerAttackNormal2";
    if (!strcmp(as, "CutS3") || !strcmp(as, "CutS4")) return "PlayerAttackNormal3";
    if (!strcmp(as, "CutSF") || !strcmp(as, "CutJustFinish") || !strcmp(as, "CutRodeoFinish") || !strcmp(as, "CutChargeF") ||
        !strcmp(as, "CutChargeLswordSpin"))
        return "PlayerAttackFinish";
    if (!strcmp(as, "CutJumpSt") || !strcmp(as, "CutFall") || !strcmp(as, "CutJumpHorseRide")) return "PlayerAttackJump";
    if (!strcmp(as, "CutS1") || !strcmp(as, "CutDash") || !strcmp(as, "CutHorseRide") || !strcmp(as, "CutAfterJust") ||
        !strcmp(as, "CutJustRush") || !strcmp(as, "CutRodeoRush") || !strcmp(as, "CutNinja") || !strcmp(as, "CutReverse") ||
        !strcmp(as, "CutShieldRide") || !strcmp(as, "CutZoraRide") || !strcmp(as, "CutAfterJump"))
        return "PlayerAttackNormal1";
    return NULL;
}
static bool avx_feet_on_ground(const char *n) {
    if (!n[0]) return false;
    static const char *const air[] = {"Swim", "Climb", "Ladder", "Parashawl", "Para", "Fall", "Jump", "Wall", "Surf", "Motorcycle",
                                      "Dead", "Die", "Freeze", "Ice", "Slipping", "Sand", "Wakeboard", "Tree", "Demo"};
    for (size_t i = 0; i < sizeof air / sizeof air[0]; i++)
        if (avx_starts(n, air[i])) return false;
    return !strstr(n, "Horse") && !strstr(n, "ShieldRide") && !strstr(n, "Jump") && !strstr(n, "Fall");
}
static float avx_dist_local(const AvCtx *x) {
    if (!last_speed_frame) return 1e9f;
    float d2 = 0;
    for (int i = 0; i < 3; i++) d2 += (fig[x->f].pos[i] - last_pos[i]) * (fig[x->f].pos[i] - last_pos[i]);
    return sqrtf(d2);
}
// The helper put on the landing foot fires the key; its properties are the sender's (ground, wetness, speed)
static bool avx_step_fire(AvCtx *x, AvFig *a, const float at[3], const char *key, float speed_ms, int subtype, float fwd) {
    if (a->step.frames < 2 || !a->step.o.actor) return false;
    float m[12];
    memcpy(m, (void *)(uintptr_t)(x->actor + ACTOR_MTX), sizeof m);
    m[3] = at[0], m[7] = at[1], m[11] = at[2];
    memcpy((void *)(uintptr_t)(a->step.o.actor + ACTOR_MTX), m, sizeof m);
    memcpy((void *)(uintptr_t)(a->step.o.actor + ACTOR_MTX2), m, sizeof m);
    uint64_t ui = avx_user(a->step.o.actor, AVX_SLINK);
    if (!ui) return false;
    float hs, v, depth = 0.0f;
    bool has_depth = avx_rx_float(a, x, "深さ(Rea)", &depth);
    // (the thresholds in PlayerFootStep are metres per 30 Hz frame; the sent horizontal speed already is)
    float spd30 = avx_rx_float(a, x, "水平速度", &hs) ? hs : speed_ms / 30.0f;
    avx_set_float(ui, "スピード", spd30);
    if (has_depth) avx_set_float(ui, "深さ(Rea)", depth);
    if (avx_rx_float(a, x, "濡れ具合", &v)) {
        avx_set_float(ui, "足の濡れ具合", v);
        avx_set_float(ui, "濡れ具合", v);
    }
    avx_set_int(ui, "リアクションサブタイプ", subtype);
    avx_set_int(ui, "スケールタイプ", 2);
    avx_set_float(ui, "歩行前進度合", fwd);
    avx_set_float(ui, "勾配", 0.0f);
    // the ground under the figure's feet (the helper's set starts at 0: some other ground's steps)
    if (AVX_ON("SNDENUM") && x->have_t && (x->t.flags & COOP_ASTREE_FX) && avx_map(ui, &a->stepmap, "step helper sound")) {
        CoopAsTree g;
        avx_translate(a, &a->stepmap, &x->t, &g);
        uint32_t keep = 0;
        for (int i = 0; i < COOP_FX_PROPS; i++)
            if (avx_ground_prop(i)) keep |= 1u << i;
        g.fx_mask &= keep;
        avx_write(&a->stepmap, &g);
    }
    bool step_ok = avx_event(x->c, a->step.o.actor, key, 1);
    // wading: the player's own code also fires WaterTrack* on its sound set; the helper's PlayerFootStep makes no sound on water
    bool wok = false;
    if (!strcmp(key, "PlayerFootStep") || !strcmp(key, "PlayerFootStepNaked")) {
        int32_t smat = -1, swmat = -1;
        avx_rx_snd_enum(a, x, "マテリアル", &smat);
        avx_rx_snd_enum(a, x, "水マテリアル", &swmat);
        if ((has_depth && depth > 0.005f) || smat == 8 || swmat == 8 || smat == 11 || swmat == 11 || smat == 12 || swmat == 12 ||
            smat == 35 || swmat == 35) {
            uint64_t av_ui = avx_user(x->actor, AVX_SLINK);
            if (av_ui) {
                avx_set_float(av_ui, "深さ(Rea)", depth > 0.005f ? depth : 0.02f);
                avx_set_float(av_ui, "速度", spd30);
                const char *wt = (swmat == 35 || smat == 35) ? "WaterTrackGrudge" : (swmat == 12 || smat == 12) ? "WaterTrackBog"
                                 : (swmat == 11 || smat == 11) ? "WaterTrackLava" : "WaterTrack";
                wok = avx_event(x->c, x->actor, wt, 1);
            }
        }
    }
    return step_ok || wok;
}
static void avx_steps_frame(AvCtx *x, AvFig *a) {
    static int on = -1;
    if (on < 0) on = AVX_ON("SOUNDS") && AVX_ON("STEPS"), LOG("[coop] avatar: the other players' footsteps: %s\n", on ? "on" : "off");
    bool near = on && x->have && net_frames - fig[x->f].born >= 30 && avx_dist_local(x) < AVX_STEP_NEAR_M;
    if (!avx_pup_need(x, &a->step, near ? "PlayerFootStep" : "")) {
        a->st_prev_ns = 0;
        return;
    }
    float speed = 0, fwd = 1.0f;  // (the figure's horizontal speed, m/s, and how much of it is forward)
    if (a->st_prev_ns && x->now > a->st_prev_ns) {
        float dx = fig[x->f].pos[0] - a->st_prev_pos[0], dz = fig[x->f].pos[2] - a->st_prev_pos[2], d = sqrtf(dx * dx + dz * dz);
        speed = d / (float)((x->now - a->st_prev_ns) / 1e9);
        if (!isfinite(speed) || speed > 40) speed = 0;
        else if (d > 1e-4f) {
            const float *am = (const float *)(uintptr_t)(x->actor + ACTOR_MTX);
            fwd = (dx * am[2] + dz * am[10]) / d;
            fwd = !isfinite(fwd) ? 1.0f : fwd < -1.0f ? -1.0f : fwd > 1.0f ? 1.0f : fwd;
        }
    }
    memcpy(a->st_prev_pos, fig[x->f].pos, sizeof a->st_prev_pos);
    a->st_prev_ns = x->now;
    bool naked = x->have && !x->r.armor[2][0];  // (bare feet: no lower armor)
    static unsigned fired;
    uint16_t as0 = x->have_t ? x->t.as[0] : 0;
    if (as0 && as0 < as_count && (as0 != a->st_as || x->t.seq[0] != a->st_seq)) {
        const char *n = as_names[as0];
        if (!strcmp(n, "Land") || avx_starts(n, "LandDamage") || !strcmp(n, "CutJumpLand") || !strcmp(n, "CutFallLand") || !strcmp(n, "LadderLand")) {
            float at[3] = {fig[x->f].pos[0], fig[x->f].pos[1], fig[x->f].pos[2]};
            bool ok = avx_step_fire(x, a, at, naked ? "PlayerLandNaked" : "PlayerLand", speed, 24, 1.0f);
            a->st_land_ns = x->now;
            if (fired++ < 30) LOG("[coop] avatar snd: player %d lands (%s): %s\n", fig[x->f].pid, n, ok ? "fired" : "no sound set");
        }
    }
    a->st_as = as0, a->st_seq = x->have_t ? x->t.seq[0] : 0;
    if (!avx_feet_on_ground(avx_body_as(x)) || speed < 0.4f) {
        a->st_up[0] = a->st_up[1] = false;
        return;
    }
    static const char *const ankle[2] = {"Ankle_L", "Ankle_R"};
    float root = ((const float *)(uintptr_t)(x->actor + ACTOR_MTX))[7];
    for (int k = 0; k < 2; k++) {  // (a foot lands when its ankle comes down near its lowest height after a lift)
        float b[12];
        if (!bone_matrix(x->c, x->actor, ankle[k], b)) continue;
        float h = b[7] - root;
        if (!isfinite(h) || fabsf(h) > 3) continue;
        if (!a->st_floor[k] || h < a->st_floor[k]) a->st_floor[k] = h;
        else a->st_floor[k] += 0.002f;  // (slowly up again: slopes, stairs)
        if (h > a->st_floor[k] + 0.06f) a->st_up[k] = true;
        else if (a->st_up[k] && h < a->st_floor[k] + 0.025f && x->now - a->st_last_ns[k] > 180000000ull && x->now - a->st_land_ns > 300000000ull) {
            a->st_up[k] = false;
            a->st_last_ns[k] = x->now;
            float at[3] = {b[3], b[7], b[11]};
            bool ok = avx_step_fire(x, a, at, naked ? "PlayerFootStepNaked" : "PlayerFootStep", speed, k == 0 ? 14 : 15, fwd);
            if (fired++ < 30) LOG("[coop] avatar snd: player %d footstep %s (%.1f m/s, %s): %s\n", fig[x->f].pid, ankle[k] + 6, speed, naked ? "bare" : "shod", ok ? "fired" : "no sound set");
        }
    }
}
// The weapon puppet fires its weapon's own attack sound when the figure starts an attack AS (needs the puppet to keep the
// weapon's sound set); the sender's classified state is not used (this port sends the trees).
static void avx_swings_frame(AvCtx *x, AvFig *a) {
    static int on = -1;
    if (on < 0) on = AVX_ON("SOUNDS") && AVX_ON("SWINGSND");
    if (!on || !x->have_t) return;
    static const int idx[2] = {0, 1 * COOP_AS_LAYERS};  // (body slot 0.0, upper body 1.0; one swing starting in both is one)
    const char *key = NULL, *why = "";
    for (int k = 0; k < 2; k++) {
        uint16_t as = x->t.as[idx[k]];
        uint8_t s = x->t.seq[idx[k]];
        if (!key && as && as < as_count && (as != a->sw_was[k] || s != a->sw_seq[k])) key = avx_swing_key(as_names[as]), why = as_names[as];
        a->sw_was[k] = as, a->sw_seq[k] = s;
    }
    if (!key) return;
    Pup *p = &fig[x->f].gear[COOP_GEAR_WEAPON];
    bool ok = p->o.actor && owned_alive(&p->o, x->pinfo) && !strncmp(p->name, "Dm_CoopW_", 9) && avx_event(x->c, p->o.actor, key, 1);
    static unsigned said;
    if (said++ < 40) LOG("[coop] avatar snd: player %d swing %s (%s): %s\n", fig[x->f].pid, key, why, ok ? "fired" : "no weapon puppet with sounds");
}
// Shock and ice: the player's code fires the keys; the figure fires them when the sender's AS becomes DamageShock / Freeze /
// FreezeBreak (sounds, and the sparks when the avatar has an effect set)
static void avx_status_frame(AvCtx *x, AvFig *a) {
    static int on = -1;
    if (on < 0) on = AVX_ON("STATUSFX");
    if (!on) return;
    const char *n = avx_body_as(x);
    int now = !strcmp(n, "DamageShock") ? 1 : !strcmp(n, "Freeze") ? 2 : !strcmp(n, "FreezeBreak") ? 3 : 0;
    if (now == a->ss_was) return;
    bool ok = true;
    const char *what = "";
    uint64_t sh = avx_handle(x->f, 6);
    if (sh && a->ss_was == 1) avx_kill(x->c, sh);  // (the sparks go on until they are ended: they stayed on the figure, two phones, 2026-12-01)
    if (now == 1) {
        what = "ElectricShock", ok = avx_event(x->c, x->actor, "ElectricShock", sh ? 1 : 2);
        if (sh) memset((void *)(uintptr_t)sh, 0, 0x20), ok |= avx_event_h(x->c, x->actor, "ElectricShock", 0, sh);
    }
    if (now == 2) what = "FrozenStart", ok = avx_event(x->c, x->actor, "FrozenStart", 1);
    if (now == 3 || (a->ss_was == 2 && now == 0)) what = "Frozen_End", ok = avx_event(x->c, x->actor, "Frozen_End", 2);
    static unsigned said;
    if (what[0] && said++ < 40) LOG("[coop] avatar snd: player %d status %s -> %s\n", fig[x->f].pid, what, ok ? "fired" : "no sets");
    a->ss_was = (uint8_t)now;
}

// ---- 6. Champion abilities (sender)
#define AVX_P_URB_N 0x1cd0
#define AVX_P_DAR_N 0x1cd4
#define AVX_P_REV_N 0x1ccc
#define AVX_P_REV_LAUNCH 0x1cbe
#define AVX_P_URB_T 0x1e10
#define AVX_P_DAR_T 0x1e04
#define AVX_P_REV_T 0x1df8
#define AVX_P_MIP_T 0x1e1c
static const unsigned avx_champ_held_off[4] = {0x2350, 0x2360, 0x2370, 0x2380};
static const char *const avx_champ_use_name[COOP_CHAMP_USES] = {"Urbosa's Fury", "Mipha's Grace", "Revali's Gale", "Daruk's shield hit"};
static struct {
    uint64_t pa;
    unsigned frames;
    int32_t urb_n, dar_n, rev_n;
    float urb_t, dar_t, rev_t, mip_t;
    uint8_t launch;
    uint64_t rev_start_ns;
    uint8_t use[COOP_CHAMP_USES];
    uint8_t break_lv, held_was;
} avx_ctx;  // (the sender's)
static void avx_champ_use(int k, uint8_t lv) {
    avx_ctx.use[k] = (uint8_t)((avx_ctx.use[k] + 1) & 3);
    if (k == COOP_CHAMP_BREAK) avx_ctx.break_lv = lv;
    static unsigned said;
    if (said++ < 60) LOG("[coop] avatar: we used %s (use %u)\n", avx_champ_use_name[k], avx_ctx.use[k]);
}
// A counter use: count down by one, or the timer set (the last charge used: count refilled, recharge started)
static bool avx_champ_counted(int32_t n_was, int32_t n, float t_was, float t) {
    return (n_was > 0 && n == n_was - 1) || (isfinite(t) && isfinite(t_was) && t > t_was + 30.0f);
}
static void avx_champ_publish(uint64_t pa, CoopAsTree *t) {
    t->champ = 0;
    if (!AVX_ON("CHAMP") || !(t->flags & COOP_ASTREE_VALID)) { avx_ctx.pa = 0; return; }
    uint64_t now = plat_now_ns();
    int32_t urb_n = (int32_t)LD32(pa + AVX_P_URB_N), dar_n = (int32_t)LD32(pa + AVX_P_DAR_N), rev_n = (int32_t)LD32(pa + AVX_P_REV_N);
    float urb_t = avx_f32(pa + AVX_P_URB_T), dar_t = avx_f32(pa + AVX_P_DAR_T), rev_t = avx_f32(pa + AVX_P_REV_T), mip_t = avx_f32(pa + AVX_P_MIP_T);
    uint8_t launch = LD8(pa + AVX_P_REV_LAUNCH);
    if (pa != avx_ctx.pa) avx_ctx.pa = pa, avx_ctx.frames = 0, avx_ctx.rev_start_ns = 0;
    if (avx_ctx.frames++ > 120) {  // (the first 2 s with a player: its values come from the save, not from a use)
        if (avx_champ_counted(avx_ctx.urb_n, urb_n, avx_ctx.urb_t, urb_t)) avx_champ_use(COOP_CHAMP_URBOSA, 0);
        if (avx_champ_counted(avx_ctx.dar_n, dar_n, avx_ctx.dar_t, dar_t))
            avx_champ_use(COOP_CHAMP_BREAK, (uint8_t)(avx_ctx.dar_n >= 1 && avx_ctx.dar_n <= 3 ? avx_ctx.dar_n : 1));
        if (isfinite(mip_t) && isfinite(avx_ctx.mip_t) && mip_t > avx_ctx.mip_t + 30.0f) avx_champ_use(COOP_CHAMP_MIPHA, 0);
        if (avx_champ_counted(avx_ctx.rev_n, rev_n, avx_ctx.rev_t, rev_t)) avx_ctx.rev_start_ns = now;
        // The launch: +0x1cbe set in the Gale state; without it in 2 s, launch anyway.
        if (avx_ctx.rev_start_ns && ((launch && !avx_ctx.launch) || now - avx_ctx.rev_start_ns > 2000000000ull)) {
            avx_ctx.rev_start_ns = 0;
            avx_champ_use(COOP_CHAMP_REVALI, 0);
        }
    }
    avx_ctx.urb_n = urb_n, avx_ctx.dar_n = dar_n, avx_ctx.rev_n = rev_n;
    avx_ctx.urb_t = urb_t, avx_ctx.dar_t = dar_t, avx_ctx.rev_t = rev_t, avx_ctx.mip_t = mip_t, avx_ctx.launch = launch;
    uint16_t v = 0;
    for (int i = 0; i < 4; i++)
        if (avx_live(pa + avx_champ_held_off[i])) v |= (uint16_t)(1u << i);
    if (v & COOP_CHAMP_COUNT) {
        if (dar_n >= 1 && dar_n <= 3) v |= (uint16_t)(dar_n << COOP_CHAMP_COUNT_SHIFT);
        else v &= (uint16_t)~COOP_CHAMP_COUNT;
    }
    if ((v & COOP_CHAMP_HELD) != avx_ctx.held_was) {
        static unsigned said;
        if (said++ < 60) LOG("[coop] avatar: our persistent champion effects now %x\n", v & COOP_CHAMP_HELD);
    }
    avx_ctx.held_was = v & COOP_CHAMP_HELD;
    v |= (uint16_t)((avx_ctx.break_lv & 3) << COOP_CHAMP_BREAK_SHIFT);
    for (int k = 0; k < COOP_CHAMP_USES; k++) v |= (uint16_t)((avx_ctx.use[k] & 3) << COOP_CHAMP_USE_SHIFT(k));
    t->champ = coop_champ_ok(v, t->flags) ? v : 0;
}
// (receiver) the persistent keys kept alive while the sender shows them, the one-shots when a use counter moved
static void avx_champ_frame(AvCtx *x, AvFig *a) {
    if (!AVX_ON("CHAMP") || !avx_user(x->actor, AVX_ELINK)) return;
    uint16_t v = x->have_t && x->tage < 0.5 && (x->t.flags & COOP_ASTREE_VALID) ? x->t.champ : 0;
    bool fresh = x->have_t && x->tage < 0.5 && (x->t.flags & COOP_ASTREE_VALID);
    unsigned n = (v & COOP_CHAMP_COUNT_MASK) >> COOP_CHAMP_COUNT_SHIFT;
    static unsigned said;
    for (int i = 0; i < 4; i++) {
        uint64_t h = avx_handle(x->f, i);
        if (!h) return;
        bool want = v >> i & 1, live = a->ch_on[i] && avx_live(h);
        if (!want) {
            if (a->ch_on[i]) avx_kill(x->c, h);
            a->ch_on[i] = false;
            continue;
        }
        bool recount = i == 1 && live && a->ch_count != n;
        if ((live && !recount) || x->now < a->ch_retry[i]) continue;
        if (live) avx_kill(x->c, h);
        a->ch_retry[i] = x->now + 500000000ull;
        char buf[32];
        static const char *const keys[4] = {"Kago_Shield", NULL, "Kago_Range", "Kago_Ready"};
        const char *key = keys[i];
        if (i == 1) snprintf(buf, sizeof buf, "Kago_ShieldCount_%02u", n >= 1 && n <= 3 ? n : 1), key = buf;
        memset((void *)(uintptr_t)h, 0, 0x20);
        bool fired = avx_event_h(x->c, x->actor, key, 0, h);
        a->ch_on[i] = fired && avx_live(h);
        if (!a->ch_on[i]) a->ch_retry[i] = x->now + 10000000000ull;  // (a key that does not start is tried again after 10 s)
        if (i == 1) a->ch_count = (uint8_t)n;
        if (said++ < 80) LOG("[coop] avatar: player %d's %s: %s\n", fig[x->f].pid, key, a->ch_on[i] ? "playing" : fired ? "fired, no live effect" : "no effect set");
    }
    if (!fresh) {
        if (!x->have_t || x->tage > 2.0) a->ch_init = false;
        return;
    }
    uint16_t uses = v >> 8;
    if (!a->ch_init) { a->ch_init = true, a->ch_use_was = uses; return; }
    if (uses == a->ch_use_was) return;
    for (int k = 0; k < COOP_CHAMP_USES; k++) {
        if (((uses ^ a->ch_use_was) >> (2 * k) & 3) == 0) continue;
        char buf[40];
        const char *key = k == COOP_CHAMP_URBOSA ? "Kago_Lightning" : k == COOP_CHAMP_MIPHA ? "Kago_Heal" : k == COOP_CHAMP_REVALI ? "Kago_Wind" : buf;
        if (k == COOP_CHAMP_BREAK) {
            unsigned lv = (v & COOP_CHAMP_BREAK_MASK) >> COOP_CHAMP_BREAK_SHIFT;
            snprintf(buf, sizeof buf, "Kago_ShieldBrokenCount_%02u", lv >= 1 && lv <= 3 ? lv : 1);
        }
        uint64_t h = avx_handle(x->f, 4);
        if (!h) break;
        memset((void *)(uintptr_t)h, 0, 0x20);
        bool fired = avx_event_h(x->c, x->actor, key, 0, h);
        avx_event(x->c, x->actor, key, 1);
        if (said++ < 80) LOG("[coop] avatar: player %d used %s: %s %s\n", fig[x->f].pid, avx_champ_use_name[k], key, fired ? "fired" : "no effect set");
    }
    a->ch_use_was = uses;
}

// ---- 5. eating / drinking from the menu. The pause menu shows the game's own Link (actor PauseMenuPlayer); using food
// plays its AS "UseItem" with a UseItemSelector (AS input kind 62, a string): EatFood, EatCookingDish, EatCookingSkewer,
// EatBizarre, EatTooHard, Drink, UseFairy. Those AS are not in the world AS table, so the case and a use counter go in the
// tree (eat / eat_seq) and the other game plays the overlay's single-clip CoopEat<case>.
static const char *const avx_eat_case[COOP_EAT_MAX + 1] = {"", "EatFood", "EatCookingDish", "EatCookingSkewer", "EatBizarre", "EatTooHard", "Drink", "UseFairy"};
static const char *const avx_eat_body[COOP_EAT_MAX + 1] = {"", "CoopEatFood", "CoopEatDish", "CoopEatSkewer", "CoopEatBizarre", "CoopEatHard", "CoopEatDrink", "CoopEatFairy"};
static struct {
    uint64_t actor, unit, scan_ns;
    uint32_t id;
    uint8_t seq, kind;
    bool eating;
    float frame;
} avx_eat_tx;
static int avx_eat_want(const char *n) { return !strcmp(n, "PauseMenuPlayer") ? 1 : -1; }
static void avx_eat_seen(uint64_t a, const char *name) {
    (void)name;
    avx_eat_tx.actor = a, avx_eat_tx.unit = LD64(a + PROC_UNIT), avx_eat_tx.id = LD32(a + PROC_ID);
}
// The time object of a layer's playing instance: +4 the current frame (0: none)
static uint64_t avx_layer_time(Cpu *c, uint64_t rec) {
    uint64_t inst = rec ? LD64(rec + 0x18) : 0, res = rec ? LD64(rec) : 0;
    if (!in_window(inst) || !in_window(res) || !in_window(LD64(inst))) return 0;
    uint64_t fn = LD64(LD64(inst) + 200);
    if (fn < G(0x7000000000ull) || fn >= G(0x7003000000ull)) return 0;
    Cpu saved = *c;
    c->x[0] = res;
    guest_call(c, G(AVX_AS_RES_CTX));
    uint64_t ctx = c->x[0];
    *c = saved;
    c->x[0] = inst, c->x[1] = res, c->x[2] = ctx;
    guest_call(c, fn);
    uint64_t tm = c->x[0];
    *c = saved;
    return in_window(tm) ? tm : 0;
}
static void avx_eat_publish(Cpu *c, uint64_t pa, CoopAsTree *t) {
    t->eat = 0, t->eat_seq = avx_eat_tx.seq;
    if (!AVX_ON("EAT")) return;
    if (!share_paused()) {
        avx_eat_tx.eating = false;
        return;
    }
    uint64_t now = plat_now_ns();
    if (!(in_window(avx_eat_tx.actor) && avx_alive3(avx_eat_tx.actor, avx_eat_tx.unit, avx_eat_tx.id))) {
        avx_eat_tx.actor = 0;
        if (now < avx_eat_tx.scan_ns) return;
        avx_eat_tx.scan_ns = now + 500000000ull;
        walk_actors(c, pa, avx_eat_want, avx_eat_seen);
        if (!avx_alive3(avx_eat_tx.actor, avx_eat_tx.unit, avx_eat_tx.id)) { avx_eat_tx.actor = 0; return; }
        LOG("[coop] avatar eat: the menu Link found (%llx)\n", (unsigned long long)avx_eat_tx.actor);
    }
    uint64_t a = avx_eat_tx.actor, use = 0;
    for (int s = 0; s < COOP_AS_SLOTS && !use; s++)
        for (int l = 0; l < COOP_AS_LAYERS; l++) {
            uint64_t rec = as_layer_rec(a, s, l);
            if (!strcmp(as_layer_name(rec), "UseItem")) { use = rec; break; }
        }
    if (!use) {
        avx_eat_tx.eating = false;
        return;
    }
    const char *cs = asin_str(asin_slot(asin_holder(a), AVX_EAT_KIND));
    int kind = 0;
    for (int k = 1; k <= COOP_EAT_MAX; k++)
        if (!strcmp(cs, avx_eat_case[k])) kind = k;
    if (!kind) kind = COOP_EAT_FOOD;  // (the selector's "default" case is EatFood's branch)
    float fr = -1;
    uint64_t tm = avx_layer_time(c, use);
    if (tm) memcpy(&fr, (void *)(uintptr_t)(tm + 4), 4);
    if (!isfinite(fr)) fr = -1;
    // a new use: UseItem started, another case, or the same AS started again (its frame back near the start)
    if (!avx_eat_tx.eating || kind != avx_eat_tx.kind || (fr >= 0 && avx_eat_tx.frame > fr + 2)) {
        avx_eat_tx.seq++;
        LOG("[coop] avatar eat: our menu Link %s (use %u)\n", avx_eat_case[kind], avx_eat_tx.seq);
    }
    avx_eat_tx.eating = true, avx_eat_tx.kind = (uint8_t)kind, avx_eat_tx.frame = fr;
    t->eat = (uint8_t)kind, t->eat_seq = avx_eat_tx.seq;
}
// (receiver) figure_animate's hook, after the inputs are written and before its AS loop: true while the eat clip runs (the
// loop and its relayer must be skipped); the frame it ends, every layer is played again (the tree's pose comes back).
static struct { uint64_t actor; uint32_t id; bool had, active; uint8_t seq, kind; uint64_t start_ns; } avx_eat_rx[FIGURES];
static bool avx_eat_frame(Cpu *c, int f, const CoopAsTree *t) {
    if (!AVX_ON("EAT")) return false;
    uint64_t actor = fig[f].o.actor;
    if (!actor) return false;
    if (avx_eat_rx[f].actor != actor || avx_eat_rx[f].id != LD32(actor + PROC_ID))
        memset(&avx_eat_rx[f], 0, sizeof avx_eat_rx[f]), avx_eat_rx[f].actor = actor, avx_eat_rx[f].id = LD32(actor + PROC_ID);
    typeof(avx_eat_rx[0]) *e = &avx_eat_rx[f];
    uint64_t now = plat_now_ns();
    if (t->eat && t->eat <= COOP_EAT_MAX && (!e->had || t->eat_seq != e->seq)) {
        e->had = true, e->seq = t->eat_seq, e->kind = t->eat, e->active = true, e->start_ns = now;
        const char *b = avx_eat_body[t->eat];
        play_all(c, f, b, 0, 0);
        play_all(c, f, b, 1, 0);
        stop_all(c, f, 1, 1);
        LOG("[coop] avatar eat: player %d %s: the figure plays %s (use %u)\n", fig[f].pid, avx_eat_case[t->eat], b, t->eat_seq);
        return true;
    }
    if (!e->active) return false;
    uint64_t el = now - e->start_ns;
    const char *n0 = as_layer_name(as_layer_rec(actor, 0, 0)), *why = NULL;
    if (el > 200000000ull && strcmp(n0, avx_eat_body[e->kind])) why = n0[0] ? "replaced" : "clip over";
    else if (!t->eat && el > 300000000ull) why = "the other player's menu Link stopped";
    else if (el > 8000000000ull) why = "8 s";
    if (!why) {
        phase_lock(c, f);  // (the armor puppets in step with the figure's clip)
        return true;
    }
    e->active = false;
    memset(fig[f].as, 0, sizeof fig[f].as), memset(&fig[f].end, 0, sizeof fig[f].end), fig[f].idle = NULL;  // (the tree plays again)
    LOG("[coop] avatar eat: player %d's clip over after %.1f s (%s): back to the tree\n", fig[f].pid, el / 1e9, why);
    return false;
}

// ---- the integration points
// (sender, net_frame, after gear_read and before coop_net_set_local) aim, the hurt flag, the CarryBox and its items
static Cpu *avx_cpu;  // (astree_send has no Cpu: the one net_frame gave avx_publish this frame)
static void avx_publish(Cpu *c, uint64_t pa, CoopState *s) {
    avx_cpu = c;
    if (!in_window(pa) || !in_window(pa + 0x2400) || load_on || !share_in_world()) return;
    avx_local_aim(c, pa, s);
    if (AVX_ON("HURT_FLASH") && avx_f32(pa + 0x1da4) > 1e-3f) s->flags |= COOP_FLAG_HURT;
    avx_carry_publish(c, pa, s);
}
// (sender, astree_send, after asin_read and before coop_net_set_astree) marks the tree valid, the effect properties, the
// spin-charge level, eating and the champions; a tree sent with COOP_ASTREE_VALID unset must carry champ 0
static void avx_tree_publish(uint64_t pa, CoopAsTree *t) {
    Cpu *c = avx_cpu;
    if (!c) return;
    if (!in_window(pa) || !in_window(pa + 0x2400) || load_on || !share_in_world()) return;
    t->flags |= COOP_ASTREE_VALID;
    avx_learn(pa);
    if (AVX_ON("FXPROPS") && avx_map(avx_user(pa, AVX_ELINK), &avx_fxp, "player")) {
        uint64_t vals = LD64(avx_fxp.ui + 0x70);
        for (int i = 0; in_window(vals) && i < COOP_FX_PROPS; i++) {
            int k = avx_fxp.idx[i];
            if (k < 0 || k >= 64) continue;
            uint32_t v = LD32(vals + (uint64_t)k * 4);
            if (avx_fxp.type[i] == AVX_TYPE_FLOAT) {
                float fv;
                memcpy(&fv, &v, 4);
                if (!isfinite(fv) || fabsf(fv) > 1000000.0f) v = 0;
            } else if ((int32_t)v < -100000 || (int32_t)v > 100000) {
                v = 0;
            }
            t->fx[i] = v, t->fx_mask |= 1u << i;
        }
        if (t->fx_mask) t->flags |= COOP_ASTREE_FX;
    }
    const char *cn = as_layer_name(as_layer_rec(pa, 0, 0));  // (the spin charge: the game's level counter while a CutCharge AS plays)
    int lv = avx_starts(cn, "CutCharge") ? (int)LD32(pa + 0x1f94) : 0;
    t->charge_lv = (uint8_t)(lv >= 0 && lv <= 2 ? lv : 0);
    avx_eat_publish(c, pa, t);
    avx_champ_publish(pa, t);
}
// (GEARLAG, Savage Wind Co-op 0.6.4: "when the sword appears it's not in the right position") The sender moves the sword to
// Weapon_R on the draw's first frame, where its hand is already at the hilt, but the avatar shows the new animation one frame
// after it is started: for that frame its hand was still at the hip with the sword in it. A move of the same item between two
// bones (back <-> hand) is shown N frames late, so it lands with the animation. gear_frame (coop.c, not touched) has placed
// the puppet by then: the puppet is put back at the item's previous bone here. SAVAGEWIND_COOP_GEARLAG=N (default 1; 0 = off).
static void avx_gearlag(AvCtx *x) {
    static int lag = -1;
    static CoopGear shown[FIGURES][COOP_GEAR_COUNT];
    static uint8_t held_n[FIGURES][COOP_GEAR_COUNT];
    if (lag < 0) lag = getenv("SAVAGEWIND_COOP_GEARLAG") ? atoi(getenv("SAVAGEWIND_COOP_GEARLAG")) : 1;
    if (lag <= 0 || !x->have || getenv("LARECOMP_COOP_NO_GEAR")) return;
    int f = x->f;
    for (int k = 0; k < COOP_GEAR_COUNT; k++) {
        const CoopGear *g = &x->r.gear[k];
        Pup *p = &fig[f].gear[k];
        if (!g->name[0] || g->bone <= COOP_BONE_NONE || g->bone >= COOP_BONE_COUNT) {
            held_n[f][k] = 0, memset(&shown[f][k], 0, sizeof shown[f][k]);
            continue;
        }
        if (!strcmp(shown[f][k].name, g->name) && shown[f][k].bone != g->bone && shown[f][k].bone != COOP_BONE_NONE && held_n[f][k] < lag) {
            held_n[f][k]++;
            float bm[12], w[12];
            if (p->o.actor && p->frames > 1 && owned_alive(&p->o, x->pinfo) && bone_matrix(x->c, x->actor, bone_names[shown[f][k].bone], bm)) {
                mtx_mul(bm, shown[f][k].rel, w);
                memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX), w, 48);
                memcpy((void *)(uintptr_t)(p->o.actor + ACTOR_MTX2), w, 48);
            }
        } else {
            held_n[f][k] = 0, shown[f][k] = *g;
        }
    }
}
// (receiver, net_frame, per figure, after figure_animate) everything that is per figure
static void avx_frame(Cpu *c, int f, uint64_t pinfo) {
    AvFig *a = &avf[f];
    if (load_count != a->loads) {  // (a save load: every actor is gone)
        memset(a, 0, sizeof *a);
        a->loads = load_count;
        if (avx_hmem[f]) memset((void *)(uintptr_t)avx_hmem[f], 0, 0x20 * AVX_HANDLES);
    }
    if (load_on || !share_in_world() || !fig[f].avatar || !fig[f].born || net_frames - fig[f].born < 6 || !owned_alive(&fig[f].o, pinfo)) return;
    uint64_t actor = fig[f].o.actor;
    uint32_t id = LD32(actor + PROC_ID);
    if (a->actor != actor || a->id != id) {  // (a new avatar: nothing of the old one is ours any more)
        uint32_t loads = a->loads;
        memset(a, 0, sizeof *a);
        a->loads = loads, a->actor = actor, a->id = id;
        if (avx_hmem[f]) memset((void *)(uintptr_t)avx_hmem[f], 0, 0x20 * AVX_HANDLES);
    }
    AvCtx x;
    x.c = c, x.f = f, x.pinfo = pinfo, x.actor = actor, x.now = plat_now_ns();
    x.age = x.tage = 1e9;
    coop_net_view(fig[f].pid);
    x.have = coop_net_get_remote(&x.r, &x.age) && x.age < 1.0;
    x.have_t = coop_net_remote_astree(&x.t, &x.tage) && x.tage < 1.0;
    coop_net_view(-1);
    x.quiet = share_paused() || framepace_in_event();
    avx_gearlag(&x);
    avx_aim_frame(&x, a);
    avx_ears_frame(&x, a);
    avx_hurt_frame(&x, a);
    avx_held_frame(&x, a);
    avx_fx_frame(&x, a);
    avx_splash_frame(&x, a);
    avx_glider_frame(&x, a);
    avx_steps_frame(&x, a);
    avx_swings_frame(&x, a);
    avx_status_frame(&x, a);
    avx_charge_frame(&x, a);
    avx_champ_frame(&x, a);
}
// (receiver, pups_drop: the figure's actor is gone or about to be deleted) our helpers of that figure go, and its state
static void avx_drop(Cpu *c, int f, uint64_t pinfo) {
    AvFig *a = &avf[f];
    for (int i = 0; i < COOP_HELD_ITEMS; i++)
        if (owned_alive(&a->held[i].o, pinfo)) despawn_now(c, a->held[i].o.actor);
    if (owned_alive(&a->step.o, pinfo)) despawn_now(c, a->step.o.actor);
    for (int i = 0; i < AVX_HANDLES && avx_hmem[f]; i++) avx_kill(c, avx_handle(f, i));  // (checks the generation itself)
    if (avx_hmem[f]) memset((void *)(uintptr_t)avx_hmem[f], 0, 0x20 * AVX_HANDLES);
    uint32_t loads = a->loads;
    memset(a, 0, sizeof *a);
    a->loads = loads;
    memset(&avx_eat_rx[f], 0, sizeof avx_eat_rx[f]);
}
// (rt_coop_frame: no world: loading, or the title screen) host state only: the actors are gone
static void avx_not_in_world(void) {
    memset(avf, 0, sizeof avf);
    memset(&avx_ctx, 0, sizeof avx_ctx);
    memset(&avx_eat_tx, 0, sizeof avx_eat_tx);
    memset(avx_eat_rx, 0, sizeof avx_eat_rx);
    memset(&avx_fxp, 0, sizeof avx_fxp), memset(&avx_sndp, 0, sizeof avx_sndp);
    avx_held_n = 0, avx_held_box = 0, avx_held_scan_ns = 0;
    for (int i = 0; i < FIGURES; i++)
        if (avx_hmem[i]) memset((void *)(uintptr_t)avx_hmem[i], 0, 0x20 * AVX_HANDLES);
}
// (coop_reset: the game rebooted: guest memory is gone, never touch it)
static void avx_reset(void) {
    memset(avf, 0, sizeof avf);
    memset(&avx_ctx, 0, sizeof avx_ctx);
    memset(&avx_eat_tx, 0, sizeof avx_eat_tx);
    memset(avx_eat_rx, 0, sizeof avx_eat_rx);
    memset(&avx_fxp, 0, sizeof avx_fxp), memset(&avx_sndp, 0, sizeof avx_sndp);
    memset(avx_hmem, 0, sizeof avx_hmem);
    memset(avx_enum, 0, sizeof avx_enum);
    avx_key_mem = avx_color_mem = 0;
    avx_held_n = 0, avx_held_box = 0, avx_held_scan_ns = 0;
}
