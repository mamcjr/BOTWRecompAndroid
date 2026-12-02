// Part of runtime/coop.c (included there after coop_avatar.inc, coop_objects.inc and coop_runes.inc, same translation unit):
// what another player's Stasis looks like on a shared object, beyond the yellow glow coop_runes.inc already gives the copy:
// the aiming arrow of the player's own Stasis (the "BitaLocked_Vector" effect with its direction and charge) and, when the
// game's own lock did not start them, the chains. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT,
// Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/stasisfx.inc (stasisfx_publish and
// everything from stasisfx_fade on).
//
// Sender (stasisfx_publish, net_frame, before coop_net_set_local): while our Stasis manager (coop_runes.inc) holds a shared
// object of coop_objects.inc, CoopState.stasisfx carries its HashId, a serial that counts the holds, the arrow (the direction
// quantized to 1/127, the charge in hundredths) read from the manager's arrow effect (entry 0 + 0x2b0: an effect handle
// {effect *, generation}; direction in the effect's matrix column at +0xc8 / +0xd8 / +0xe8, scale +0xbc, alpha +0xa4) and the
// START flag for the first 35 time units of the hold (the chains start once).
// Receiver (stasisfx_frame, once per figure, after the figure is placed): the copy of that object, within STASISFX_RANGE of
// the player, gets the chains (first by the game's own start helper 0x7000b3d780(manager, actor), which gives the handle of
// the chains the lock message of coop_runes.inc started; if there is none after 8 frames, replayed with the game's own world
// effect events 0x700058194c / 0x70011f58ac) and the arrow (the key "BitaLocked_Vector" emitted by the world's second
// emitter and set each frame to the sent matrix, scale and alpha). One set of effect handles per figure (every other player).
//
// Not ported: frozen ENEMIES (the reference's stasisfoe: the caster's foe_ticks in CoopStasisFx; the follower's AI off is
// the same skip-AI bit the native Stasis uses, so the lock has to be coordinated with coop_enemies.inc's job wrappers,
// which cannot be done from outside that file: its follower code would need a "stasis holds it" check and an enemy_ai()
// like the reference's) and the dev messages / the A-press helper. Our own Stasis on an enemy is sent as nothing here.
// Rules: nothing is sent or applied while a save loads (load_on) or before the world has been up for SHARE_SETTLE_NS;
// effects are only started when no event runs; a load or an area change drops the handles (the scene owns the effects).
// Game code: 1.9.0 only; the helpers are first-word checked in stasisfx_code, the effect keys by their text.
// SAVAGEWIND_COOP_STASISARROW=0: neither sent nor shown (the glow of coop_runes.inc stays: SAVAGEWIND_COOP_STASISFX=0).
// LARECOMP_COOP_STASISFXLOG=1: a log line per arrow change.

#define SFX_START_KEY 0x70015f59f6ull   // "BitaLocked_Start"
#define SFX_ARROW_KEY 0x70015cb8deull   // "BitaLocked_Vector"
#define SFX_WORLD_SLOT 0x7001e3f2b0ull
#define SFX_START_HANDLE 0x7000b3d780ull
#define SFX_EVENT_INIT 0x700058194cull
#define SFX_START_EFFECT 0x70011f58acull
#define SFX_TARGET_MTX 0x7001093d14ull
#define SFX_TARGET_ANCHOR 0x7001093c5cull
#define SFX_SET_PROP 0x7000f515ecull
#define SFX_ARROW_HANDLE 0x2b0
#define STASISFX_RANGE 60.0f

