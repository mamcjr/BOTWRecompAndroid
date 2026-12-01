// Part of runtime/coop.c (included there, same translation unit): shots of enemies that the other phone's player faces:
// rocks, fireballs, ice and shock balls. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright
// (c) 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/shots.inc (shots_scan, shots_frame,
// shot_hit_send, shots_view, shots_ev). The elemental status of a fire / ice / shock shot is coop_elem.inc's celem_foe_hit, the
// guard sparkles coop_pvp.inc's pvp_guard_fx_req, Guardian beams coop_beams.inc. Not ported: `coop shotprobe`, `coop shottrace`,
// hitwho (dev probes).
//
// Include after coop_arrows.inc (it defines the proj_* helpers used here) and after coop_enemies.inc.
//
// The rule (the reference's, 2026-11-15): rocks, fireballs and the like that enemies throw are actors of the game's
// "Bullet" profile (Octarock_Bullet, Rock_Weapon, FireRodLv1Fire, Lizalfos_IceBall, ...). Only the game that runs an
// enemy's AI has its shots (coop_enemies.inc: e->mine, not following): when the enemy aims at the partner's avatar, the
// shot flies at the avatar and would never hurt the partner. Here, a shot of a known kind that appears within SHOT_FOE_M
// of an enemy we run (and not right at our Link) is followed every frame; when its path passes through the avatar's body
// capsule, or it bursts / vanishes right at it (they break on the avatar's collision body), a reliable COOP_EV_AREAFX
// kind 5 tells the partner's game, whose Link takes the hit by the game's rules there: a shield held toward it blocks it,
// damage = the shot's own Attack Power where known (SHOT kinds' pw: Octorok rock 2, boulder 8, bomb 30, ...), else the
// shooter's (coop_enemy_power.txt if the overlay has it; 4 when unknown), big rocks / bombs knock down, it can take the
// last heart. The following copy of the enemy in the other game shoots nothing (its AI is off).
// The shots flying now (up to COOP_SHOT_VIEWS, with a model: the Octorok rock, snow rock, the thrown rock, the giant's
// boulder) also go in the state packets (coop_net_set_shot_views); the partner shows each as a physics-free puppet moved
// to where the newest sample says plus its velocity for the sample's age (fire / ice / shock balls are effects with no
// model: not shown). A puppet not needed is parked 40 m under our Link and kept 20 s, then deleted.
// More than one other player (SAVAGEWIND_COOP_MULTISHOTS=0: the partner's only): every avatar of a player whose world is shared
// can be hit (a followed shot is tested against the avatar nearest to it, its near-pass state restarts when that changes; a hit
// on the partner is a plain event, on any other player coop_net_send_event_to), and the shots of each such player's packet are
// shown, one puppet set per player id. The wire is unchanged: each player's state packet already carries its own shots.
// Polling only (no function wraps), the same in Recompiled and Native mode. A save load or an area change drops every
// tracked shot and puppet pointer (arrows' proj_tick). Switches: SAVAGEWIND_COOP_FOE_SHOTS=0 turns the file off (hits and
// views), SAVAGEWIND_COOP_SHOTVIEW=0 only the puppets.
// Needs in the overlay (coop_overlay.c; without them the shots are not shown, once logged): puppets Dm_CoopW_OctRock
// (model Octarock_Rock of Enemy_Octarock), _OctRockSnow (Octarock_RockSnow), _RockWeapon (Rock_Weapon of Obj_Rock_Weapon),
// _GiantRock (Enemy_Giant_Stone of Enemy_Giant), listed in coop_gear.txt.

