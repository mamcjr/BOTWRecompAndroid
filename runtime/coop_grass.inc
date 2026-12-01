// Part of runtime/coop.c (included there, same translation unit; after coop_enemies.inc and coop_switches.inc): grass the other
// players cut, and bend when they walk through it.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/grass.inc (grass_obj, grass_cut, grass_rustle, grass_walk, grass_frame, weapon_blunt). Not
// ported: the `coop grasscut` / `coop grassrustle` dev commands; the spin's charge level (the reference reads it from its AS
// tree input: here the disc is the uncharged size).
//
// The field grass is the terrain system's (ksys::tera Grass), not actors, so there is nothing to send: each game cuts its own.
// While another player's avatar swings a sword / spear / two-handed weapon (the attack animations that can hit: the sword
// combo / dash / spin and the jump / fall / horse attacks), the grass along its blade is cut in OUR world with the game's own
// call, which also plays the cut effect (flying blades) and the cut sound. Blunt weapons (a list of 34 by name, the game's
// IsBlunt) and spears only rustle it (the game's own sway call); the Korok Leaf's wind never cuts. A charged spin cuts the
// whole disc once when it starts. A player walking, running, dashing or sneaking bends the grass at their feet (the game's
// directional wave, which Link's own body makes every frame). No packet: what the avatar's blade sweeps is what gets cut.
// Every other player in our area (up to 3); the blade is the weapon puppet's matrix (the bone's world matrix times the sent
// offset: coop.c gear_frame), so the grass follows what is drawn. Only within CGRASS_NEAR_M of our Link (the grass exists only
// around the player). Nothing runs while a menu or a load goes on.
// SAVAGEWIND_COOP_GRASS=0: off; _GRASSSPEAR=0: spears cut again; _GRASSRUSTLE=0: no rustle; _GRASSBLUNT=0: blunt weapons cut
// again; _GRASSBEND=0: no bend, =ripple: the plain wave (no direction); _GRASSBEND_R=<m>: its radius; _SPINCUT=<m>: the spin's
// radius (default 4).
//
// Game side (1.9.0): terrain manager *(0x7001e57bd8): (+0xa58 bit 1: grass loaded), grass = *(*(mgr+0x360)+0x138); the cut
// 0x7001494184(s0 radius, s1 falloff, grass, float pos[3], 1, 1, 1) cuts in a circle around pos (only where pos.y is within
// -0.5..+1.5 m of the ground); 0x7001493b68(s0 radius, s1 0, grass, pos) sways; 0x700139c3dc(s0 radius, s1 0, grass+0x28 system,
// pos, velocity) bends in a direction. *(0x7001e3f528) byte: the cut returns at once when 0.
#define CGRASS_A_CUT 0x7001494184ull
#define CGRASS_A_SWAY 0x7001493b68ull
#define CGRASS_A_WAVE_DIR 0x700139c3dcull
#define CGRASS_A_MGR 0x7001e57bd8ull
#define CGRASS_A_ON 0x7001e3f528ull
#define CGRASS_NEAR_M 120.0f

static int cgrass_c = -1, cgrass_spear_c = -1, cgrass_rustle_c = -1, cgrass_blunt_c = -1;
static bool cgrass_on(void) { return cop_on("SAVAGEWIND_COOP_GRASS", &cgrass_c); }
static bool cgrass_code_ok(void) {
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(CGRASS_A_CUT)) == 0xd102c3ffu && LD32(G(CGRASS_A_SWAY)) == 0x39402008u && LD32(G(CGRASS_A_WAVE_DIR)) == 0x39408808u;
        if (!ok) LOG("[coop] grass: 1.9.0's code differs: off\n");
    }
    return ok > 0;
}

static uint64_t cgrass_mem;  // guest scratch: a position at +0, a bend's position at +0x20 and velocity at +0x30
static struct CGrassFig {
    uint8_t seq;
    bool have_prev;
    float tip_prev[3];
    float last[3];
    uint64_t last_ns;
    uint64_t last_actor;
    char no_cut_said[32];
} cg[FIGURES];
static uint32_t cgrass_gen;
static unsigned cgrass_said, cgrass_rustle_said, cgrass_bend_said;