static bool sfx_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_STASISARROW");
    return on;
}
static bool sfx_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_STASISFXLOG") != NULL;
    return on;
}
static bool sfx_code(void) {
    static int ok = -1;
    if (ok < 0) {
        static const struct { uint64_t addr; uint32_t word; } want[] = {
            {SFX_START_HANDLE, 0xa9bd7bfdu},  // stp x29, x30, [sp, #-0x30]!
            {SFX_EVENT_INIT, 0xa9be7bfdu},    // stp x29, x30, [sp, #-0x20]!
            {SFX_START_EFFECT, 0xd10203ffu},  // sub sp, sp, #0x80
            {SFX_TARGET_MTX, 0xd100c3ffu},    // sub sp, sp, #0x30
            {SFX_TARGET_ANCHOR, 0xd10283ffu}, // sub sp, sp, #0xa0
            {SFX_SET_PROP, 0xfc1d0fe8u},      // str d8, [sp, #-0x30]!
        };
        ok = 1;
        for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
            if (LD32(G(want[i].addr)) != want[i].word) ok = 0;
        if (ok && (memcmp((const void *)(uintptr_t)G(SFX_START_KEY), "BitaLocked_Start", 17) ||
                   memcmp((const void *)(uintptr_t)G(SFX_ARROW_KEY), "BitaLocked_Vector", 18)))
            ok = 0;
        if (!ok) LOG("[coop] stasisfx: the Stasis effect code does not match game 1.9.0: arrow and chains off\n");
    }
    return ok > 0;
}

// ---- sender
static struct { uint64_t actor; uint32_t hash; uint16_t serial; float first_left; } sfx_tx;
static void stasisfx_publish(Cpu *c, CoopState *s) {
    if (!sfx_on() || !runes_stasis_on() || !(s->flags & COOP_FLAG_IN_WORLD) || !s->area || load_on || !share_in_world() ||
        !sfx_code()) {
        sfx_tx.actor = 0;
        return;
    }
    uint64_t actor = runes_stasis_target(c);
    if (!actor) {
        sfx_tx.actor = 0;
        return;
    }
    uint64_t mgr = runes_stasis_mgr();
    if (!mgr) return;
    float left = LDF32(mgr + STASIS_LEFT);
    if (actor != sfx_tx.actor) {  // (a new hold: its object, if it is a shared one)
        sfx_tx.actor = actor, sfx_tx.hash = 0, sfx_tx.first_left = left;
        for (int i = 0; i < obj_n; i++)
            if (objs[i].actor == actor && obj_alive(&objs[i])) sfx_tx.hash = objs[i].hash;
        if (!++sfx_tx.serial) ++sfx_tx.serial;
    }
    if (!sfx_tx.hash || !isfinite(left)) return;
    CoopStasisFx *sfx = &s->stasisfx;
    sfx->hash = sfx_tx.hash, sfx->serial = sfx_tx.serial;
    // (the chains start once: a late snapshot of a hold must not restart them)
    if (sfx_tx.first_left - left < 35.0f) sfx->flags |= COOP_STASISFX_START;
    uint64_t fx = avx_live(mgr + STASIS_ENTRY0 + SFX_ARROW_HANDLE);
    if (!fx || !in_window(fx + 0x190)) return;
    float x = LDF32(fx + 0xc8), y = LDF32(fx + 0xd8), z = LDF32(fx + 0xe8);
    float len = sqrtf(x * x + y * y + z * z);
    float q = (LDF32(fx + 0xbc) - 1.0f) / 19.0f, alpha = LDF32(fx + 0xa4);
    if (!(len > 0.99f && len < 1.01f && q >= 0.009f && q <= 1.001f && (alpha == 0 || alpha == 1))) return;
    sfx->direction[0] = (int8_t)lroundf(x * 127.0f / len);
    sfx->direction[1] = (int8_t)lroundf(y * 127.0f / len);
    sfx->direction[2] = (int8_t)lroundf(z * 127.0f / len);
    sfx->charge = (uint8_t)lroundf(q * 100.0f);
    sfx->flags |= COOP_STASISFX_ARROW | (alpha == 1 ? COOP_STASISFX_VISIBLE : 0);
}

// ---- receiver
typedef struct {
    uint64_t handles;  // guest: a 16-byte start handle, then the 32-byte effect pair of the arrow
    uint32_t hash, area, loads;
    uint16_t serial;
    unsigned chain_wait;
    bool chain_started;
    uint64_t retry_ns;
    CoopStasisFx arrow;
} SfxFig;
static SfxFig sff[FIGURES];
static uint64_t sfx_scratch;  // guest: a Matrix34f / event record (0xc8)

