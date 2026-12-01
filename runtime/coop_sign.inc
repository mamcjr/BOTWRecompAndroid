// Part of runtime/coop.c (included there after coop_entry.inc, same translation unit; uses coop_lightning.inc, coop_fire.inc and
// coop_avatar.inc): the sparks on metal before lightning strikes it (the user's wish, 2026-12-01; not in the reference).
//
// The chemical system (coop_lightning.inc: lightning_chem) keeps the next strike's target: +0x1b0, the chemical of a conducting
// thing (a weapon, shield or bow on our Link's back or in his hand, a metal box), and how near the strike is: +0x194. The game
// shows the sparks on it ("Chemical_LightningSign_OT" of the effect set "Chemical"). The sender compares the target with the
// chemical of each thing our Link carries (CoopGear pad[1]: 0 none, else 1 + the nearness 0..254); the receiver plays the same
// key on a model-less emitter (overlay: Dm_CoopFxSign) kept at that thing's puppet. LARECOMP_COOP_NO_SIGN=1: off.
#define SIGN_ACTOR "Dm_CoopFxSign"
#define SIGN_KEY "Chemical_LightningSign_OT"
#define SIGN_TARGET 0x1b0
#define SIGN_NEAR 0x194
#define SIGN_WARM_FRAMES 4
#define SIGN_OFF_NS 400000000ull  // the sparks end this long after the last state that had them

static struct { uint64_t actor, unit, h, seen_ns, retry_ns; uint32_t id; int frames, gear; } sign_fx[FIGURES];

static bool sign_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_NO_SIGN") == NULL;
    return on;
}
static bool sign_have(void) {
    static int have = -1;
    if (have < 0) {
        have = sign_on() && in_table(gear_names, gear_count, SIGN_ACTOR);
        LOG("[coop] sign: the sparks before lightning %s\n", have ? "shown (" SIGN_ACTOR ")" : "not shown");
    }
    return have > 0;
}
// (sender) gear actor: 0, or 1 + how near the strike on it is
static uint8_t sign_read(Cpu *c, int k, uint64_t actor) {
    if (!sign_on() || !lightning_weather()) return 0;
    uint64_t chem = lightning_chem(), target = chem ? LD64(chem + SIGN_TARGET) : 0;
    if (!in_window(target) || !in_window(actor)) return 0;
    uint64_t mine = cfire_chem(c, actor);
    float near;
    memcpy(&near, (const void *)(uintptr_t)(chem + SIGN_NEAR), 4);
    static uint64_t said_t[COOP_GEAR_COUNT];
    static unsigned said;
    if (said_t[k] != target && said < 80) {
        said++, said_t[k] = target;
        LOG("[coop] sign: target %llx (nearness %.3f), our gear %d's chemical %llx%s\n", (unsigned long long)target, near, k,
            (unsigned long long)mine, mine == target ? ": ours" : "");
    }
    if (mine != target) return 0;
    if (!(near > 0)) near = 0;
    return (uint8_t)(1 + (near > 1 ? 254 : (int)(near * 254)));
}
// (receiver) gear puppet k of figure f is up, its player's state says `v`
static void sign_gear(int f, int k, uint8_t v) {
    if (!v || f < 0 || f >= FIGURES) return;
    sign_fx[f].seen_ns = plat_now_ns(), sign_fx[f].gear = k;
}
static bool sign_alive(int f) { return sign_fx[f].actor && obj_actor_alive(sign_fx[f].actor, sign_fx[f].unit, sign_fx[f].id); }
static void sign_frame(Cpu *c, uint64_t pinfo) {
    if (!sign_have()) return;
    uint64_t now = plat_now_ns();
    for (int f = 0; f < FIGURES; f++) {
        bool want = sign_fx[f].seen_ns && now - sign_fx[f].seen_ns < SIGN_OFF_NS && fig[f].pid >= 0 && fig[f].o.actor;
        if (sign_fx[f].actor && !sign_alive(f)) sign_fx[f].actor = 0, sign_fx[f].frames = 0;
        if (!want) {
            if (sign_fx[f].actor) {
                avx_kill(c, sign_fx[f].h);
                despawn_now(c, sign_fx[f].actor);
                sign_fx[f].actor = 0, sign_fx[f].frames = 0;
            }
            continue;
        }
        Pup *p = &fig[f].gear[sign_fx[f].gear];
        if (!owned_alive(&p->o, pinfo)) continue;
        const float *m = (const float *)(uintptr_t)(p->o.actor + ACTOR_MTX);
        float pos[3] = {m[3], m[7], m[11]};
        if (!sign_fx[f].actor) {
            if (now < sign_fx[f].retry_ns || !runes_may_spawn(now)) continue;
            sign_fx[f].retry_ns = now + 1000000000ull;
            uint64_t a = spawn_now(c, SIGN_ACTOR, pos);
            if (!a) continue;
            sign_fx[f].actor = a, sign_fx[f].unit = LD64(a + PROC_UNIT), sign_fx[f].id = LD32(a + PROC_ID), sign_fx[f].frames = 0;
        }
        memcpy((void *)(uintptr_t)(sign_fx[f].actor + ACTOR_MTX), m, 48);
        memcpy((void *)(uintptr_t)(sign_fx[f].actor + ACTOR_MTX2), m, 48);
        if (++sign_fx[f].frames < SIGN_WARM_FRAMES) continue;
        if (!sign_fx[f].h) sign_fx[f].h = (uint64_t)(uintptr_t)hle_alloc(0x20);
        if (!sign_fx[f].h || (sign_fx[f].frames > SIGN_WARM_FRAMES && (avx_live(sign_fx[f].h) || sign_fx[f].frames % 15))) continue;
        bool first = sign_fx[f].frames == SIGN_WARM_FRAMES;
        memset((void *)(uintptr_t)sign_fx[f].h, 0, 0x20);
        bool ok = avx_event_h(c, sign_fx[f].actor, SIGN_KEY, 0, sign_fx[f].h);
        if (first) ok |= avx_event(c, sign_fx[f].actor, SIGN_KEY, 1);
        static unsigned said;
        if (said++ < 40)
            LOG("[coop] sign: player %d's gear %d sparks: %s%s\n", fig[f].pid, sign_fx[f].gear, ok ? "fired" : "no effect set",
                avx_live(sign_fx[f].h) ? ", live" : "");
    }
}
static void sign_not_in_world(void) {
    for (int f = 0; f < FIGURES; f++) {
        uint64_t h = sign_fx[f].h;
        memset(&sign_fx[f], 0, sizeof sign_fx[f]);
        sign_fx[f].h = h;
        if (h) memset((void *)(uintptr_t)h, 0, 0x20);
    }
}
static void sign_reset(void) { memset(sign_fx, 0, sizeof sign_fx); }