#define SHOT_MAX 16
#define SHOT_FOE_M 5.0f      // a new shot this close to an enemy we run (feet + 1 m) is that enemy's
#define SHOT_OURS_M 2.0f     // ... but not this close to our Link (our own rod's shot)
#define SHOT_FLY_MPS 3.0f    // faster than this: flying (a rock in a hand before the throw is not a hit)
#define SHOT_BODY_R 0.5f     // the avatar's body radius, plus the shot's own
#define SHOT_IDLE_NS 6000000000ull
#define SHOT_STOP_R 0.4f     // a flight that ends < SHOT_STOP_NS after passing this much beyond R: it hit the body
#define SHOT_STOP_NS 300000000ull  // (rocks bounce off the avatar's collision body 0.75-1.2 m out)
#define SHOT_JUMP_MPS 150.0f  // faster than this: put back (a reused shot), not flying (rocks fly up to ~80 m/s)
static const struct ShotKind { const char *name; uint8_t cls, knock; float r; int16_t pw; } shot_kinds[] = {
    {"Octarock_Bullet", COOP_SHOT_ROCK, 0, 0.35f, 2},     {"Octarock_Bullet_L", COOP_SHOT_ROCK, 0, 0.5f, 0},
    {"Octarock_SnowBullet", COOP_SHOT_ROCK, 0, 0.35f, 2}, {"OctObj_Stone_01", COOP_SHOT_ROCK, 0, 0.4f, 0},
    {"Rock_Weapon", COOP_SHOT_ROCK, 0, 0.4f, 0},             {"Rock_Moriblin", COOP_SHOT_ROCK, 0, 0.5f, 0},
    {"Giant_Rock_Weapon", COOP_SHOT_ROCK, 1, 1.2f, 8},    {"Giant_Bomb_Weapon", COOP_SHOT_BOMB, 1, 1.5f, 30},
    {"Lizalfos_IceBall", COOP_SHOT_ICE, 0, 0.5f, 0},         {"Lizalfos_ElectricWaterBall", COOP_SHOT_SHOCK, 0, 0.5f, 40},
    {"Lizalfos_Lava", COOP_SHOT_FIRE, 0, 0.5f, 0},           {"Lizalfos_Water", COOP_SHOT_ROCK, 0, 0.5f, 0},
    {"LizalfosFlame", COOP_SHOT_FIRE, 0, 0.6f, 24},       {"LynelFlame", COOP_SHOT_FIRE, 0, 0.8f, 0},
    {"FireRodLv1Fire", COOP_SHOT_FIRE, 0, 0.6f, 0},          {"FireRodLv2Fire", COOP_SHOT_FIRE, 0, 0.6f, 0},
    {"IceRodLv1Ice", COOP_SHOT_ICE, 0, 0.6f, 0},             {"IceRodLv2Ice", COOP_SHOT_ICE, 0, 0.6f, 0},
    {"ThunderRodLv1Thunder", COOP_SHOT_SHOCK, 0, 0.6f, 0},   {"ThunderRodLv2Thunder", COOP_SHOT_SHOCK, 0, 0.6f, 0},
    {"Wizzrobe_WeatherIceBall", COOP_SHOT_ICE, 1, 1.0f, 0},
};
#define SHOT_KINDS ((int)(sizeof shot_kinds / sizeof shot_kinds[0]))
static const char *const shot_class_names[COOP_SHOT_TYPES] = {"rock", "fire", "ice", "shock", "bomb"};
static int shots_c = -1, shot_view_c = -1;
static bool shots_on(void) { return proj_sw("SAVAGEWIND_COOP_FOE_SHOTS", &shots_c); }
static int shot_foe_hits;  // (hits told the other game since start; for the log)

static struct ShotTrack {
    uint64_t actor, unit, foe;
    uint32_t id;
    int8_t kind;
    bool flew, hit;  // (hit: this flight was already told)
    int power;
    float prev[3], vel[3], top_v;
    float app_vel[3];  // (velocity before a bounce)
    // this flight's nearest pass within SHOT_STOP_R of the avatar's body axis: when, how near, and the straight path's distance there
    float near_line, near_d;
    int8_t tpid;  // the player whose avatar the near-pass state above is about (zeroed with it)
    uint64_t near_ns, last_ns, born_ns;
    char foe_name[48];
} fshots[SHOT_MAX];
static uint32_t shot_done_ids[32];
static unsigned shot_done_n;

