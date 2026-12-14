// Part of runtime/coop.c (included there after coop_avatar.inc and coop_ragdoll.inc, same translation unit; uses the
// avatar's effect / bone-modifier helpers avx_event_h, avx_user, avx_node_link, avx_kill, avx_live and ragdoll's rgf[]):
// what is left of the reference's avatarsnd.inc / avatarfx.inc / grip.inc after coop_avatar.inc. Ported from SavageWind-Coop
// (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors):
// runtime/coop/grip.inc and the plain part of avatarfx.inc (weapon_fx_*).
//
// Compared item by item with coop_avatar.inc (its header, then its code): already there are the sound / effect property sets
// (fx_write, snd_write, snd_learn / snd_translate), the water splash key, the charge sparkles and spin swirl, footsteps and
// landings (the PlayerFootStep helper), the weapon swing sounds, shock / ice sounds from the AS, the Champion abilities and
// the paraglider trails. Not in coop_avatar.inc and here:
//  1. Hold grip (grip.inc): a two-handed weapon (sent on Arm_2_R: coop.c's gear_read) is held with the right wrist turned
//     about its own origin so that the figure's Weapon_R takes the weapon's own angle; one bone-modifier node on Wrist_R of
//     the figure (and of each armor puppet: gloves / sleeves) with a pure turn D, applied by the game after the animation
//     as L * D. M = Wrist_R as read * D_prev^-1; Lw = Wrist_R^-1 * Weapon_R; R_t = R(Arm_2_R * rel) * R(Lw)^T;
//     D = R(M)^T * R_t. Blended in over 0.15 s, out over 0.25 s; turns over GRIP_MAX_DEG are left alone.
//     SAVAGEWIND_COOP_HOLDWRIST=0: off. Not while the ragdoll pose is on (coop_ragdoll.inc).
//  2. Weapon-puppet effects, the plain part (avatarfx.inc weapon_fx_*): while the figure plays a "Cut*" attack AS (not a
//     charge: CutCharge*) with a sword / great sword / spear puppet that has an effect set, the key "Blur_Default" (the blade
//     trail) and, for a spear, "SpearAttack" are fired with handles on the puppet, and killed when the AS or its restart
//     counter changes. NEEDS the puppet to keep its weapon's effect set (coop_overlay.c: the puppets of coop_gear.txt); each
//     step checks and does nothing without one. SAVAGEWIND_COOP_WEAPONFX=0: off.
//     The trail's emitter takes its shape from its wielder (the sword trail samples of the actor's AnimationInfo, which the
//     overlay gives the figure): with them the figure is bound as the wielder and the emitter gets the trail window's length
//     (weapon_fx_trail_data / _frames / _blur_lifetime); a charged attack (CutCharge*) follows the AS's active holds (48 the
//     trail, 3 the spear's thrust), a claymore's last swing its clip. First-word checked (wfx_code_ok).
//  3. A probe for the open "arms do not rise while the other Link holds pouch items" problem: LARECOMP_COOP_GRABLOG=1 logs,
//     once a second while the figure's slot 1 plays a Grab* / Lift* AS, the AS each layer of its slots plays and how many
//     layers each slot has (against our own player's), and the sent inputs. See the report: the bone group "Lift" is global.
//
// Left out: the swim ripples (the reference never saw them work), the burning torch
// (COOP_FLAG_BURNING: fire.inc, the fire port's), the tunic colour, the dev commands (`coop snd`, `coop fx`).
// Rules: nothing is touched while a save loads (load_on) or before the world has been up for SHARE_SETTLE_NS; a load or a
// new avatar drops every per-figure state (the nodes are never reused: avx_node_link); no actor is made or deleted here.
// Game code: 1.9.0 only; the ice material function is first-word checked below, the bone-modifier calls by avx_bmod_ok.

#define AS_GRIP_IN_S 0.15f
#define AS_GRIP_OUT_S 0.25f
#define AS_GRIP_MAX_DEG 110.0f

