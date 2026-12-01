// Part of runtime/coop.c (included there after coop_enemies.inc, same translation unit): the other players as targets of the
// enemies this side runs. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx
// and the Savage Wind Recomp contributors): runtime/coop/enemies.inc (enemy_target_frame, threat_pick, SWITCHHOLD, OCTO_AIM).
// The AI of an enemy only knew its own game's Link: with both players near a Bokoblin run by the host, it stood with its back
// to the guest's Link and swung at the host's (seen by the user on two phones, 2026-12-01). Now the side that runs it points it
// at the figure of the player it picks; the copies on the other phones play the same, so there it faces that phone's Link, and
// coop_pvp.inc (FOE_MELEE), coop_arrows.inc and coop_shots.inc hit that Link. Differs: the candidates are our figures (up to 3).
// OFF unless SAVAGEWIND_COOP_ENEMY_TARGET=1: here the AI puts its own Link back as its target every frame and never turned to
// the figure; coop_enemies.inc hands the enemy to the phone of the player it should fight instead (enemy_owner).
static bool asleep_as(const char *as) { return !strcmp(as, "Hide") || strstr(as, "Sleep"); }
static bool tgt_env(const char *name, int *cache) {
    if (*cache < 0) *cache = !(getenv(name) && !strcmp(getenv(name), "0"));
    return *cache;
}
static int target_calm_c = -1;
static bool obj_fig_alive(int f) {  // (the figure's actor is still the one we made)
    uint64_t pinfo = 0;
    float p[3];
    pinfo = player_pos(p);
    return pinfo && owned_alive(&fig[f].o, pinfo);
}
#define TGT_RESET_NS 0ull  // every frame: the AI puts its own Link back at once (two phones, 2026-12-01: no turning to and fro seen)
#define A_ENEMY_SET_TARGET 0x7000aa6a00ull
#define A_ENEMY_TARGET_PLAYER 0x7000bcc230ull
#define ENEMY_TARGET_LINK 0xc50
#define TGT_RANGE 30.0f              // the partner must be this close to the enemy
#define TGT_MARGIN 2.5f              // ... and this much nearer than our player (no recent hits)
#define TGT_HOLD_NS 1500000000ull    // at most one change of target per 1.5 s
#define OCTO_MIN 20.0f               // (Octoroks: their AI shoots at 20..35 m)
#define OCTO_MAX 35.0f
#define OCTO_WAKE_NS 3000000000ull
#define OCTO_REST_NS 4000000000ull   // after an attack at the avatar, no wake for this long: its AI attacks at once
                                     // when it notices someone (IsFirstAttackIntervalZero; run 15: 39 shots in 42 s)