// The model the other game shows for a flying shot (COOP_SHOTV_*; fire / ice / shock balls have none)
static int shot_view_kind(const char *nm) {
    if (!strcmp(nm, "Octarock_Bullet") || !strcmp(nm, "Octarock_Bullet_L")) return COOP_SHOTV_OCT_ROCK;
    if (!strcmp(nm, "Octarock_SnowBullet")) return COOP_SHOTV_OCT_SNOW;
    if (!strcmp(nm, "Rock_Weapon") || !strcmp(nm, "Rock_Moriblin")) return COOP_SHOTV_ROCK;
    if (!strcmp(nm, "Giant_Rock_Weapon")) return COOP_SHOTV_GIANT_ROCK;
    return COOP_SHOTV_NONE;
}
static const char *const shot_view_pup[COOP_SHOTV_KINDS] = {"", "Dm_CoopW_OctRock", "Dm_CoopW_OctRockSnow",
                                                             "Dm_CoopW_RockWeapon", "Dm_CoopW_GiantRock"};

static bool shot_alive(const struct ShotTrack *s) {
    return in_window(s->actor) && in_window(s->unit) && LD32(s->unit + UNIT_ID) == s->id &&
           LD64(s->unit + UNIT_ACTOR) == s->actor && LD8(s->actor + PROC_STATE) != 3;
}
static int shot_kind(const char *nm) {
    for (int k = 0; k < SHOT_KINDS; k++)
        if (!strcmp(nm, shot_kinds[k].name)) return k;
    return -1;
}
// Is an enemy we run within 50 m of an avatar? (then new shots are looked for every 2nd frame)
static bool shot_fight_near(const ProjTarget *tg, int nt) {
    for (int i = 0; i < enemy_count; i++) {
        const struct Enemy *e = &enemies[i];
        if (!e->actor || !e->mine || e->following || e->last <= 0 || !in_window(e->actor + ACTOR_MTX + 0x30)) continue;
        const float *m = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
        for (int k = 0; k < nt; k++) {
            float dx = m[3] - tg[k].mid[0], dz = m[11] - tg[k].mid[2];
            if (dx * dx + dz * dz < 50.0f * 50.0f) return true;
        }
    }
    return false;
}

// New shots (the process ring walked natively: names only, no game calls)
struct ShotScan { const float *me; uint64_t now; };
static void shot_scan_cb(uint64_t a, uint64_t u, const char *nm, void *vc) {
    const struct ShotScan *sc = vc;
    int k = shot_kind(nm);
    if (k < 0) return;
    uint32_t id = LD32(a + PROC_ID);
    int free_i = -1;
    bool known = false;
    for (int i = 0; i < SHOT_MAX; i++) {
        if (fshots[i].actor == a && fshots[i].id == id) known = true;
        if (free_i < 0 && (!fshots[i].actor || !shot_alive(&fshots[i]))) free_i = i;
    }
    if (known || free_i < 0) return;
    bool seen = false;
    for (int i = 0; i < 32; i++)
        if (shot_done_ids[i] == id) seen = true;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    float p[3] = {m[3], m[7], m[11]};
    struct Enemy *foe = proj_dist3(p, sc->me) > SHOT_OURS_M ? proj_foe(p, SHOT_FOE_M) : NULL;
    if (!foe) return;
    struct ShotTrack *s = &fshots[free_i];
    memset(s, 0, sizeof *s);
    s->actor = a, s->unit = u, s->id = id, s->kind = (int8_t)k, s->foe = foe->actor;
    memcpy(s->prev, p, 12);
    s->last_ns = s->born_ns = sc->now;
    snprintf(s->foe_name, sizeof s->foe_name, "%s", foe->name);
    int pw = shot_kinds[k].pw > 0 ? shot_kinds[k].pw : proj_enemy_power(foe->name);
    s->power = pw > 0 ? pw : 4;
    if (!seen) shot_done_ids[shot_done_n++ % 32] = id;
    static unsigned said;
    if (!seen && said++ < 60)
        LOG("[coop] shots: %s's %s (%llx, power %d)\n", foe->name, nm, (unsigned long long)a, s->power);
}