// The game's grass, or 0 when the terrain has none loaded now
static uint64_t cgrass_obj(void) {
    uint64_t mgr = LD64(G(CGRASS_A_MGR));
    if (!in_window(mgr) || !in_window(mgr + 0xa60) || !((LD8(mgr + 0xa58) >> 1) & 1) || !LD8(G(CGRASS_A_ON))) return 0;
    uint64_t t = LD64(mgr + 0x360), g = in_window(t) && in_window(t + 0x140) ? LD64(t + 0x138) : 0;
    return in_window(g) && in_window(g + 0x40) ? g : 0;
}
static bool cgrass_mem_ok(void) {
    if (!cgrass_mem) cgrass_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
    return cgrass_mem != 0;
}
// Cut the grass in a circle around p (radius m). Returns the game's result (1: there was terrain there).
static int cgrass_cut(Cpu *c, uint64_t g, const float p[3], float radius, float falloff) {
    if (!cgrass_mem_ok()) return 0;
    memcpy((void *)(uintptr_t)cgrass_mem, p, 12);
    Cpu saved = *c;
    memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
    memcpy(&c->v[0], &radius, 4), memcpy(&c->v[1], &falloff, 4);
    c->x[0] = g, c->x[1] = cgrass_mem, c->x[2] = 1, c->x[3] = 1, c->x[4] = 1;
    guest_call(c, G(CGRASS_A_CUT));
    int got = (int)(c->x[0] & 1);
    *c = saved;
    return got;
}
// Rustle / sway the grass around p without cutting it (the game's own call after its cut branch: blunt weapons, spears, the
// outer edge of cutting swings)
static void cgrass_rustle(Cpu *c, uint64_t g, const float p[3], float radius) {
    if (!cgrass_mem_ok()) return;
    memcpy((void *)(uintptr_t)cgrass_mem, p, 12);
    Cpu saved = *c;
    float zero = 0.0f;
    memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
    memcpy(&c->v[0], &radius, 4), memcpy(&c->v[1], &zero, 4);
    c->x[0] = g, c->x[1] = cgrass_mem;
    guest_call(c, G(CGRASS_A_SWAY));
    *c = saved;
}

// The attacks whose blade can hit: the sword combo / dash / spin and the jump / fall / horse attacks
static bool cgrass_attack_anim(int a) {
    return coop_anim_is_cut(a) || a == COOP_ANIM_CUT_JUMP_ST || a == COOP_ANIM_CUT_JUMP_LOOP || a == COOP_ANIM_CUT_JUMP_LAND ||
           a == COOP_ANIM_CUT_FALL || a == COOP_ANIM_CUT_FALL_LAND || a == COOP_ANIM_CUT_HORSE;
}
static bool cgrass_weapon_bone(int b) { return b == COOP_BONE_WEAPON_R || b == COOP_BONE_ARM_R; }  // (HOLDARM: Lsword_* on the forearm)
static float cgrass_reach(const char *name) {  // blade length (m from the grip) by weapon class
    if (!strcmp(name, "Weapon_Lsword_056")) return 1.3f;  // (the Korok Leaf)
    if (!strncmp(name, "Weapon_Lsword_", 14)) return 1.5f;
    if (!strncmp(name, "Weapon_Spear_", 13)) return 1.9f;
    return 1.05f;
}
static bool cgrass_is_spear(const char *name) { return !strncmp(name, "Weapon_Spear_", 13); }
// The weapons whose GeneralParamList WeaponCommon.IsBlunt is set (the game cuts no grass with them; the partner's weapon is only
// a model puppet here, with no params, so they are listed by name). The Korok Leaf blows wind instead: never cut.
static bool cgrass_blunt(const char *name) {
    static const char *const blunt[] = {
        "Lsword_004", "Lsword_005", "Lsword_006", "Lsword_010", "Lsword_011", "Lsword_012", "Lsword_016", "Lsword_017",
        "Lsword_018", "Lsword_019", "Lsword_031", "Lsword_036", "Lsword_037", "Lsword_038", "Lsword_045", "Lsword_054",
        "Lsword_056", "Spear_031",  "Spear_036",  "Sword_004",  "Sword_005",  "Sword_006",  "Sword_019",  "Sword_020",
        "Sword_022",  "Sword_040",  "Sword_043",  "Sword_044",  "Sword_048",  "Sword_049",  "Sword_050",  "Sword_060",
        "Sword_061",  "Sword_062"};
    if (strncmp(name, "Weapon_", 7)) return false;
    if (!cop_on("SAVAGEWIND_COOP_GRASSBLUNT", &cgrass_blunt_c)) return !strcmp(name, "Weapon_Lsword_056");
    for (size_t i = 0; i < sizeof blunt / sizeof *blunt; i++)
        if (!strcmp(name + 7, blunt[i])) return true;
    return false;
}