static bool as_grip_on(void) { static int on = -1; return avx_sw("SAVAGEWIND_COOP_HOLDWRIST", &on); }
static bool as_wfx_on(void) { static int on = -1; return avx_sw("SAVAGEWIND_COOP_WEAPONFX", &on); }
static bool as_grablog(void) { static int on = -1; if (on < 0) on = getenv("LARECOMP_COOP_GRABLOG") != NULL; return on; }

typedef struct {
    uint64_t actor;
    uint32_t id, loads;
    // grip
    AvNode wrist[1 + COOP_ARMOR_SLOTS];  // [0] the figure, [1..] its armor puppets
    float gw, gq[4], gd[12];
    bool g_have_q, g_have_d;
    uint64_t g_ns;
    // weapon effects
    uint64_t wh[2];                  // Blur_Default, SpearAttack handles
    uint64_t w_actor;
    uint16_t w_as;
    uint8_t w_seq;
    uint8_t w_on, w_done;  // (bits: 0 the trail, 1 the spear: running; a plain cut: fired already)
    bool w_charged;
    uint64_t w_bound;      // the figure the trail is bound to
    // probe
    uint64_t log_ns;
} AsFig;
static AsFig asf[FIGURES];
// ---- 1. hold grip
static void as_grip_unlink(Cpu *c, int f, uint64_t pinfo, AsFig *a) {
    for (int i = 0; i <= COOP_ARMOR_SLOTS; i++) {
        bool alive = i == 0 ? owned_alive(&fig[f].o, pinfo) && fig[f].o.actor == a->wrist[0].actor
                            : fig[f].pup[i - 1].o.actor == a->wrist[i].actor && owned_alive(&fig[f].pup[i - 1].o, pinfo);
        avx_node_unlink(c, &a->wrist[i], alive);
    }
}
static void as_grip_frame(Cpu *c, int f, uint64_t pinfo, AsFig *a, const CoopState *r, bool have) {
    if (!as_grip_on() || !avx_bmod_ok()) return;
    uint64_t now = plat_now_ns(), actor = a->actor;
    float dt = a->g_ns && now > a->g_ns ? (float)((now - a->g_ns) / 1e9) : 1 / 60.0f;
    if (dt > 0.1f) dt = 0.1f;
    a->g_ns = now;
    const CoopGear *g = have ? &r->gear[COOP_GEAR_WEAPON] : NULL;
    bool want = g && g->name[0] && g->bone == COOP_BONE_ARM_R && rgf[f].w <= 0;
    float wr[12], wp[12], ar[12], wri[12], dinv[12], mn[12], lw[12], tw[12];
    if (want && bone_matrix(c, actor, "Wrist_R", wr) && bone_matrix(c, actor, "Weapon_R", wp) &&
        bone_matrix(c, actor, "Arm_2_R", ar) && mtx_inv(wr, wri)) {
        if (a->g_have_d && mtx_inv(a->gd, dinv)) mtx_mul(wr, dinv, mn);
        else memcpy(mn, wr, sizeof mn);
        mtx_mul(wri, wp, lw);
        mtx_mul(ar, g->rel, tw);
        float rm[9], rl[9], rt9[9], rt[9], rd[9], q[4];
        rg_r9_of(tw, rt9), rg_r9_of(lw, rl), rg_r9_of(mn, rm);
        for (int i = 0; i < 3; i++)  // (rt = R(tw) * R(lw)^T)
            for (int j = 0; j < 3; j++) rt[i * 3 + j] = rt9[i * 3] * rl[j * 3] + rt9[i * 3 + 1] * rl[j * 3 + 1] + rt9[i * 3 + 2] * rl[j * 3 + 2];
        rg_r9_tmul(rm, rt, rd);  // (rd = R(M)^T * rt)
        rg_q_from_r9(rd, q);
        rg_q_norm(q);
        float deg = 2 * acosf(fminf(1.0f, fabsf(q[3]))) * 57.29578f;
        if (isfinite(deg) && deg <= AS_GRIP_MAX_DEG) {
            if (a->g_have_q) rg_q_slerp(a->gq, q, dt * 25 > 1 ? 1 : dt * 25, a->gq);
            else memcpy(a->gq, q, sizeof q);
            a->g_have_q = true;
        }
    }
    // (GRIPSNAP, Savage Wind Co-op 0.6.4: at a draw the big sword first showed off the hand) A weapon that has just come into
    // the hand (nothing turned yet) gets the whole turn at once: the 0.15 s blend-in showed the sword crossing the fist while
    // the wrist caught up. Blending out (and a change while held) stay smooth. SAVAGEWIND_COOP_GRIPSNAP=0: blend in as before.
    static int snap = -1;
    if (snap < 0) snap = avx_sw("SAVAGEWIND_COOP_GRIPSNAP", &snap);
    if (snap && want && a->g_have_q && a->gw <= 0) a->gw = 1;
    else a->gw += want && a->g_have_q ? dt / AS_GRIP_IN_S : -dt / AS_GRIP_OUT_S;
    a->gw = a->gw > 1 ? 1 : a->gw < 0 ? 0 : a->gw;
    if (a->gw <= 0) {
        if (a->g_have_d) as_grip_unlink(c, f, pinfo, a), a->g_have_d = false, a->g_have_q = false;  // (back to the animation)
        return;
    }
    float id[4] = {0, 0, 0, 1}, qb[4], r9[9], dn[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    rg_q_slerp(id, a->gq, a->gw, qb);
    rg_r9_from_q(qb, r9);
    for (int i = 0; i < 3; i++) dn[i * 4] = r9[i * 3], dn[i * 4 + 1] = r9[i * 3 + 1], dn[i * 4 + 2] = r9[i * 3 + 2];
    for (int i = 0; i <= COOP_ARMOR_SLOTS; i++) {
        uint64_t t = i == 0 ? actor
                     : fig[f].pup[i - 1].o.actor && fig[f].pup[i - 1].frames >= 6 && owned_alive(&fig[f].pup[i - 1].o, pinfo)
                         ? fig[f].pup[i - 1].o.actor : 0;
        if (t && avx_node_link(c, &a->wrist[i], t, "Wrist_R")) memcpy((void *)(uintptr_t)(a->wrist[i].node + 0x68), dn, 48);
    }
    memcpy(a->gd, dn, sizeof dn);
    a->g_have_d = true;
    static unsigned said;
    if (g && said++ < 3) LOG("[coop] avatar grip: player %d's %s held: wrist turned (HOLDWRIST)\n", fig[f].pid, g->name);
}

// ---- 2. weapon-puppet effects
#define WFX_HOLD 0x70014a2ab0ull     // (AS, kind, 0, 0, 0, checker, 0, 1): a hold of that kind is active in slot 0
#define WFX_WINDOWS 0x70014a2cc4ull  // (AS, out[16] rows of 0x18 + count, kind, checker, 0, 1)
#define WFX_RATE 0x70014a25b0ull     // (AS, slot, layer, x, 0) -> s0: the playback rate
#define WFX_FADE 0x7000675e8cull     // (handle): the effect stops making particles
enum { WFX_BLUR, WFX_SPEAR };
static uint64_t wfx_windows;
static bool wfx_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(WFX_HOLD)) == 0xb940b809u && LD32(G(WFX_WINDOWS)) == 0xa9ba7bfdu && LD32(G(WFX_RATE)) == 0xb940b808u &&
             LD32(G(WFX_FADE)) == 0xa9bd7bfdu;
        if (!ok) LOG("[coop] avatar fx: the sword trail code differs: plain trails only\n");
    }
    return ok;
}
// The wielder's sword trail table (0: an older overlay without the AnimationInfo)
static uint64_t as_trail_data(uint64_t actor) {
    uint64_t link = LD64(actor + 0x570), res = in_window(link) ? LD64(link + 0x148) : 0, data = in_window(res) ? LD64(res + 0x2c0) : 0;
    return wfx_code_ok() && in_window(data) && LD32(data + 8) > 0 && LD32(data + 8) < 4096 ? data : 0;
}
// The length (frames) of the trail window the figure's model is in now (0: none: an emitter started then has no samples)
static float as_trail_frames(uint64_t actor, uint64_t data) {
    uint64_t model = LD64(actor + ACTOR_MODEL), blend = in_window(model) ? LD64(model + 0xd0) : 0;
    if (!in_window(blend)) return 0;
    uint64_t layer = LD64(blend + 0x48), table = LD64(blend + 0x68), rows = LD64(data + 0x10);
    if (!in_window(layer) || !in_window(table) || !in_window(rows)) return 0;
    unsigned count = LD32(data + 8), layers = LD32(blend + 0x40), clips = LD32(blend + 0x60);
    for (unsigned i = 0; i < layers && i < 3; i++, layer += 0xa8) {
        unsigned j = LD32(layer) >> 16;
        uint64_t clip = j < clips ? LD64(table + j * 0x28ull) : 0, res = in_window(clip) ? LD64(clip) : 0;
        uint64_t name = in_window(res) ? LD64(res + 0x10) : 0, frame = LD64(layer + 0x20);
        if (!in_window(name) || !in_window(frame)) continue;
        float fr = avx_f32(frame);
        for (unsigned k = 0; k < count; k++) {
            uint64_t row = rows + k * 0x30ull, key = LD64(row + 0x28);
            float first = (float)LD32(row + 4), last = (float)LD32(row + 8);
            if (fr >= first - 1 && fr <= last + 1 && in_window(key) && !strcmp((const char *)(uintptr_t)(name + 2), (const char *)(uintptr_t)key))
                return last - first + 1;
        }
    }
    return 0;
}
static bool as_wfx_hold(Cpu *c, uint64_t actor, unsigned kind) {
    uint64_t as = LD64(actor + ACTOR_AS), checker = LD64(G(0x7001d67388ull));
    if (!wfx_code_ok() || !in_window(as) || !in_window(checker)) return false;
    Cpu saved = *c;
    c->x[0] = as, c->x[1] = kind, c->x[2] = 0, c->x[3] = 0, c->x[4] = 0, c->x[5] = checker, c->x[6] = 0, c->x[7] = 1;
    guest_call(c, G(WFX_HOLD));
    bool active = c->x[0] & 1;
    *c = saved;
    return active;
}
static float as_blur_lifetime(Cpu *c, uint64_t actor, float sample_frames) {
    uint64_t as = LD64(actor + ACTOR_AS), checker = LD64(G(0x7001d66510ull)), rate_arg = LD64(G(0x7001d76ac0ull));
    if (!wfx_windows) wfx_windows = (uint64_t)(uintptr_t)hle_alloc(0x188);
    if (!wfx_windows || !in_window(as) || !in_window(checker) || !in_window(rate_arg)) return 0;
    uint64_t vt = LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10, empty = LD64(G(0x7001d66218ull));
    memset((void *)(uintptr_t)wfx_windows, 0, 0x188);
    for (unsigned i = 0; i < 16; i++) ST64(wfx_windows + i * 0x18, vt), ST64(wfx_windows + i * 0x18 + 8, empty);
    Cpu saved = *c;
    c->x[0] = as, c->x[1] = wfx_windows, c->x[2] = 48, c->x[3] = checker, c->x[4] = 0, c->x[5] = 1;
    guest_call(c, G(WFX_WINDOWS));
    float frames = LD32(wfx_windows + 0x180) ? avx_f32(wfx_windows + 0x10) : 0;
    *c = saved;
    if (!(frames > 0 && frames <= 200)) frames = sample_frames;
    c->x[0] = as, c->x[1] = 0, c->x[2] = 0, c->x[3] = rate_arg, c->x[4] = 0;
    guest_call(c, G(WFX_RATE));
    float rate;
    memcpy(&rate, &c->v[0], sizeof rate);
    *c = saved;
    return frames / (rate > 0 && isfinite(rate) ? rate : 1) / 1000.0f;
}
static uint64_t as_wfx_effect(const AsFig *a, int i) {
    uint64_t h = a->wh[i];
    uint64_t effect = h && avx_live(h) ? LD64(h) : 0;
    return in_window(effect) && in_window(effect + 0x190) ? effect : 0;
}
static uint64_t as_wfx_trail(const AsFig *a) {
    uint64_t effect = as_wfx_effect(a, WFX_BLUR), trail = effect ? LD64(effect + 0x190) : 0;
    return in_window(trail) ? trail : 0;
}
static void as_wfx_stop1(Cpu *c, AsFig *a, int i, bool fade) {
    a->w_on &= (uint8_t)~(1u << i);
    if (!a->wh[i]) return;
    if (fade && avx_live(a->wh[i]) && wfx_code_ok()) {
        Cpu saved = *c;
        c->x[0] = a->wh[i];
        guest_call(c, G(WFX_FADE));
        *c = saved;
        return;
    }
    uint64_t trail = i == WFX_BLUR ? as_wfx_trail(a) : 0;
    if (trail && a->w_bound && LD64(trail + 8) == a->w_bound) ST64(trail + 8, 0);
    avx_kill(c, a->wh[i]);
    memset((void *)(uintptr_t)a->wh[i], 0, 0x20);
}
static void as_wfx_stop(Cpu *c, AsFig *a) {
    for (int i = 0; i < 2; i++) as_wfx_stop1(c, a, i, false);
    a->w_bound = 0;
}
static void as_wfx_start(Cpu *c, int f, AsFig *a, int i, uint64_t w, const char *n, const char *wn) {
    static const char *const keys[2] = {"Blur_Default", "SpearAttack"};
    static unsigned said;
    uint64_t data = i == WFX_BLUR ? as_trail_data(a->actor) : 0;
    float frames = data ? as_trail_frames(a->actor, data) : 0;
    if (data && !frames) return;  // (not in the trail's window yet)
    if (!a->wh[i]) a->wh[i] = (uint64_t)(uintptr_t)hle_alloc(0x20);
    if (!a->wh[i]) return;
    as_wfx_stop1(c, a, i, false);  // (a fading one may still have this handle)
    memset((void *)(uintptr_t)a->wh[i], 0, 0x20);
    bool ok = avx_event_h(c, w, keys[i], 0, a->wh[i]);
    // (some weapons' "Blur_Default" is a switch over a property only the real weapon has, the Master Sword's among them: its
    // first child then)
    if (i == WFX_BLUR && !as_wfx_effect(a, i)) {
        memset((void *)(uintptr_t)a->wh[i], 0, 0x20);
        ok = avx_event_h(c, w, "Blur_Default_00", 0, a->wh[i]);
    }
    uint64_t effect = as_wfx_effect(a, i), trail = data ? as_wfx_trail(a) : 0;
    if (trail) {
        float life = as_blur_lifetime(c, a->actor, frames), scale = avx_f32(w + 0x418) * avx_f32(trail + 0x18);
        ST64(trail + 8, a->actor);
        a->w_bound = a->actor;
        if (isfinite(scale)) memcpy((void *)(uintptr_t)(trail + 0x18), &scale, 4);
        if (life > 0 && isfinite(life)) {
            memcpy((void *)(uintptr_t)(effect + 0x100), &life, 4);
            ST32(effect + 0x180, LD32(effect + 0x180) | 0x100);
        }
    }
    a->w_on |= (uint8_t)(1u << i);
    if (said++ < 60)
        LOG("[coop] avatar fx: player %d's %s with %s: %s %s%s\n", fig[f].pid, n, wn, keys[i], ok && effect ? "fired" : "no live effect",
            trail ? " (wielder bound)" : data ? " (no emitter to bind)" : "");
}
static void as_wfx_frame(Cpu *c, int f, uint64_t pinfo, AsFig *a, const AvCtx *x) {
    Pup *p = &fig[f].gear[COOP_GEAR_WEAPON];
    uint64_t w = as_wfx_on() && x->have && p->o.actor && owned_alive(&p->o, pinfo) && !strncmp(p->name, "Dm_CoopW_", 9) ? p->o.actor : 0;
    if (a->w_actor != w) {  // (another puppet, or none: the effects of the old one end (avx_kill checks the generation))
        as_wfx_stop(c, a);
        a->w_actor = w;
    }
    const char *n = avx_body_as(x), *wn = x->have ? x->r.gear[COOP_GEAR_WEAPON].name : "";
    bool spear = avx_starts(wn, "Weapon_Spear_"), lsword = avx_starts(wn, "Weapon_Lsword_");
    bool charged = avx_starts(n, "CutCharge"), hold = avx_starts(n, "CutChargeWait") || avx_starts(n, "CutChargeMove");
    bool want = w && (spear || lsword || avx_starts(wn, "Weapon_Sword_")) && avx_starts(n, "Cut") && !hold &&
                (!charged || wfx_code_ok()) && avx_user(w, AVX_ELINK);
    uint16_t as = x->have_t ? x->t.as[0] : 0;
    uint8_t seq = x->have_t ? x->t.seq[0] : 0;
    if (!want || as != a->w_as || seq != a->w_seq) {
        for (int i = 0; i < 2; i++)
            if (a->w_on >> i & 1) as_wfx_stop1(c, a, i, a->w_charged);
        a->w_done = 0;
    }
    if (!want) return;
    a->w_as = as, a->w_seq = seq, a->w_charged = charged;
    bool finish = lsword && !strcmp(n, "CutCharge");
    bool active[2] = {!charged || finish || as_wfx_hold(c, a->actor, 48), spear && (!charged || as_wfx_hold(c, a->actor, 3))};
    for (int i = 0; i < 2; i++) {
        bool running = a->w_on >> i & 1;
        if (active[i] && !running && !(a->w_done >> i & 1)) {
            as_wfx_start(c, f, a, i, w, n, wn);
            if (a->w_on >> i & 1) a->w_done |= (uint8_t)(charged ? 0 : 1u << i);  // (a plain cut: once)
        }
        if (!active[i] && running) as_wfx_stop1(c, a, i, charged);
    }
}

