// Part of runtime/coop.c (included there after coop_entry.inc, same translation unit; uses coop_lightning.inc, coop_fire.inc and
// coop_avatar.inc): the sparks on metal before lightning strikes it (the user's wish, 2026-12-01; not in the reference).
//
// The chemical system (coop_lightning.inc: lightning_chem) keeps the next strike's target: +0x1b0, the chemical of a conducting
// thing (a weapon, shield or bow on our Link's back or in his hand, a metal box), and how near the strike is: +0x194. The game
// shows the sparks on it ("Chemical_LightningSign_OT" of the effect set "Chemical"). The sender compares the target with the
// chemical of each thing our Link carries (CoopGear pad[1]: 0 none, else 1 + how near the strike is, 0..254); the receiver shows
// electricity at that thing's puppet. LARECOMP_COOP_NO_SIGN=1: off.
#define SIGN_TARGET 0x1b0
#define SIGN_NEAR 0x194
#define SIGN_LEFT 0.4f
#define SIGN_OWN_KEY "ElectricShock"  // (of the figure's effect set: see sign_frame)
#define SIGN_OFF_NS 250000000ull  // the sparks end this long after the last state that had them

static struct { uint64_t actor, h, seen_ns, retry_ns; int gear; } sign_fx[FIGURES];  // (actor: the puppet they are on)

static bool sign_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_NO_SIGN") == NULL;
    return on;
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
    if (!(near > 0)) near = 0;  // (what is left of the ten seconds: 1 to 0; the game shows its sparks near the end)
    return near > SIGN_LEFT ? 0 : (uint8_t)(1 + (int)((1 - near / SIGN_LEFT) * 254));
}
// (receiver) gear puppet k of figure f is up, its player's state says `v`
static void sign_gear(int f, int k, uint8_t v) {
    if (!v || f < 0 || f >= FIGURES) return;
    sign_fx[f].seen_ns = plat_now_ns(), sign_fx[f].gear = k;
}
// The game's own sparks (SIGN_KEY) are one shot of the world's own "Chemical" user, with its X / Y scale: fired on an emitter of ours
// (Dm_CoopFxSign, overlay android-p7-2) the event is live and nothing is drawn (two phones, 2026-12-01). Shown instead: the
// shock's sparks on the figure ("Chemical_Electricity", on the weapon or the figure, is live and not seen either).
static void sign_frame(Cpu *c, uint64_t pinfo) {
    if (!sign_on()) return;
    uint64_t now = plat_now_ns();
    for (int f = 0; f < FIGURES; f++) {
        bool want = sign_fx[f].seen_ns && now - sign_fx[f].seen_ns < SIGN_OFF_NS && fig[f].pid >= 0 && fig[f].o.actor;
        Pup *p = &fig[f].gear[sign_fx[f].gear];
        if (want) want = owned_alive(&p->o, pinfo);
        if (want == (sign_fx[f].actor != 0) && (!want || sign_fx[f].actor == p->o.actor)) {
            if (!want || avx_live(sign_fx[f].h) || now < sign_fx[f].retry_ns) continue;
        }
        if (sign_fx[f].actor) avx_kill(c, sign_fx[f].h);
        sign_fx[f].actor = 0;
        if (!want) continue;
        if (!sign_fx[f].h) sign_fx[f].h = (uint64_t)(uintptr_t)hle_alloc(0x20);
        if (!sign_fx[f].h) continue;
        memset((void *)(uintptr_t)sign_fx[f].h, 0, 0x20);
        sign_fx[f].actor = p->o.actor, sign_fx[f].retry_ns = now + 700000000ull;
        bool ok = avx_event_h(c, fig[f].o.actor, SIGN_OWN_KEY, 0, sign_fx[f].h);
        static unsigned said;
        if (said++ < 40)
            LOG("[coop] sign: player %d's gear %d sparks: %s%s\n", fig[f].pid, sign_fx[f].gear, ok ? "on the figure" : "no effect set",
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
