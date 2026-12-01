// Part of runtime/coop.c (included there, same translation unit; after coop_objects.inc, coop_enemies.inc and coop_switches.inc,
// and after coop_grass.inc / coop_trees.inc for nothing but the order): the two pieces coop_objects.inc's header lists as not
// ported - things broken while the players are apart ("far breaks"), and the Korok Leaf's gust on rafts.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/objects.inc (farbrk_*, fb_*, raft_gust) and the gust trigger of runtime/coop/pvp.inc (pvp_wind).
// The Leaf knocking the other player's Link down is coop_pvp.inc's (pvp_wind, SAVAGEWIND_COOP_PVP=1). The RAFTRIDER claim
// rule and raft_shared_ride (RAFTCALM) are in coop_collide.inc (ccol_calm_off, ccol_raft_shared: they read the bodies). Not ported: the
// `coop objtrace` probes. Nothing new on the wire: the far breaks use the existing OBJECTS_EV 8 (kind GONE, pad 1), exactly as
// coop_objects.inc's brk_pend_flush already sends it when the players are together.
//
// Far breaks (SAVAGEWIND_COOP_FARBREAK=0: off; SAVAGEWIND_COOP_BREAK=0 and _OBJECTS=0 also turn it off). coop_objects.inc tracks
// and shares breakables (pots, barrels, crates, ore, breakable rocks, town pots...) only while another player is within 120 m
// (overworld) or in the same shrine; what breaks while the players are apart, and a break received for a thing that is not
// tracked, was lost. Now (overworld only: hashes are not unique across maps):
//  - every overworld break we see while apart goes out as the same EV_OBJ gone event (pad 1), and both sides REMEMBER the HashId
//    for the session (512 hashes, 60 min each: ore and pots come back after a blood moon; forgotten at a save load);
//  - a watch list of the breakables loaded around us (HashId, position; at most 192 within 150 m, a few new ones per look, one
//    look every 2 s); one whose HashId is remembered is removed silently (no break effect, no drops: the loot stayed with whoever
//    broke it) as soon as it is loaded; one that vanishes within 40 m of us while we are apart is a break (a debounce of 250 ms,
//    and more than BRK_MASS at once is a load or an unload: nothing sent).
//  - while a player is within 120 m (the 120 m coop_objects.inc uses) it owns the breakables; the watch only removes what it
//    knows was broken, through the tracked entry (kill_ns set, so its removal is not sent back).
// More than two players: the events go to every world player (the host relays them), so every game remembers every far break.
//
// Raft gusts (SAVAGEWIND_COOP_RAFTGUST=0: off; _RAFTGUST_V=<m/s>: the push, default 3). The Leaf's wind is no actor: it only
// moves things in the swinger's own game. When another player's avatar swings the Korok Leaf (Weapon_Lsword_056, a cutting
// animation, 150 ms after the swing starts, once per swing), a raft of ours (a shared object we own, a name with "Raft" and not
// "Sail") that lies in the gust (up to 10 m in front of the avatar, 3 m + 20% of the distance wide, 4 m up / down) gets RAFT_GUST_V
// m/s more along the gust: the body's velocity through the game's own call. A raft the other player owns is pushed in their game.
// Only polling and guest calls, no function hooks: the same in Recompiled and Native mode.
#define CGUST_V 3.0f
#define CGUST_DELAY_NS 150000000ull
#define CFB_SET 512
#define CFB_WATCH 192
#define CFB_TTL_NS (3600ull * 1000000000ull)
#define CFB_WATCH_M 150.0f
#define CFB_DROP_M 220.0f
#define CFB_TOGETHER_M 120.0f  // (coop_objects.inc's obj_near_players)

static int cfb_c = -1, cgust_c = -1;
static bool cfb_on(void) { return cop_on("SAVAGEWIND_COOP_FARBREAK", &cfb_c) && objects_on() && brk_on(); }
static bool cgust_on(void) { return cop_on("SAVAGEWIND_COOP_RAFTGUST", &cgust_c) && objects_on(); }