static void shot_hit_send(struct ShotTrack *s, int pid, const float p[3], float dist, float v, const char *how) {
    const struct ShotKind *k = &shot_kinds[s->kind];
    float dir[3] = {s->vel[0], 0, s->vel[2]}, l = sqrtf(dir[0] * dir[0] + dir[2] * dir[2]);
    if (l > 1e-3f) dir[0] /= l, dir[2] /= l;
    else dir[0] = 0, dir[2] = 1;
    int power = s->power > 400 ? 400 : s->power < 0 ? 0 : s->power;
    CoopAreaFx e = {COOP_AREAFX_FOE_SHOT, (uint8_t)(k->cls | (k->knock ? COOP_SHOT_KNOCK : 0)), (int16_t)power,
                    {p[0], p[1], p[2]}, {dir[0], 0, dir[2]}, 0};
    bool ok = coop_areafx_ok(&e) && proj_hit_tell(pid, &e);
    if (ok) shot_foe_hits++;
    LOG("[coop] shots: %s's %s hit player %d (%s, %.2f m from the body axis, %.1f m/s, power %d): %s\n", s->foe_name,
        k->name, pid, how, dist, v, power, ok ? "told them" : "NOT sent");
    s->hit = true;
}

// ---- the shots of the other players' enemies, shown here (receiver): one puppet per slot of each player's state packet
// (each player's packet carries its own, the host relays them: per player id; MULTISHOTS=0: the partner's only)
#define SHOT_KEEP_NS 20000000000ull
#define SHOT_LEAD_MAX_S 0.15f
static struct ShotPup { ProjPup p; uint64_t used_ns; bool shown; } shot_pup[COOP_MAX_PLAYERS][COOP_SHOT_VIEWS];
static void shots_view(Cpu *c, const float me[3], uint64_t now) {
    static int have[COOP_SHOTV_KINDS];  // 0 unknown, 1 in the overlay, -1 not
    uint32_t who = proj_players(multishots_on()) & coop_net_players(3.0);
    for (int pl = 0; pl < COOP_MAX_PLAYERS; pl++) {
        CoopState rs;
        CoopShotView sv[COOP_SHOT_VIEWS];
        double age = 99, sage = 99;
        bool mine = false;
        for (int i = 0; i < COOP_SHOT_VIEWS; i++) mine |= shot_pup[pl][i].p.actor != 0;
        if (!mine && !(who >> pl & 1)) continue;  // (nothing of that player's to show, park or drop)
        coop_net_view(who >> pl & 1 ? pl : COOP_VIEW_NONE);
        bool show = (who >> pl & 1) && proj_sw("SAVAGEWIND_COOP_SHOTVIEW", &shot_view_c) && proj_ready &&
                    coop_net_get_remote(&rs, &age) && age < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == local_area() &&
                    coop_net_remote_shot_views(sv, &sage) && sage < 0.5;
        coop_net_view(-1);
        for (int i = 0; i < COOP_SHOT_VIEWS; i++) {
            struct ShotPup *sp = &shot_pup[pl][i];
            if (sp->p.actor && !proj_pup_alive(&sp->p)) proj_pup_forget(&sp->p), sp->shown = false;
            const CoopShotView *v = show && sv[i].kind < COOP_SHOTV_KINDS && sv[i].kind != COOP_SHOTV_NONE &&
                                    proj_dist3(sv[i].pos, me) < 150.0f ? &sv[i] : NULL;
            const char *name = v ? shot_view_pup[v->kind] : "";
            if (v && !have[v->kind]) {
                have[v->kind] = proj_pup_exists(name) ? 1 : -1;
                if (have[v->kind] < 0) LOG("[coop] shots: no %s in the overlay: their shots are not shown\n", name);
            }
            if (v && have[v->kind] < 0) v = NULL;
            if (!v) {  // (park it, or let it go after a while)
                if (!sp->p.actor) continue;
                if (now - sp->used_ns > SHOT_KEEP_NS) { proj_pup_drop(c, &sp->p); sp->shown = false; continue; }
                if (sp->shown) LOG("[coop] shots: player %d's %s is gone (parked)\n", pl, sp->p.name);
                sp->shown = false;
                proj_park(&sp->p, me);
                continue;
            }
            float lead = (float)sage + 1.0f / 60;
            if (lead > SHOT_LEAD_MAX_S) lead = SHOT_LEAD_MAX_S;
            float at[3];
            for (int k = 0; k < 3; k++) at[k] = v->pos[k] + v->vel[k] * lead;
            if (!proj_pup_make(c, &sp->p, name, at, "shots")) continue;
            if (!sp->shown)
                LOG("[coop] shots: player %d's %s shown at %.1f %.1f %.1f, %.0f m/s (sample %.0f ms old)\n", pl, name, at[0], at[1],
                    at[2], sqrtf(v->vel[0] * v->vel[0] + v->vel[1] * v->vel[1] + v->vel[2] * v->vel[2]), sage * 1000);
            sp->shown = true, sp->used_ns = now;
            float m[12] = {1, 0, 0, at[0], 0, 1, 0, at[1], 0, 0, 1, at[2]};
            proj_put(sp->p.actor, m);
        }
    }
}