static void sfx_fade(Cpu *c, uint64_t handle, size_t size) {
    avx_kill(c, handle);  // (checks the generation itself)
    memset((void *)(uintptr_t)handle, 0, size);
}
static void sfx_stop_arrow(Cpu *c, SfxFig *s) {
    if (s->handles) sfx_fade(c, s->handles + 16, 32);
    s->arrow = (CoopStasisFx){0};
    s->retry_ns = 0;
}
// in_world false: the scene is gone with its effects, the handles are only forgotten
static void sfx_clear(Cpu *c, SfxFig *s, bool in_world) {
    uint64_t handles = s->handles;
    uint32_t loads = s->loads;
    if (handles && in_world) {
        sfx_fade(c, handles, 16);
        sfx_stop_arrow(c, s);
    } else if (handles) {
        memset((void *)(uintptr_t)handles, 0, 48);
    }
    memset(s, 0, sizeof *s);
    s->handles = handles, s->loads = loads;
}
static uint64_t sfx_user(uint64_t actor) {  // the actor's effect user instance (XLink +0x48)
    uint64_t link = in_window(actor) ? LD64(actor + 0x568) : 0, user = in_window(link) ? LD64(link + AVX_ELINK) : 0;
    return in_window(user) ? user : 0;
}
static float sfx_prop(uint64_t user) {  // (the user's 5th property value: what the arrow's variant is chosen by)
    uint64_t values = user ? LD64(user + 0x70) : 0;
    return in_window(values + 16) ? LDF32(values + 16) : NAN;
}
static void sfx_set_prop(Cpu *c, uint64_t user, float value) {
    if (!user || !isfinite(value)) return;
    Cpu saved = *c;
    c->x[0] = user, c->x[1] = 4;
    memcpy(&c->v[0], &value, sizeof value);
    guest_call(c, G(SFX_SET_PROP));
    *c = saved;
}
// The chains the game's own lock message started on the copy (coop_runes.inc asks our manager to lock it)
static bool sfx_native_chains(Cpu *c, uint64_t actor) {
    uint64_t mgr = runes_stasis_mgr();
    if (!mgr) return false;
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = actor;
    guest_call(c, G(SFX_START_HANDLE));
    uint64_t handle = c->x[0];
    *c = saved;
    return in_window(handle) && avx_live(handle);
}
// The chains by the game's world effect event, for a lock that never reached the manager
static bool sfx_start_chains(Cpu *c, SfxFig *s, uint64_t actor) {
    uint64_t world = LD64(G(SFX_WORLD_SLOT));
    if (!in_window(world) || !in_window(world + 0xb8) || !LD8(world + 0xb0)) return false;
    uint64_t events = LD64(world + 0xa0), emitter = in_window(events) ? LD64(events + 0x38) : 0;
    uint64_t fallback = sfx_user(emitter), target = sfx_user(actor);
    if (!fallback) return false;
    float was_fallback = sfx_prop(fallback), was_target = sfx_prop(target);
    uint64_t event = sfx_scratch;
    memset((void *)(uintptr_t)event, 0, 0xc8);
    Cpu saved = *c;
    c->x[0] = event;
    guest_call(c, G(SFX_EVENT_INIT));
    *c = saved;
    c->x[0] = event, c->x[1] = actor;
    guest_call(c, G(SFX_TARGET_MTX));
    *c = saved;
    ST64(event + 0xb8, actor);
    ST32(event + 0x90, 0x1b);
    c->x[0] = events, c->x[1] = s->handles, c->x[2] = event;
    guest_call(c, G(SFX_START_EFFECT));
    *c = saved;
    sfx_set_prop(c, target, was_target);
    sfx_set_prop(c, fallback, was_fallback);
    return avx_live(s->handles) != 0;
}
static void sfx_chains(Cpu *c, SfxFig *s, const CoopStasisFx *r, uint64_t actor) {
    if (!s->chain_started && (r->flags & COOP_STASISFX_START)) {
        // (the lock message of coop_runes.inc makes the chains: give its actor update time before a private start)
        if (sfx_native_chains(c, actor)) {
            s->chain_started = true;
            if (sfx_log()) LOG("[coop] stasisfx: native chains for %u\n", r->hash);
        } else if (++s->chain_wait >= 8) {
            s->chain_wait = 0;
            if (sfx_start_chains(c, s, actor)) {
                s->chain_started = true;
                if (sfx_log()) LOG("[coop] stasisfx: replayed chains for %u\n", r->hash);
                return;  // (the start helper gave the first bounds matrix)
            }
        }
    }
    uint64_t fx = avx_live(s->handles);  // (only our own, replayed chains are followed here)
    if (!fx || !in_window(fx + 0x190)) return;
    Cpu saved = *c;
    c->x[0] = sfx_scratch, c->x[1] = actor;
    guest_call(c, G(SFX_TARGET_MTX));
    *c = saved;
    memcpy((void *)(uintptr_t)(fx + 0xc0), (const void *)(uintptr_t)sfx_scratch, 48);
    ST32(fx + 0x180, LD32(fx + 0x180) | 8);
}
static uint64_t sfx_start_arrow(Cpu *c, uint64_t actor, uint64_t handle) {
    uint64_t world = LD64(G(SFX_WORLD_SLOT)), emitter = in_window(world) ? LD64(world + 0x30) : 0, user = sfx_user(emitter);
    if (!user) return 0;
    float was = sfx_prop(user), property = NAN;
    // (the copy has the same component the owner's native arrow variant is chosen by)
    Cpu saved = *c;
    uint64_t vt = LD64(actor), fn = in_window(vt) ? LD64(vt + 0x3f8) : 0;
    if (fn >= G(0x7000000000ull) && fn < G(0x7003000000ull)) {
        c->x[0] = actor;
        guest_call(c, fn);
        uint64_t component = c->x[0];
        *c = saved;
        vt = in_window(component) ? LD64(component) : 0;
        fn = in_window(vt) ? LD64(vt + 0x68) : 0;
        if (fn >= G(0x7000000000ull) && fn < G(0x7003000000ull)) {
            c->x[0] = component;
            guest_call(c, fn);
            memcpy(&property, &c->v[0], sizeof property);
            *c = saved;
        }
    }
    if (isfinite(was)) sfx_set_prop(c, user, property);
    memset((void *)(uintptr_t)handle, 0, 32);
    c->x[0] = emitter, c->x[1] = G(SFX_ARROW_KEY), c->x[2] = 0, c->x[3] = handle;
    guest_call(c, G(AVX_XLINK_EVENT));
    *c = saved;
    sfx_set_prop(c, user, was);
    return avx_live(handle);
}
static void sfx_arrow_frame(Cpu *c, SfxFig *s, const CoopStasisFx *r, uint64_t actor) {
    if (!(r->flags & COOP_STASISFX_ARROW)) {
        if (s->arrow.flags) sfx_stop_arrow(c, s);
        return;
    }
    uint64_t handle = s->handles + 16, fx = avx_live(handle);
    if (!fx) {
        uint64_t now = plat_now_ns();
        if (now < s->retry_ns) return;
        fx = sfx_start_arrow(c, actor, handle);
        s->retry_ns = now + 250000000ull;
        if (!fx) return;
    }
    if (!in_window(fx + 0x190)) return;
    Cpu saved = *c;
    c->x[0] = sfx_scratch, c->x[1] = actor;
    guest_call(c, G(SFX_TARGET_ANCHOR));
    *c = saved;
    float x = r->direction[0], y = r->direction[1], z = r->direction[2], len = sqrtf(x * x + y * y + z * z);
    if (!(len > 1e-3f)) return;
    x /= len, y /= len, z /= len;
    float rx = z, ry = 0, rz = -x;
    if (fabsf(y) > 0.999f) rx = 0, ry = -z, rz = y;
    float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
    if (!(rlen > 1e-3f)) return;
    rx /= rlen, ry /= rlen, rz /= rlen;
    const float *pos = (const float *)(uintptr_t)sfx_scratch;
    if (!isfinite(pos[0] + pos[1] + pos[2])) return;
    const float matrix[] = {rx, y * rz - z * ry, x, pos[0], ry, z * rx - x * rz, y, pos[1], rz, x * ry - y * rx, z, pos[2]};
    float q = r->charge / 100.0f;
    q = q > 1 ? 1 : q;
    const float scale[] = {1.0f + 1.5f * q, 1.0f, 1.0f + 19.0f * q};
    memcpy((void *)(uintptr_t)(fx + 0xb4), scale, sizeof scale);
    memcpy((void *)(uintptr_t)(fx + 0xc0), matrix, sizeof matrix);
    ST32(fx + 0xa4, r->flags & COOP_STASISFX_VISIBLE ? 0x3f800000 : 0);
    ST32(fx + 0x180, LD32(fx + 0x180) | 10);
    if (sfx_log() && (r->charge != s->arrow.charge || ((r->flags ^ s->arrow.flags) & COOP_STASISFX_VISIBLE) ||
                      memcmp(r->direction, s->arrow.direction, sizeof r->direction)))
        LOG("[coop] stasisfx: arrow for %u charge=%u direction=%d,%d,%d visible=%d\n", r->hash, r->charge, r->direction[0],
            r->direction[1], r->direction[2], !!(r->flags & COOP_STASISFX_VISIBLE));
    s->arrow = *r;
}