static struct { uint32_t hash; uint64_t at_ns; bool mine; } cfb_set[CFB_SET];  // (mine: broken in our own game)
static int cfb_set_n, cfb_head;
static struct CfbW {
    uint64_t actor, unit, first_ns, seen_ns;
    uint32_t unit_id, hash;
    char name[40];
    float pos[3];
    bool quiet;  // (its vanishing is our own removal or another player's break: not ours to send)
} cfbw[CFB_WATCH];
static int cfbw_n;
static struct { uint32_t hash; float pos[3]; uint64_t at_ns; char name[40]; } cfb_pend[BRK_MASS];
static int cfb_pend_n, cfb_pend_over;
static uint64_t cfb_scan_ns;
static uint32_t cfb_gen, cfb_loads;
static Cpu *cfb_cur_c;
static uint64_t cfb_cur_now;
static float cfb_cur_me[3];
static int cfb_budget;

static bool cfb_has(uint32_t h) {
    uint64_t now = plat_now_ns();
    for (int i = 0; i < cfb_set_n; i++)
        if (cfb_set[i].hash == h) return now - cfb_set[i].at_ns < CFB_TTL_NS;
    return false;
}
static void cfb_add(uint32_t hash, const char *name, const char *why) {
    if (!hash) return;
    uint64_t now = plat_now_ns();
    for (int i = 0; i < cfb_set_n; i++)
        if (cfb_set[i].hash == hash) { cfb_set[i].at_ns = now; return; }
    bool mine = strstr(why, "here") != NULL;
    int k = cfb_set_n < CFB_SET ? cfb_set_n++ : (cfb_head++ % CFB_SET);
    cfb_set[k].hash = hash, cfb_set[k].at_ns = now, cfb_set[k].mine = mine;
    LOG("[coop] farbreak: %s %u remembered (%s; %d remembered)\n", name, hash, why, cfb_set_n);
}
// Ours is back (the game made it again, or it had only been unloaded): not removed, and not remembered any more
static bool cfb_mine_back(uint32_t h) {
    for (int i = 0; i < cfb_set_n; i++)
        if (cfb_set[i].hash == h && cfb_set[i].mine) return cfb_set[i].hash = 0, true;
    return false;
}
static void cfb_quiet(uint32_t hash) {
    for (int i = 0; i < cfbw_n; i++)
        if (cfbw[i].hash == hash) cfbw[i].quiet = true;
}
static bool cfb_alive(const struct CfbW *w) { return obj_actor_alive(w->actor, w->unit, w->unit_id) && in_window(w->actor + 0x1000); }
static int cfb_want(const char *n) { return obj_breakable(n) || brk_only_name(n) ? 0 : -1; }
static void cfb_found(uint64_t a, const char *name) {
    Cpu *c = cfb_cur_c;
    for (int i = 0; i < cfbw_n; i++)
        if (cfbw[i].actor == a) return;
    float p[3];
    if (cfb_budget <= 0 || cfbw_n == CFB_WATCH || !in_window(a + 0x1000) || enemy_dist(a, cfb_cur_me, p) > CFB_WATCH_M) return;
    cfb_budget--;
    struct CfbW *w = &cfbw[cfbw_n++];
    memset(w, 0, sizeof *w);
    w->actor = a, w->unit = LD64(a + PROC_UNIT), w->unit_id = LD32(a + PROC_ID), w->hash = actor_hash(c, a);
    w->first_ns = w->seen_ns = cfb_cur_now;
    snprintf(w->name, sizeof w->name, "%s", name);
    memcpy(w->pos, p, 12);
}
// A break near us, seen while apart: sent after the debounce (a load in between drops it)
static void cfb_vanished(const struct CfbW *w, uint64_t now) {
    if (!w->hash || cfb_has(w->hash)) return;
    if (cfb_pend_n == BRK_MASS) { cfb_pend_over++; return; }
    cfb_pend[cfb_pend_n].hash = w->hash, cfb_pend[cfb_pend_n].at_ns = now;
    memcpy(cfb_pend[cfb_pend_n].pos, w->pos, 12);
    snprintf(cfb_pend[cfb_pend_n].name, sizeof cfb_pend[cfb_pend_n].name, "%s", w->name);
    cfb_pend_n++;
    OBJ_LOG("[coop] farbreak: %s %u broke here, partner not near, at %.1f %.1f %.1f\n", w->name, w->hash, w->pos[0], w->pos[1], w->pos[2]);
}
static void cfb_pend_drop(const char *why) {
    if (cfb_pend_n || cfb_pend_over) OBJ_LOG("[coop] farbreak: %d vanished object(s) not sent (%s)\n", cfb_pend_n + cfb_pend_over, why);
    cfb_pend_n = cfb_pend_over = 0;
}
static void cfb_pend_flush(uint64_t now) {
    if (cfb_pend_over) { cfb_pend_drop("too many at once: a load or an unload"); return; }
    for (int i = 0; i < cfb_pend_n; i++) {
        if (now - cfb_pend[i].at_ns < BRK_WAIT_NS) continue;
        ObjectsEv e;
        memset(&e, 0, sizeof e);
        e.hash = cfb_pend[i].hash, e.kind = OBJECTS_EV_GONE, e.rot[3] = 1, e.pad = 1;  // (pad 1: an overworld hash)
        memcpy(e.pos, cfb_pend[i].pos, 12);
        bool ok = coop_net_send_event(OBJECTS_EV, &e, sizeof e);
        if (ok) cfb_add(e.hash, cfb_pend[i].name, "broke here");
        OBJ_LOG("[coop] farbreak: %s %u broken here: sent%s\n", cfb_pend[i].name, e.hash, ok ? "" : " - NOT queued");
        cfb_pend[i--] = cfb_pend[--cfb_pend_n];
    }
}
// Is a player within 120 m (overworld) in our area: then coop_objects.inc owns the breakables
static bool cfb_together(uint32_t here, const float me[3]) {
    int n = cop_others(here);
    for (int i = 0; i < n; i++)
        if (cop_dist3(me, cop_t.pos[i]) < CFB_TOGETHER_M) return true;
    return false;
}
// Remove a remembered thing silently: through the tracked entry of coop_objects.inc when it has one (its kill_ns keeps the
// removal from being sent back), else the actor itself. True: done / being done.
static bool cfb_remove(Cpu *c, uint64_t actor, uint32_t hash, uint64_t now) {
    if (drop_in_hands(actor)) return false;  // (what our Link holds stays)
    for (int i = 0; i < obj_n; i++) {
        struct Obj *o = &objs[i];
        if (o->hash != hash || !obj_alive(o)) continue;
        if (o->carried) return false;
        if (!o->kill_ns) o->kill_ns = now + BRK_KILL_NS, despawn_now(c, actor);
        return true;
    }
    for (int i = 0; i < brk_n; i++) {
        struct Brk *b = &brks[i];
        if (b->hash != hash || !brk_alive(b)) continue;
        if (!b->kill_ns) b->kill_ns = now + BRK_KILL_NS, despawn_now(c, actor);
        return true;
    }
    despawn_now(c, actor);
    return true;
}
static void cfb_frame(Cpu *c, uint64_t now, uint32_t here, const float me[3]) {
    bool together = cfb_together(here, me);
    for (int i = 0; i < cfbw_n; i++) {
        struct CfbW *w = &cfbw[i];
        if (!cfb_alive(w)) {
            bool fresh = now - w->seen_ns < 500000000ull && now - w->first_ns > 1000000000ull;
            if (!together && !w->quiet && w->hash && fresh && cop_dist3(w->pos, me) < BRK_NEAR_M) cfb_vanished(w, now);
            cfbw[i--] = cfbw[--cfbw_n];
            continue;
        }
        w->seen_ns = now;
        w->pos[0] = cop_f(w->actor + ACTOR_MTX + 12), w->pos[1] = cop_f(w->actor + ACTOR_MTX + 28), w->pos[2] = cop_f(w->actor + ACTOR_MTX + 44);
        if (!isfinite(w->pos[0]) || !isfinite(w->pos[1]) || !isfinite(w->pos[2]) || cop_dist3(w->pos, me) > CFB_DROP_M) {
            cfbw[i--] = cfbw[--cfbw_n];
            continue;
        }
        if (w->hash && now - w->first_ns > 500000000ull && cfb_has(w->hash)) {
            if (cfb_mine_back(w->hash)) {
                LOG("[coop] farbreak: %s %u, broken here, is back: left\n", w->name, w->hash);
                continue;
            }
            LOG("[coop] farbreak: %s %u was broken in the other game: removed here, silently (no drops)\n", w->name, w->hash);
            uint64_t a = w->actor;
            uint32_t h = w->hash;
            if (cfb_remove(c, a, h, now)) cfbw[i--] = cfbw[--cfbw_n];
        }
    }
    if (now >= cfb_scan_ns) {
        cfb_cur_c = c, cfb_cur_now = now, cfb_budget = 12;
        memcpy(cfb_cur_me, me, 12);
        cop_walk(c, cfb_want, cfb_found);
        cfb_scan_ns = now + (cfb_budget > 0 ? 2000000000ull : 200000000ull);
    }
    if (!together) cfb_pend_flush(now);
    else cfb_pend_drop("a player is near: coop_objects.inc has it");
}