// Walking / running / sneaking bends the grass at the feet: the game's directional wave (what Link's own chemical body pushes
// every frame), or the plain ripple
static int cgrass_bend_mode(void) {  // 0 off, 1 directional (default), 2 ripple
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_GRASSBEND");
        m = e && !strcmp(e, "0") ? 0 : e && !strcmp(e, "ripple") ? 2 : 1;
    }
    return m;
}
static void cgrass_walk(Cpu *c, int f, const CoopState *rs, uint64_t g, uint64_t now) {
    struct CGrassFig *x = &cg[f];
    int mode = cgrass_bend_mode();
    const float *am = (const float *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX);
    float pos[3] = {am[3], am[7], am[11]};
    bool cont = x->last_actor == fig[f].o.actor && x->last_ns && now - x->last_ns < 200000000ull;
    float dt = cont ? (float)((now - x->last_ns) / 1e9) : 0, v[3] = {0, 0, 0};
    if (dt > 1e-3f) v[0] = (pos[0] - x->last[0]) / dt, v[2] = (pos[2] - x->last[2]) / dt;
    memcpy(x->last, pos, 12), x->last_ns = now, x->last_actor = fig[f].o.actor;
    bool ground = rs->anim == COOP_ANIM_WALK || rs->anim == COOP_ANIM_RUN || rs->anim == COOP_ANIM_DASH || rs->anim == COOP_ANIM_SQUAT_MOVE;
    float speed = sqrtf(v[0] * v[0] + v[2] * v[2]);
    if (!mode || !ground || !cont || !(speed >= 0.5f && speed <= 30.0f)) return;
    static float r = -1;
    if (r < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_GRASSBEND_R");
        r = e ? (float)atof(e) : 1.0f;
        if (!(r >= 0.2f && r <= 5.0f)) r = 1.0f;
    }
    if (mode == 2) {
        cgrass_rustle(c, g, pos, r);
    } else {
        uint64_t sys = LD64(g + 0x28);
        if (!in_window(sys) || !cgrass_mem_ok()) return;
        memcpy((void *)(uintptr_t)(cgrass_mem + 0x20), pos, 12);
        memcpy((void *)(uintptr_t)(cgrass_mem + 0x30), v, 12);
        Cpu saved = *c;
        float zero = 0.0f;
        memset(&c->v[0], 0, 16), memset(&c->v[1], 0, 16);
        memcpy(&c->v[0], &r, 4), memcpy(&c->v[1], &zero, 4);
        c->x[0] = sys, c->x[1] = cgrass_mem + 0x20, c->x[2] = cgrass_mem + 0x30;
        guest_call(c, G(CGRASS_A_WAVE_DIR));
        *c = saved;
    }
    if (cgrass_bend_said < 5) {
        cgrass_bend_said++;
        LOG("[coop] grass: player %d's walk bends the grass (%s, r %.1f, %.1f m/s) at %.1f %.1f %.1f\n", fig[f].pid,
            mode == 2 ? "ripple" : "directional", r, speed, pos[0], pos[1], pos[2]);
    }
}