// (receiver, net_frame, per figure, after the figure is placed)
static void stasisfx_frame(Cpu *c, int f, uint64_t pinfo) {
    SfxFig *s = &sff[f];
    if (load_count != s->loads) {  // (a save load: the effects are gone with the scene)
        sfx_clear(c, s, false);
        s->loads = load_count;
    }
    if (!sfx_on() || !runes_stasis_on() || !sfx_code()) return;
    CoopState r;
    double age = 99;
    coop_net_view(fig[f].pid);
    bool fresh = coop_net_get_remote(&r, &age) && age < 1.0;
    coop_net_view(-1);
    bool in_world = !load_on && share_in_world();
    if (!in_world || !fresh || !r.stasisfx.hash || !fig[f].avatar || !owned_alive(&fig[f].o, pinfo) || r.area != obj_area ||
        r.area != local_area() || !isfinite(r.pos[0] + r.pos[1] + r.pos[2])) {
        if (s->hash) sfx_clear(c, s, in_world);
        return;
    }
    if (framepace_in_event() || share_paused()) return;  // (no new effects: the ones going stay as they are)
    const CoopStasisFx *sx = &r.stasisfx;
    if (sx->hash != s->hash || sx->serial != s->serial || r.area != s->area) {
        sfx_clear(c, s, true);
        s->hash = sx->hash, s->serial = sx->serial, s->area = r.area, s->loads = load_count;
    }
    uint64_t actor = 0;
    for (int i = 0; i < obj_n; i++)
        if (objs[i].hash == sx->hash && obj_alive(&objs[i])) { actor = objs[i].actor; break; }
    if (actor && actor != sfx_tx.actor) {  // (never on the object our own Stasis holds)
        const float *m = (const float *)(uintptr_t)(actor + ACTOR_MTX);
        float dx = m[3] - r.pos[0], dy = m[7] - r.pos[1], dz = m[11] - r.pos[2];
        if (isfinite(dx + dy + dz) && dx * dx + dy * dy + dz * dz <= STASISFX_RANGE * STASISFX_RANGE) {
            if (!s->handles) s->handles = (uint64_t)(uintptr_t)hle_alloc(48);
            if (!sfx_scratch) sfx_scratch = (uint64_t)(uintptr_t)hle_alloc(0xc8);
            if (s->handles && sfx_scratch) {
                sfx_chains(c, s, sx, actor);
                sfx_arrow_frame(c, s, sx, actor);
            }
            return;
        }
    }
    sfx_clear(c, s, true);
    s->hash = 0;  // (nothing to show: look again when the packet changes)
}
// (pups_drop: the figure goes) its effects end with it
static void stasisfx_drop(Cpu *c, int f) {
    if (sff[f].handles) sfx_clear(c, &sff[f], true);
    sff[f].hash = 0;
}
// (rt_coop_frame: no world: the scene and its effects are gone) and (coop_reset: guest memory is gone)
static void stasisfx_not_in_world(void) {
    for (int f = 0; f < FIGURES; f++) {
        if (sff[f].handles) memset((void *)(uintptr_t)sff[f].handles, 0, 48);
        uint64_t h = sff[f].handles;
        memset(&sff[f], 0, sizeof sff[f]);
        sff[f].handles = h;
    }
    memset(&sfx_tx, 0, sizeof sfx_tx);
}
static void stasisfx_reset(void) {
    memset(sff, 0, sizeof sff);
    memset(&sfx_tx, 0, sizeof sfx_tx);
    sfx_scratch = 0;
}