#define TGT_HIT_NS 4000000000ull     // a hit counts this long for the choice
static bool target_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("SAVAGEWIND_COOP_ENEMY_TARGET") && !strcmp(getenv("SAVAGEWIND_COOP_ENEMY_TARGET"), "1");
    return on;
}
// ---- threat score (2026-11-15: combat was too easy when an enemy could only pay attention to 1 player). The
// side running an enemy picks its target between both players like a small aggro table: each player
// scores minus their distance (m), plus THREAT_HIT if they hit it in the last TGT_HIT_NS (+THREAT_LAST for the latest
// hitter), plus THREAT_STICK for the current target (no ping-pong), minus THREAT_SPREAD per other fighting enemy near it
// (that we run) already on that player, so a group splits between both players instead of all chasing one, plus a
// random lean of up to +-THREAT_JITTER m toward the partner, rolled again every 4-7 s. Highest score wins; one change
// per TGT_HOLD_NS at most. SAVAGEWIND_COOP_THREAT=0: the 2026-11-14 rule (last hitter, else clearly nearer).
#define THREAT_HIT 8.0f
#define THREAT_LAST 2.0f
#define THREAT_STICK 3.0f
#define THREAT_SPREAD 3.0f
#define THREAT_JITTER 2.0f
#define THREAT_NEAR 20.0f
#define THREAT_CLOSE 6.0f              // nearer than this, distance does not matter
#define THREAT_BORED_NS 6000000000ull  // on one target this long, it starts to lose interest
#define THREAT_AS_NS 250000000ull  // how often the enemy's AS is read for "is it fighting"
static int threat_c = -1;
static bool threat_on(void) { return tgt_env("SAVAGEWIND_COOP_THREAT", &threat_c); }
static float threat_rand(void) {  // 0..1
    static uint32_t s = 0;
    if (!s) s = (uint32_t)plat_now_ns() | 1;
    s ^= s << 13, s ^= s >> 17, s ^= s << 5;
    return (s >> 8) / 16777216.0f;
}
// (n4) Is this one of the remote avatars drawn here (rav: multi.inc)?
#define TGT_AV_STICK 3.0f  // (n4) the avatar it is steered at counts this much nearer than another remote avatar
// The figures an enemy can go for (rebuilt once a frame)
static struct { int pid; uint64_t actor; bool fresh; CoopState rs; } rav[FIGURES];
static int rav_n;
static uint64_t rav_frame;
static void rav_build(void) {
    if (rav_frame == net_frames) return;
    rav_frame = net_frames, rav_n = 0;
    uint32_t worlds = coop_net_world_players(1.0);
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || !fig[f].avatar || !fig[f].o.actor || !obj_fig_alive(f) || !(worlds >> fig[f].pid & 1)) continue;
        double age = 99;
        coop_net_view(fig[f].pid);
        bool ok = coop_net_get_remote(&rav[rav_n].rs, &age);
        coop_net_view(-1);
        if (!ok) continue;
        rav[rav_n].pid = fig[f].pid, rav[rav_n].actor = fig[f].o.actor, rav[rav_n].fresh = age < 1.0;
        rav_n++;
    }
}
static bool rav_has(uint64_t a) {
    for (int t = 0; a && t < rav_n; t++)
        if (rav[t].actor == a) return true;
    return false;
}
static bool threat_pick(Enemy *e, float dm, float dp, bool our_hit, bool their_hit, uint64_t now) {
    if (now >= e->tgt_bias_until) {
        e->tgt_bias = (threat_rand() * 2 - 1) * THREAT_JITTER;
        e->tgt_bias_until = now + 4000000000ull + (uint64_t)(threat_rand() * 3e9);
    }
    // (test_combat 2026-11-15, first build: both players at 3-4 m, the Bokoblin only ever fought the one it started
    // on - it walks up to its target, so that one is always nearer, and the stick bonus held it. Now distance counts
    // only beyond THREAT_CLOSE, and after THREAT_BORED_NS on one target the stick bonus turns into a malus.)
    float sm = -(dm > THREAT_CLOSE ? dm : THREAT_CLOSE), sp = -(dp > THREAT_CLOSE ? dp : THREAT_CLOSE) + e->tgt_bias;
    if (our_hit) sm += THREAT_HIT;
    if (their_hit) sp += THREAT_HIT;
    if (our_hit && their_hit) {
        if (e->peer_hit_ns > e->hurt_ns) sp += THREAT_LAST;
        else sm += THREAT_LAST;
    }
    // (stick: +THREAT_STICK for THREAT_BORED_NS on one target, then down to -THREAT_STICK over the same time again)
    if (!e->tgt_ns) e->tgt_ns = now;
    float held = (float)((double)(now - e->tgt_ns) / THREAT_BORED_NS), stick = THREAT_STICK;
    if (held > 1) stick = held >= 2 ? -THREAT_STICK : THREAT_STICK * (1 - 2 * (held - 1));
    if (e->tgt_partner) sp += stick;
    else sm += stick;
    const float *em = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
    float epos[3] = {em[3], em[7], em[11]}, q[3];
    int np = 0, nm = 0;
    for (int i = 0; i < enemy_count; i++) {
        Enemy *o = &enemies[i];
        if (o == e || !o->actor || !o->mine || o->following || o->last <= 0 || !o->tgt_battle_ns ||
            now - o->tgt_battle_ns > FIGHT_NS || enemy_dist(o->actor, epos, q) > THREAT_NEAR)
            continue;
        if (o->tgt_partner) np++;
        else nm++;
    }
    sp -= THREAT_SPREAD * np;
    sm -= THREAT_SPREAD * nm;
    e->tgt_score = sp - sm;
    return sp > sm;
}
// The actor an enemy targets now (0: none / not resolvable).
static uint64_t enemy_target_actor(uint64_t enemy) {
    uint64_t unit = LD64(enemy + ENEMY_TARGET_LINK);
    uint32_t id = LD32(enemy + ENEMY_TARGET_LINK + 8);
    if (!in_window(unit) || id == 0xffffffffu || LD32(unit + UNIT_ID) != id) return 0;
    uint64_t a = LD64(unit + UNIT_ACTOR);
    return in_window(a) ? a : 0;
}
static uint64_t tgt_link_mem;  // a link {unit, id, acquired 0} built from the actor's handle (as PROC_UNIT / PROC_ID)
static void tgt_reset(void) { tgt_link_mem = 0; }
static void enemy_set_target(Cpu *c, uint64_t enemy, uint64_t target_actor) {
    if (target_actor) {
        if (!tgt_link_mem) tgt_link_mem = (uint64_t)(uintptr_t)hle_alloc(0x20);
        uint64_t unit = LD64(target_actor + PROC_UNIT);
        if (!tgt_link_mem || !in_window(unit)) return;
        // (the game passes actor+0x68 itself, 0x7000bd4dd0; our own copy only relies on the handle fields the
        // avatar code already validates: unit at actor+0x68, id at actor+0x60 = unit+0x40)
        memset((void *)(uintptr_t)tgt_link_mem, 0, 0x20);
        ST64(tgt_link_mem, unit);
        ST32(tgt_link_mem + 8, LD32(target_actor + PROC_ID));
    }
    Cpu saved = *c;
    c->x[0] = enemy;
    if (target_actor) {
        c->x[1] = tgt_link_mem; c->x[2] = 0; c->x[3] = 0;
        guest_call(c, G(A_ENEMY_SET_TARGET));
    } else {
        guest_call(c, G(A_ENEMY_TARGET_PLAYER));
    }
    *c = saved;
}
// ---- (2026-11-18, SWITCHHOLD) Reported: enemies aim at one player while looking at the other when they switch target.
// a two-game test run 1 (LOOKDIAG): the look-at of the side running the enemy always follows its target at once
// (owner samples: look = target), but an attack's direction is fixed when it starts: a change of target in the middle
// of JumpAttack / Cry / GrabAndShoot left the body (and weapon) on the old player for the rest of the action while the
// head turned to the new one, on the owner and so on the follower (which copies both). In the plain game the target
// never changes mid-action. So a change of target waits while the enemy plays a committed action (an attack, a shot, a
// throw, a roar, a hit reaction, a jump or rush), at most SWITCH_HOLD_MAX_NS, and happens at the next free moment.
// SAVAGEWIND_COOP_SWITCHHOLD=0: off (switch at once, as before).
#define SWITCH_HOLD_MAX_NS 4000000000ull
static int switchhold_c = -1;
static bool switchhold_on(void) { return tgt_env("SAVAGEWIND_COOP_SWITCHHOLD", &switchhold_c); }
static bool committed_as(const char *as) {
    static const char *const sub[] = {"Attack", "Shoot", "Throw", "Arrow", "Bow", "Cry", "Rush", "Jump", "Dash",
                                      "Grab", "Damage", "Swing", "Spin", "Tackle", "Fire", "Breath"};
    for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++)
        if (strstr(as, sub[i])) return true;
    return false;
}
// true: the change of target waits (called when the target rule wants a change now)
static bool switch_hold(Cpu *c, Enemy *e, uint64_t now) {
    if (!switchhold_on()) return false;
    char cur[64];
    enemy_as_name(c, e->actor, cur, sizeof cur);
    if (!committed_as(cur)) {
        if (e->tgt_wait_ns) LOG("[coop] enemy %s %u: target change after its action (waited %.1f s, AS now %s)\n",
                                e->name, e->hash, (now - e->tgt_wait_ns) / 1e9, cur[0] ? cur : "-");
        e->tgt_wait_ns = 0;
        return false;
    }
    if (!e->tgt_wait_ns) {
        e->tgt_wait_ns = now;
        LOG("[coop] enemy %s %u: target change waits for its action to end (AS %s)\n", e->name, e->hash, cur);
    }
    if (now - e->tgt_wait_ns < SWITCH_HOLD_MAX_NS) return true;
    LOG("[coop] enemy %s %u: target change after waiting %.1f s (AS still %s)\n", e->name, e->hash,
        (now - e->tgt_wait_ns) / 1e9, cur);
    e->tgt_wait_ns = 0;
    return false;
}
// Every frame for an awake enemy this side runs (not following).
static void enemy_target_frame(Cpu *c, Enemy *e, uint64_t now) {
    if (!target_on()) return;
    rav_build();
    if (now - e->tgt_as_ns > THREAT_AS_NS) {  // (threat: which enemies we run are fighting, for the group spread)
        char as[64];
        enemy_as_name(c, e->actor, as, sizeof as);
        if (battle_as(as)) e->tgt_battle_ns = now;
        e->tgt_as_ns = now;
    }
    // (n4, 2026-11-17) The other player is the remote avatar nearest to it: the partner's, or with MULTITARGET an extra
    // player's (rav: multi.inc; the one it targets now counts TGT_AV_STICK m nearer, no ping-pong between two).
    int cand = -1;
    float dp = 1e9f, best_rank = 1e9f;
    for (int t = 0; t < rav_n; t++) {
        if (!rav[t].fresh || !(rav[t].rs.flags & COOP_FLAG_IN_WORLD) || rav[t].rs.area != enemy_area || rav[t].rs.anim == COOP_ANIM_DIE) continue;
        float q[3], d = enemy_dist(e->actor, rav[t].rs.pos, q), rank = d - (rav[t].actor == e->tgt_av ? TGT_AV_STICK : 0);
        if (!isfinite(d)) continue;
        if (cand < 0 || rank < best_rank) cand = t, dp = d, best_rank = rank;
    }
    bool av = cand >= 0;
    uint64_t cav = av ? rav[cand].actor : 0;
    bool want = false;
    if (av) {
        float p[3];
        float dm = enemy_dist(e->actor, enemy_cur_me, p);
        bool their_hit = e->peer_hit_ns && now - e->peer_hit_ns < TGT_HIT_NS;
        bool our_hit = e->hurt_ns && now - e->hurt_ns < TGT_HIT_NS;
        if (dp < TGT_RANGE) {
            if (!threat_on()) {  // (the 2026-11-14 rule: last hitter, else clearly nearer)
                if (their_hit && (!our_hit || e->peer_hit_ns > e->hurt_ns)) want = true;
                else if (!our_hit && !their_hit) want = e->tgt_partner ? dp < dm + TGT_MARGIN : dp + TGT_MARGIN < dm;
            } else {
                want = threat_pick(e, dm, dp, our_hit, their_hit, now);
            }
        }
    }
    bool old_ok = false;  // (n4) the avatar it is steered at is still here
    for (int t = 0; t < rav_n; t++) old_ok |= e->tgt_av && rav[t].actor == e->tgt_av;
    bool switch_av = want && e->tgt_partner && cav != e->tgt_av;  // (n4: from one remote avatar to another)
    if (want != e->tgt_partner || (switch_av && old_ok)) {
        if (now - e->tgt_ns < TGT_HOLD_NS) return;
        if (strncmp(e->name, "Enemy_Octarock", 14) && switch_hold(c, e, now)) return;  // (Octoroks: their own aim rule)
        e->tgt_partner = want;
        e->tgt_ns = now;
        LOG("[coop] enemy %s %u target: %s %d (score %.1f)\n", e->name, e->hash, want ? "the figure of player" : "our player",
            want ? rav[cand].pid : coop_net_my_id(), e->tgt_score);
    } else if (e->tgt_wait_ns) {
        e->tgt_wait_ns = 0;  // (SWITCHHOLD: the rule changed its mind while it waited)
    }
    if (e->tgt_partner && want) e->tgt_av = cav;
    uint64_t tav = e->tgt_partner && e->tgt_av ? e->tgt_av : cav;  // (n4) the avatar it goes for
    // (2026-11-15, test_shots runs 9-10) A hiding Octorok whose target is the avatar never attacks: it looks around
    // (Search) and hides again, also when the avatar stands in its 20-35 m range - and then it ignores our Link too.
    // With our Link as its target it notices it and shoots. So an Octorok keeps our Link as target and gets the avatar
    // only while it plays an attack AS (HideAttackStart / HideAttack): its shot aims at the target of that moment
    // (run 12: the rock flew at the avatar). It also never notices the avatar, and after an attack at it hides for
    // good, so while the avatar is its target and stands where it would shoot (OCTO_MIN..OCTO_MAX m, its AI's
    // AttackDistMin / FarDist) it is given our Link as target every OCTO_WAKE_NS ("it noticed someone").
    // SAVAGEWIND_COOP_OCTO_AIM=0: Octoroks are steered like every enemy (and stay hidden); =2 (dev): the avatar is
    // always the wanted target.
    static int octo_aim = -1;
    if (octo_aim < 0) octo_aim = getenv("SAVAGEWIND_COOP_OCTO_AIM") ? atoi(getenv("SAVAGEWIND_COOP_OCTO_AIM")) : 1;
    if (octo_aim && !strncmp(e->name, "Enemy_Octarock", 14)) {
        uint64_t t = enemy_target_actor(e->actor);
        char cur[64];
        enemy_as_name(c, e->actor, cur, sizeof cur);
        bool wantp = av && (e->tgt_partner || octo_aim == 2);
        if (wantp) {
            const float *em = (const float *)(uintptr_t)(e->actor + ACTOR_MTX);
            const float *am = (const float *)(uintptr_t)(tav + ACTOR_MTX);
            float d = sqrtf((am[3] - em[3]) * (am[3] - em[3]) + (am[11] - em[11]) * (am[11] - em[11]));
            wantp = d >= OCTO_MIN && d <= OCTO_MAX;
        }
        bool atk = wantp && strstr(cur, "Attack") && !strstr(cur, "AttackEnd");
        if (atk && t != tav) {
            enemy_set_target(c, e->actor, tav);
            e->octo_atk_ns = now;
            LOG("[coop] enemy %s %u: attack (AS %s) aimed at the avatar\n", e->name, e->hash, cur);
        } else if (!atk && av && rav_has(t) && (!wantp || now - e->octo_atk_ns > OCTO_REST_NS)) {
            enemy_set_target(c, e->actor, 0);
        } else if (wantp && !atk && t != tav && now - e->octo_wake_ns > OCTO_WAKE_NS &&
                   now - e->octo_atk_ns > OCTO_REST_NS) {
            e->octo_wake_ns = now;
            enemy_set_target(c, e->actor, 0);
        }
        return;
    }
    if (!e->tgt_partner) {
        // (also after a take-over: the AI may still hold the avatar we gave it before the enemy changed hands)
        if (av && rav_has(enemy_target_actor(e->actor))) {
            char ca[64];  // (SWITCHHOLD: not in the middle of an action, as for a change of target above)
            if (switchhold_on() && (enemy_as_name(c, e->actor, ca, sizeof ca), committed_as(ca)) &&
                now - e->tgt_ns < SWITCH_HOLD_MAX_NS)
                return;
            enemy_set_target(c, e->actor, 0);
        }
        return;
    }
    if (enemy_target_actor(e->actor) == tav) return;
    char cur[64];
    enemy_as_name(c, e->actor, cur, sizeof cur);
    if (asleep_as(cur)) return;  // (asleep: leave it; it targets whoever wakes it)
    // (softlock, 2026-11-14: TARGET_CALM. The play-test logs showed aims in AS Wait/EatMeat/"" and fast Turn <->
    // BattleWait while steered: written every frame, our target fought the AI's own choice. Now only a fighting enemy
    // is steered, and the target is written again at most every 0.5 s; how often the AI put its own back is logged.)
    if (tgt_env("SAVAGEWIND_COOP_TARGET_CALM", &target_calm_c)) {
        if (!battle_as(cur)) return;
        static int reset_ms = -1;  // LARECOMP_COOP_TGT_RESET=<ms> (tests)
        if (reset_ms < 0) reset_ms = getenv("LARECOMP_COOP_TGT_RESET") ? atoi(getenv("LARECOMP_COOP_TGT_RESET")) : (int)(TGT_RESET_NS / 1000000);
        if (now - e->tgt_set_ns < (uint64_t)reset_ms * 1000000ull) return;
        if (e->tgt_set_ns && now - e->tgt_set_ns < 3000000000ull) e->tgt_overrides++;  // (the AI replaced ours)
    }
    // (SWITCHHOLD) the AI put its own target back and started an action at it: not turned in the middle of it
    if (switchhold_on() && committed_as(cur) && e->tgt_set_ns && now - e->tgt_set_ns < SWITCH_HOLD_MAX_NS) return;
    uint64_t before = enemy_target_actor(e->actor);
    enemy_set_target(c, e->actor, tav);
    e->tgt_set_ns = now;
    uint64_t after = enemy_target_actor(e->actor);
    static int rblog = -1;
    if (rblog < 0) rblog = getenv("LARECOMP_COOP_ENEMYPOS") != NULL;
    if (rblog && now - e->tgt_log_ns > 2000000000ull) {
        uint64_t u = LD64(e->actor + ENEMY_TARGET_LINK);
        LOG("[coop] tgtset %u: before %llx after %llx want %llx, link unit %llx id %x (avatar unit %llx id %x, unit id %x) +c48 %llx\n", e->hash,
            (unsigned long long)before, (unsigned long long)after, (unsigned long long)tav, (unsigned long long)u, LD32(e->actor + ENEMY_TARGET_LINK + 8),
            (unsigned long long)LD64(tav + PROC_UNIT), LD32(tav + PROC_ID), in_window(LD64(tav + PROC_UNIT)) ? LD32(LD64(tav + PROC_UNIT) + UNIT_ID) : 0,
            (unsigned long long)LD64(e->actor + 0xc48));
    }
    if (now - e->tgt_log_ns > 2000000000ull) {
        e->tgt_log_ns = now;
        LOG("[coop] enemy %s %u now aims at the avatar (AS %s; the AI replaced it %u time(s) since the last line)\n",
            e->name, e->hash, cur, e->tgt_overrides);
        e->tgt_overrides = 0;
    }
}