// ---- 3. the probe
static void as_grab_probe(int f, uint64_t pinfo, AsFig *a, const AvCtx *x) {
    if (!as_grablog() || !x->have_t) return;
    uint16_t s1 = x->t.as[COOP_AS_LAYERS], s1l1 = x->t.as[COOP_AS_LAYERS + 1];
    const char *n1 = s1 && s1 < as_count ? as_names[s1] : "", *n11 = s1l1 && s1l1 < as_count ? as_names[s1l1] : "";
    if (!(avx_starts(n1, "Grab") || avx_starts(n1, "Lift") || avx_starts(n11, "Grab") || avx_starts(n11, "Lift"))) return;
    if (x->now < a->log_ns) return;
    a->log_ns = x->now + 1000000000ull;
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    char line[700];
    int n = snprintf(line, sizeof line, "[coop] pouch: player %d: sent 1.0 %s 1.1 %s | avatar layers/slot", fig[f].pid, n1, n11);
    for (int s = 0; s < COOP_AS_SLOTS && n < 500; s++) {
        int la = 0, lp = 0;
        while (la < 8 && as_layer_rec(a->actor, s, la)) la++;
        while (lp < 8 && as_layer_rec(pa, s, lp)) lp++;
        n += snprintf(line + n, sizeof line - n, " s%d %d/%d(ours)", s, la, lp);
    }
    for (int l = 0; l < 3 && n < 600; l++)
        n += snprintf(line + n, sizeof line - n, " | av1.%d=%s", l, as_layer_name(as_layer_rec(a->actor, 1, l)));
    for (int k = 0; k < COOP_ASIN_STRS && n < 650; k++)
        if (x->t.str[k]) n += snprintf(line + n, sizeof line - n, " s%d=%s", asin_str_kinds[k], as_strings[x->t.str[k] < str_count ? x->t.str[k] : 0]);
    LOG("%s\n", line);
}