// ---- raft gusts
static struct { uint8_t seq_seen, seq_done; bool any; uint64_t start_ns; } cgust[FIGURES];
static unsigned cgust_said;
static int cgust_raft(Cpu *c, const float from[3], const float f[2]) {
    static float v_add = -1;
    if (v_add < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_RAFTGUST_V");
        v_add = e && atof(e) > 0 && atof(e) <= 20 ? (float)atof(e) : CGUST_V;
    }
    int n = 0;
    for (int i = 0; i < obj_n; i++) {
        struct Obj *o = &objs[i];
        if (o->owner != 1 || !obj_alive(o) || o->kill_ns || !strstr(o->name, "Raft") || strstr(o->name, "Sail")) continue;
        const float *p = (const float *)(uintptr_t)(o->body + 0x1a0);
        float dx = p[0] - from[0], dz = p[2] - from[2], dy = p[1] - from[1];
        float along = dx * f[0] + dz * f[1], side = fabsf(-dx * f[1] + dz * f[0]);
        bool in = isfinite(along) && isfinite(side) && along > -1.5f && along < 10.0f && side < 3.0f + along * 0.2f && fabsf(dy) < 4.0f;
        if (cgust_said < 30) {
            cgust_said++;
            LOG("[coop] raft: another player's Korok Leaf gust; our %s %u is %.1f m in front, %.1f m to the side: %s\n", o->name, o->hash, along,
                side, in ? "pushed" : "not reached");
        }
        if (!in) continue;
        if (LD32(o->rb + RB_FLAGS) & RB_FIX_ANY) obj_rb_fix(c, o->rb, false);
        float v[3] = {o->vel[0] + f[0] * v_add, o->vel[1], o->vel[2] + f[1] * v_add};
        obj_rb_linvel(c, o->rb, v);
        o->moved_ns = plat_now_ns();
        n++;
    }
    return n;
}
static void cgust_frame(Cpu *c, uint64_t now, uint32_t here, uint64_t pinfo) {
    if (!cgust_on() || !obj_n) return;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || !fig[f].avatar || !owned_alive(&fig[f].o, pinfo)) { cgust[f].any = false; continue; }
        CoopState rs;
        double age = 99;
        coop_net_view(fig[f].pid);
        bool have = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        char name[32];
        snprintf(name, sizeof name, "%.31s", rs.gear[COOP_GEAR_WEAPON].name);
        bool attack = coop_anim_is_cut(rs.anim) || rs.anim == COOP_ANIM_CUT_JUMP_ST || rs.anim == COOP_ANIM_CUT_JUMP_LOOP ||
                      rs.anim == COOP_ANIM_CUT_JUMP_LAND || rs.anim == COOP_ANIM_CUT_FALL || rs.anim == COOP_ANIM_CUT_FALL_LAND;
        if (!have || age > 0.5 || rs.area != here || !attack || strcmp(name, "Weapon_Lsword_056")) continue;
        if (cgust[f].any && rs.anim_seq == cgust[f].seq_done) continue;
        if (!cgust[f].any || rs.anim_seq != cgust[f].seq_seen) {  // (a new swing: the gust leaves the Leaf a moment later)
            cgust[f].any = true, cgust[f].seq_seen = rs.anim_seq, cgust[f].start_ns = now;
            continue;
        }
        if (now - cgust[f].start_ns < CGUST_DELAY_NS) continue;
        cgust[f].seq_done = rs.anim_seq;  // (one gust per swing, whether it reaches a raft or not)
        float a = fig[f].yaw * 3.14159265f / 180, dir[2] = {sinf(a), cosf(a)};  // (yaw 0 = +z, write_mtx)
        if (!isfinite(dir[0]) || !isfinite(dir[1])) continue;
        int n = cgust_raft(c, fig[f].pos, dir);
        if (n) LOG("[coop] raft: player %d's Korok Leaf gust pushes %d raft(s)\n", fig[f].pid, n);
    }
}