// An enemy shot of another player's game hit our Link there (game thread, from the event dispatch)
static void shot_hit_ev(const CoopAreaFx *e, int origin) {
    if (!shots_on() || !proj_ready) return;
    uint64_t pinfo = proj_pinfo(), pa = pinfo ? LD64(pinfo + PINFO_PLAYER) : 0;
    if (!pa) return;
    const float *me = (const float *)(uintptr_t)(pinfo + PINFO_POS);
    float body[3] = {me[0], me[1] + 0.9f, me[2]}, dist = proj_dist3(body, e->pos);
    bool same_area = proj_origin_here(origin, multishots_on());
    int cls = e->flags & COOP_SHOT_CLASS;
    bool knock = (e->flags & COOP_SHOT_KNOCK) != 0;
    const char *what = cls < COOP_SHOT_TYPES ? shot_class_names[cls] : "shot";
    bool ok = same_area && dist < 3.0f && proj_victim_ok(pa);
    LOG("[coop] shots: an enemy's %s shot hit us there (%.1f m from us here): %s\n", what, dist,
        ok ? "hit" : "out of reach / can't be hit now");
    if (!ok) return;
    float from[3] = {e->pos[0] - e->dir[0] * 2, e->pos[1], e->pos[2] - e->dir[2] * 2};
    if (proj_guarded(pa, from)) {
        LOG("[coop] shots: blocked the %s shot with the shield\n", what);
        pvp_guard_fx_req(from);
        return;
    }
    int life = (int)LD32(pa + PROJ_LIFE), level = knock ? 2 : 1;
    float dir[3] = {e->dir[0], 0, e->dir[2]};
    int got = proj_hit_link(pa, e->damage, level, level == 2 ? 0x15 : 0x11, level == 2 ? 0x10 : 0x14, dir);
    LOG("[coop] shots: %s shot: -%d life (%d -> %d), %s\n", what, got, life, life - got,
        level == 2 ? "knocked down" : "medium reaction");
    if (got >= 0 && got < life && cls >= COOP_SHOT_FIRE && cls <= COOP_SHOT_SHOCK) celem_foe_hit(COOP_ARROW_FIRE + (unsigned)(cls - COOP_SHOT_FIRE));
}