// ---- the integration points
// (a load / a new avatar: the guest effect handles are kept (0x20 bytes each, never freed) but zeroed: the effects are gone)
static void as_reset_state(AsFig *a, uint32_t loads, uint64_t actor, uint32_t id) {
    uint64_t wh[2] = {a->wh[0], a->wh[1]};
    uint64_t trail = a->w_bound ? as_wfx_trail(a) : 0;  // (a trail that lives on must not keep a wielder that goes away)
    if (trail && LD64(trail + 8) == a->w_bound) ST64(trail + 8, 0);
    memset(a, 0, sizeof *a);
    a->loads = loads, a->actor = actor, a->id = id;
    for (int i = 0; i < 2; i++)
        if ((a->wh[i] = wh[i])) memset((void *)(uintptr_t)wh[i], 0, 0x20);
}
// (receiver, net_frame, per figure, after avx_frame)
static void avsnd_frame(Cpu *c, int f, uint64_t pinfo) {
    AsFig *a = &asf[f];
    if (load_count != a->loads) as_reset_state(a, load_count, 0, 0);  // (a save load: every actor is gone)
    if (load_on || !share_in_world() || !fig[f].avatar || !fig[f].born || net_frames - fig[f].born < 6 || !owned_alive(&fig[f].o, pinfo))
        return;
    uint64_t actor = fig[f].o.actor;
    uint32_t id = LD32(actor + PROC_ID);
    if (a->actor != actor || a->id != id) as_reset_state(a, a->loads, actor, id);  // (a new avatar: nothing of the old one is ours)
    AvCtx x;
    x.c = c, x.f = f, x.pinfo = pinfo, x.actor = actor, x.now = plat_now_ns();
    x.age = x.tage = 1e9;
    coop_net_view(fig[f].pid);
    x.have = coop_net_get_remote(&x.r, &x.age) && x.age < 1.0;
    x.have_t = coop_net_remote_astree(&x.t, &x.tage) && x.tage < 1.0;
    coop_net_view(-1);
    x.quiet = share_paused() || framepace_in_event();
    as_grip_frame(c, f, pinfo, a, &x.r, x.have);
    as_wfx_frame(c, f, pinfo, a, &x);
    as_grab_probe(f, pinfo, a, &x);
}
// (receiver, pups_drop: the figure's actor is gone or about to be deleted) its effects end with it; the nodes are abandoned
static void avsnd_drop(Cpu *c, int f, uint64_t pinfo) {
    AsFig *a = &asf[f];
    (void)pinfo;
    if (a->actor) as_wfx_stop(c, a);
    as_reset_state(a, a->loads, 0, 0);
}
// (rt_coop_frame: no world: every actor and effect is gone)
static void avsnd_not_in_world(void) {
    for (int f = 0; f < FIGURES; f++) as_reset_state(&asf[f], asf[f].loads, 0, 0);
}
// (coop_reset: the game rebooted: guest memory is gone)
static void avsnd_reset(void) {
    wfx_windows = 0;
    memset(asf, 0, sizeof asf);
}