// One figure's swing: cut and / or rustle along its weapon
static void cgrass_swing(Cpu *c, int f, const CoopState *rs, uint64_t g, uint64_t pinfo) {
    struct CGrassFig *x = &cg[f];
    const CoopGear *gear = &rs->gear[COOP_GEAR_WEAPON];
    Pup *wp = &fig[f].gear[COOP_GEAR_WEAPON];
    char name[32];
    snprintf(name, sizeof name, "%.31s", gear->name);
    if (!cgrass_attack_anim(rs->anim) || !name[0] || !cgrass_weapon_bone(gear->bone)) {
        x->have_prev = false;
        return;
    }
    bool blunt = cgrass_blunt(name), is_spear = cgrass_is_spear(name);
    bool no_cut = blunt || (is_spear && cop_on("SAVAGEWIND_COOP_GRASSSPEAR", &cgrass_spear_c));
    bool rustle_on = cop_on("SAVAGEWIND_COOP_GRASSRUSTLE", &cgrass_rustle_c);
    if (no_cut) {
        if (strncmp(x->no_cut_said, name, sizeof x->no_cut_said - 1)) {
            snprintf(x->no_cut_said, sizeof x->no_cut_said, "%.31s", name);
            LOG("[coop] grass: player %d's %s %s: no grass cut\n", fig[f].pid, name, blunt ? "is blunt" : "is a spear");
        }
        if (!rustle_on) {
            x->have_prev = false;
            return;
        }
    } else {
        x->no_cut_said[0] = 0;
    }
    bool fresh = rs->anim_seq != x->seq;
    if (fresh) x->seq = rs->anim_seq, x->have_prev = false;
    const float *am = (const float *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX);
    // the blade: the weapon puppet's matrix when it is up, else the avatar's bone times the sent offset (what gear_frame puts it at)
    float m[12];
    if (owned_alive(&wp->o, pinfo) && wp->frames >= 2) {
        memcpy(m, (const void *)(uintptr_t)(wp->o.actor + ACTOR_MTX), sizeof m);
    } else {
        float bm[12];
        if (!bone_matrix(c, fig[f].o.actor, bone_names[gear->bone], bm)) { x->have_prev = false; return; }
        mtx_mul(bm, gear->rel, m);
    }
    for (int k = 0; k < 12; k++)
        if (!isfinite(m[k]) || fabsf(m[k]) > 100000.0f) { x->have_prev = false; return; }
    float reach = cgrass_reach(name);
    // A charged spin sweeps a full circle: that whole disc is cut once when it starts (a radius of 4 m, 12 overlapping circles at
    // 60% for a solid disc; the game's cut covers about R / 2), then the per-frame cut as usual
    if (!no_cut && fresh && rs->anim == COOP_ANIM_CUT_SPIN) {
        static float base = -1;
        if (base < 0) {
            const char *e = getenv("SAVAGEWIND_COOP_SPINCUT");
            base = e ? (float)atof(e) : 4.0f;
            if (!(base >= 1.0f && base <= 15.0f)) base = 4.0f;
        }
        float ctr[3] = {am[3], am[7] + 0.3f, am[11]};
        int got = cgrass_cut(c, g, ctr, base * 2.0f, 8.0f);
        for (int k = 0; k < 12; k++) {
            float an = (float)k * (6.2831853f / 12.0f);
            float p[3] = {ctr[0] + sinf(an) * base * 0.6f, ctr[1], ctr[2] + cosf(an) * base * 0.6f};
            cgrass_cut(c, g, p, base * 0.9f, 8.0f);
        }
        LOG("[coop] grass: player %d's spin cuts the disc r %.2f around %.2f %.2f %.2f (game %d)\n", fig[f].pid, base * 2.0f, ctr[0],
            ctr[1], ctr[2], got);
    }
    // The blade runs along the weapon's y axis; the game's own cut is one circle a frame at the weapon's body centre (about
    // mid-blade), R = blade * 1.4, falloff 4 (the charged spin: R = blade * 2.7, falloff 8, one blade out from Link)
    float tip[3] = {m[3] + m[1] * reach * 0.5f, m[7] + m[5] * reach * 0.5f, m[11] + m[9] * reach * 0.5f};
    float rad = reach * 1.4f, fo = 4.0f, spin_bx = 0, spin_bz = 0;
    if (rs->anim == COOP_ANIM_CUT_SPIN) {
        float bx = m[1], bz = m[9], bl = sqrtf(bx * bx + bz * bz);
        if (bl > 1e-3f) bx /= bl, bz /= bl;
        else bx = am[2], bz = am[10];
        spin_bx = bx, spin_bz = bz;
        tip[0] = am[3] + bx * reach, tip[1] = am[7] + 0.3f, tip[2] = am[11] + bz * reach;
        rad = reach * 2.7f, fo = 8.0f;
    } else if (rs->anim == COOP_ANIM_CUT_JUMP_LAND || rs->anim == COOP_ANIM_CUT_FALL_LAND) {
        rad = reach * 2.0f;
    }
    if (rad < 1.2f) rad = 1.2f;
    if (!no_cut) {
        int got = cgrass_cut(c, g, tip, rad, fo);
        if (x->have_prev) {  // (a swing moves the blade ~0.3 m a frame: also halfway from the last frame's centre)
            float h[3] = {(tip[0] + x->tip_prev[0]) * 0.5f, (tip[1] + x->tip_prev[1]) * 0.5f, (tip[2] + x->tip_prev[2]) * 0.5f};
            cgrass_cut(c, g, h, rad, fo);
        }
        memcpy(x->tip_prev, tip, 12), x->have_prev = true;
        if (cgrass_said < 40) {
            cgrass_said++;
            LOG("[coop] grass: player %d's swing (seq %u) cuts r %.2f at %.2f %.2f %.2f (game %d)\n", fig[f].pid, (unsigned)rs->anim_seq, rad,
                tip[0], tip[1], tip[2], got);
        }
    }
    if (!rustle_on) return;
    // The game's unconditional sway call: spears push R = 3.0 m around the tip; other weapons advance forward (+0.4 m, spin +1.0 m)
    // with R = reach * (spin 3.7, landing 2.5, else 1.8)
    float sp[3], srad;
    if (is_spear) {
        float off = reach + 0.3f;
        sp[0] = m[3] + m[1] * off, sp[1] = m[7] + m[5] * off, sp[2] = m[11] + m[9] * off;
        srad = 3.0f;
    } else if (rs->anim == COOP_ANIM_CUT_SPIN) {
        sp[0] = tip[0] + spin_bx, sp[1] = tip[1], sp[2] = tip[2] + spin_bz;
        srad = reach * 3.7f;
    } else {
        sp[0] = tip[0] + m[1] * 0.4f, sp[1] = tip[1] + m[5] * 0.4f, sp[2] = tip[2] + m[9] * 0.4f;
        srad = reach * (rs->anim == COOP_ANIM_CUT_JUMP_LAND || rs->anim == COOP_ANIM_CUT_FALL_LAND ? 2.5f : 1.8f);
    }
    if (srad < 1.8f) srad = 1.8f;
    if (no_cut && fresh && rs->anim == COOP_ANIM_CUT_SPIN && !is_spear) {  // (a charged blunt spin, a hammer: the ring around the avatar)
        float ctr[3] = {am[3], am[7] + 0.3f, am[11]};
        cgrass_rustle(c, g, ctr, srad);
        for (int k = 0; k < 8; k++) {
            float an = (float)k * (6.2831853f / 8.0f);
            float p[3] = {ctr[0] + sinf(an) * reach * 1.5f, ctr[1], ctr[2] + cosf(an) * reach * 1.5f};
            cgrass_rustle(c, g, p, srad * 0.7f);
        }
    }
    cgrass_rustle(c, g, sp, srad);
    if (no_cut) {
        if (x->have_prev) {
            float h[3] = {(sp[0] + x->tip_prev[0]) * 0.5f, (sp[1] + x->tip_prev[1]) * 0.5f, (sp[2] + x->tip_prev[2]) * 0.5f};
            cgrass_rustle(c, g, h, srad);
        }
        memcpy(x->tip_prev, sp, 12), x->have_prev = true;
        if (cgrass_rustle_said < 20) {
            cgrass_rustle_said++;
            LOG("[coop] grass: player %d's %s rustles r %.2f at %.2f %.2f %.2f\n", fig[f].pid, name, srad, sp[0], sp[1], sp[2]);
        }
    }
}