// The reliable events the main dispatch takes (share_frame's loop): ours is AREAFX kind 5
static void shots_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type != COOP_EV_AREAFX || len != (int)sizeof(CoopAreaFx)) return;
    CoopAreaFx e;
    memcpy(&e, data, sizeof e);
    if (coop_areafx_ok(&e) && e.kind == COOP_AREAFX_FOE_SHOT) shot_hit_ev(&e, origin);
}

// ---- the shots of enemies we run (sender), the puppets of the partner's (receiver): every frame, with a world up
static void shots_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    uint64_t now = plat_now_ns();
    static uint32_t epoch_seen;
    bool ready = proj_tick();
    if (epoch_seen != proj_epoch) {  // (a load / an area change: its actors are gone, nothing is deleted)
        epoch_seen = proj_epoch;
        memset(fshots, 0, sizeof fshots);
        memset(shot_done_ids, 0, sizeof shot_done_ids);
        for (int pl = 0; pl < COOP_MAX_PLAYERS; pl++)
            for (int i = 0; i < COOP_SHOT_VIEWS; i++) shot_pup[pl][i].shown = false, proj_pup_forget(&shot_pup[pl][i].p);
        coop_net_set_shot_views(NULL, 0);
    }
    if (!ready) return;
    shots_view(c, me, now);
    if (!shots_on()) return;
    ProjTarget tgs[COOP_MAX_PLAYERS];
    int ntg = proj_targets(pinfo, tgs, COOP_MAX_PLAYERS, multishots_on());
    if (ntg <= 0) {
        memset(fshots, 0, sizeof fshots);
        coop_net_set_shot_views(NULL, 0);
        return;
    }
    float eye[3] = {me[0], me[1] + 1.0f, me[2]};
    static unsigned frame;
    frame++;
    bool foes = proj_foes_here();
    if (foes && (frame % 10 == 0 || (frame % 2 == 0 && shot_fight_near(tgs, ntg)))) {
        struct ShotScan sc = {eye, now};
        proj_ring(LD64(pinfo + PINFO_PLAYER), shot_scan_cb, &sc);
    }
    for (int i = 0; i < SHOT_MAX; i++) {
        struct ShotTrack *s = &fshots[i];
        if (!s->actor) continue;
        const struct ShotKind *k = &shot_kinds[s->kind];
        float R = SHOT_BODY_R + k->r;
        bool alive = shot_alive(s);
        float p[3] = {0, 0, 0}, v = 0, prev[3];
        memcpy(prev, s->prev, 12);
        // (the avatar nearest to the shot is the one tested; the near-pass state is per avatar: a new one starts it over)
        const ProjTarget *tp = proj_nearest(tgs, ntg, prev);
        if (!tp) {  // (a place that is no number)
            memset(s, 0, sizeof *s);
            continue;
        }
        const ProjTarget tg = *tp;
        if (s->tpid != tg.pid) s->tpid = (int8_t)tg.pid, s->near_ns = 0, s->near_d = s->near_line = 0;
        if (alive) {
            const float *m = (const float *)(uintptr_t)(s->actor + ACTOR_MTX);
            p[0] = m[3], p[1] = m[7], p[2] = m[11];
            double dt = now > s->last_ns ? (now - s->last_ns) / 1e9 : 0;
            if (dt < 0.001) continue;  // (the same game frame twice)
            s->last_ns = now;
            if (dt < 0.3) v = (float)(proj_dist3(p, prev) / dt);
        }
        float pv = sqrtf(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1] + s->vel[2] * s->vel[2]);
        // (an Octorok's rocks are kept and reused, waiting inside it between shots: the same actor flies again and again.
        // After a hit it is put back at once (a jump far faster than a rock) or stops)
        bool jump = alive && v > SHOT_JUMP_MPS;
        bool ended = s->flew && (!alive || jump || v < 0.5f);
        if (ended) {
            // The flight ended: it burst on the avatar's collision body, the ground, or was put back. One more frame along
            // its last velocity from where it was last seen: through the body = a hit.
            float ahead[3] = {prev[0] + s->vel[0] * 0.08f, prev[1] + s->vel[1] * 0.08f, prev[2] + s->vel[2] * 0.08f};
            float d = proj_seg_seg(prev, ahead, tg.lo, tg.hi);
            bool stopped_at = s->near_ns && now - s->near_ns < SHOT_STOP_NS && s->near_d < R + SHOT_STOP_R &&
                              proj_seg_seg(prev, prev, tg.lo, tg.hi) < R + SHOT_STOP_R + 0.6f &&  // (it stopped right there)
                              s->near_line < R;  // (and was coming straight at the body)
            if (!s->hit && (d < R + 0.3f || stopped_at)) shot_hit_send(s, tg.pid, prev, d < R + 0.3f ? d : s->near_d, pv, "burst at the body");
            s->flew = s->hit = false, s->top_v = 0, s->near_ns = 0;
        }
        if (!alive) { memset(s, 0, sizeof *s); continue; }
        memcpy(s->prev, p, 12);
        if (jump) { memset(s->vel, 0, sizeof s->vel); continue; }
        float dtv = v > 0 ? proj_dist3(p, prev) / v : 0;
        if (dtv > 0) for (int j = 0; j < 3; j++) s->vel[j] = (p[j] - prev[j]) / dtv;
        else memset(s->vel, 0, sizeof s->vel);
        if (v > SHOT_FLY_MPS) s->flew = true, s->born_ns = now;
        if (v > s->top_v) s->top_v = v;
        if (v > SHOT_FLY_MPS && v >= 0.6f * s->top_v) memcpy(s->app_vel, s->vel, 12);  // (before any bounce)
        float d = proj_seg_seg(prev, p, tg.lo, tg.hi);
        if (s->flew && !s->hit && v > SHOT_FLY_MPS && d < R) shot_hit_send(s, tg.pid, p, d, v, "through the body");
        if (s->flew && d < R + SHOT_STOP_R && (!s->near_ns || d < s->near_d)) {
            s->near_d = d;
            // (the avatar's collision body stops rocks ~1 m from its axis, wider than a Link: a stop there is a hit only
            // when the straight path it came on would have gone through a Link's body)
            float a1[3] = {prev[0] + s->app_vel[0] * 0.15f, prev[1] + s->app_vel[1] * 0.15f, prev[2] + s->app_vel[2] * 0.15f};
            s->near_line = proj_seg_seg(prev, a1, tg.lo, tg.hi);
        }
        if (s->flew && d < R + SHOT_STOP_R) s->near_ns = now;
        bool near = proj_dist3(p, tg.mid) < 40.0f;
        if (!s->flew && !near && now - s->born_ns > SHOT_IDLE_NS) memset(s, 0, sizeof *s);  // (far away and resting: let go)
    }
    // the shots flying now go to the partner, which shows them (shots_view)
    CoopShotView sv[COOP_SHOT_VIEWS];
    int n = 0;
    for (int i = 0; i < SHOT_MAX && n < COOP_SHOT_VIEWS; i++) {
        struct ShotTrack *s = &fshots[i];
        int vk = s->actor && s->flew ? shot_view_kind(shot_kinds[s->kind].name) : COOP_SHOTV_NONE;
        if (vk == COOP_SHOTV_NONE) continue;
        sv[n] = (CoopShotView){.kind = (uint8_t)vk};
        memcpy(sv[n].pos, s->prev, 12), memcpy(sv[n].vel, s->vel, 12);
        n++;
    }
    coop_net_set_shot_views(sv, n);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void shots_not_in_world(void) {
    proj_not_in_world();
    coop_net_set_shot_views(NULL, 0);
}

// (coop_reset: the game rebooted, its actors and guest memory are gone: nothing is touched)
static void shots_reset(void) {
    memset(fshots, 0, sizeof fshots);
    memset(shot_pup, 0, sizeof shot_pup);
    memset(shot_done_ids, 0, sizeof shot_done_ids);
    shot_done_n = 0;
    proj_epoch++;
}