// (share_frame's event loop, game thread) OBJECTS_EV: a far break is remembered even when we are far from the thing
static void gusts_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type != OBJECTS_EV || len != (int)sizeof(ObjectsEv) || !cfb_on()) return;
    ObjectsEv e;
    memcpy(&e, data, sizeof e);
    if (e.kind != OBJECTS_EV_GONE || e.pad != 1 || !e.hash) return;
    static uint64_t win_ns;  // (a peer cannot have all our breakables forgotten: 12 a second)
    static int win_n;
    uint64_t t = plat_now_ns();
    if (t - win_ns > 1000000000ull) win_ns = t, win_n = 0;
    if (++win_n > 12) return;
    bool ok = true;
    for (int k = 0; k < 3 && ok; k++) ok = isfinite(e.pos[k]) && fabsf(e.pos[k]) < 100000.0f;
    if (!ok) return;
    cfb_add(e.hash, "?", "broke in another game");  // (objects_ev validated the rest: a bad one is dropped there too)
    cfb_quiet(e.hash);
    (void)origin;
}

// (enemies_generation) A blood moon: what was broken may come back
static void cfb_blood_moon(void) { memset(cfb_set, 0, sizeof cfb_set), cfb_set_n = cfb_head = 0; }
// Every game frame (net_frame, after the figures)
static void gusts_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    bool fb = cfb_on(), gust = cgust_on();
    if (!fb && !gust) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    bool ok = cop_gate(now, &here);
    if (load_count != cfb_loads) {  // (a save load: what was broken in the old world means nothing in the new)
        cfb_loads = load_count;
        memset(cfb_set, 0, sizeof cfb_set), cfb_set_n = cfb_head = 0;
    }
    if (cop_g.gen != cfb_gen) {
        cfb_gen = cop_g.gen;
        cfbw_n = 0, cfb_pend_drop("another area or a load"), cfb_scan_ns = 0;
    }
    if (!ok || load_on || framepace_in_menu() || !enemies_ready()) return;
    if (gust) cgust_frame(c, now, here, pinfo);
    if (fb && coop_net_world_players(3.0) && !strcmp(cop_g.text, "MainField") && !share_paused()) cfb_frame(c, now, here, me);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void gusts_not_in_world(void) {
    cfbw_n = 0, cfb_pend_n = cfb_pend_over = 0, cfb_gen = 0, cfb_scan_ns = 0;
    memset(cgust, 0, sizeof cgust);
}
// (coop_reset: the game rebooted, its actors are gone)
static void gusts_reset(void) {
    gusts_not_in_world();
    memset(cfb_set, 0, sizeof cfb_set), cfb_set_n = cfb_head = 0, cfb_loads = 0;
}