// Every frame (net_frame, after the figures were moved and animated)
static void grass_frame(Cpu *c, uint64_t pinfo) {
    if (!cgrass_on() || !cgrass_code_ok()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (cop_g.gen != cgrass_gen) cgrass_gen = cop_g.gen, memset(cg, 0, sizeof cg);
    if (!ok || load_on || framepace_in_menu()) return;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    uint64_t g = 0;
    bool g_known = false;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || !fig[f].avatar || !owned_alive(&fig[f].o, pinfo) || net_frames - fig[f].born < 6) {
            cg[f].have_prev = false, cg[f].last_ns = 0;
            continue;
        }
        float dx = fig[f].pos[0] - me[0], dz = fig[f].pos[2] - me[2];
        if (!(dx * dx + dz * dz <= CGRASS_NEAR_M * CGRASS_NEAR_M)) {
            cg[f].have_prev = false, cg[f].last_ns = 0;
            continue;
        }
        CoopState rs;
        double age = 99;
        coop_net_view(fig[f].pid);
        bool have = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        if (!have || age > 0.5 || rs.area != here) {
            cg[f].have_prev = false, cg[f].last_ns = 0;
            continue;
        }
        if (!g_known) g = cgrass_obj(), g_known = true;
        if (!g) return;
        cgrass_walk(c, f, &rs, g, now);
        cgrass_swing(c, f, &rs, g, pinfo);
    }
}

// (rt_coop_frame: no world: loading, or the title screen)
static void grass_not_in_world(void) { memset(cg, 0, sizeof cg), cgrass_gen = 0; }
// (coop_reset: the game rebooted, its guest memory is gone)
static void grass_reset(void) { grass_not_in_world(), cgrass_mem = 0; }
