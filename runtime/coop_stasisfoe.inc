// Part of runtime/coop.c (included there after coop_stasisfx.inc, same translation unit): an ENEMY frozen by another player's
// Stasis+ is frozen in our game too. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c)
// 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/stasisfx.inc (stasisfoe_frame, and the foe_ticks part
// of stasisfx_publish).
//
// Sender (sfoe_publish, net_frame, right after stasisfx_publish): while our Stasis manager holds an enemy of coop_enemies.inc
// (one with a map HashId), CoopState.stasisfx carries the enemy's HashId, a serial that counts our holds and foe_ticks, the
// time the manager has left in the game's 30 Hz units (the wire field of protocol 85, already there; nothing is sent for an
// object: stasisfx_publish does that, and its receiver ignores an enemy's hash).
// Receiver (sfoe_frame, once a frame, not per figure: one manager, one lock): the copy of that enemy within STASISFX_RANGE of
// the caster is locked by OUR native manager, as coop_runes.inc already does for an object (message 0x3000003 through the
// manager's transceiver, the recharge put back afterwards: runes_stasis_fx). The game's own lock freezes the enemy, its
// animation and its physics, and shows the chains / glow. The manager's time left is set from the caster's every frame, so a
// release by the caster or the end of its time ends ours; ours also ends when the caster's packet is older than 0.5 s, the
// enemy or the area changes, a save loads, or after a hard limit (the time sent + 1 s, never more than SFOE_MAX_NS).
//
// Difference from the reference: it keeps the follower's skip-AI bit under the game's lock with wrappers around the AI job
// (a hook). Here a follower of coop_enemies.inc (its AI off, its jobs delegated through our host functions) is first given
// back to the game: follow_end() puts its job pointers back and clears the skip bit, and e->nowrap_ns keeps enemy_follow() from
// wrapping it again; once coop_enemies.inc's own "clear the bit" frames (e->unfreeze) are over, the native lock sets the bit
// itself and nothing in our code touches it. When the lock ends (or is dropped) nowrap_ns is cleared and the enemy follows the
// runner again. An enemy our own game runs (e->mine) is locked in place: the same path without the follower step.
//
// Not ported: the hits' damage piling up during the freeze (the brief says it is not needed: each game still counts the damage
// its own player dealt through coop_enemies.inc), the A-press helper and the dev message (the reference's own test aids),
// the aiming arrow on an enemy (the caster sends it for objects only; the game's own chains of the native lock show instead).
// More than two players: any peer's hold is followed, one lock at a time (one manager).
// Rules: nothing is sent or applied while a save loads (load_on) or before the world has been up for OBJ_SETTLE_NS; no new lock
// while an event runs or a menu is open (share_paused); a load or an area change drops the lock without a message (the scene
// is gone). Game code: 1.9.0 only, through coop_runes.inc's checked helpers (runes_code). No hooks: polling and guest calls.
// SAVAGEWIND_COOP_STASISFOE=0: off (both directions; SAVAGEWIND_COOP_STASIS=0 and _STASISFX=0 turn the lock off too).
// LARECOMP_COOP_STASISFOELOG=1: a log line per step (otherwise: start, confirmed, end).

#define SFOE_MAX_NS 10000000000ull     // a lock never lasts longer than this (Stasis+ on an enemy is about 5 s)
#define SFOE_ASK_NS 1200000000ull      // the manager has this long to take a lock before we give up on this hold
#define SFOE_RETRY_NS 250000000ull     // between tries while our own Stasis is in use
#define SFOE_TRIES 6
#define SFOE_FOLLOW_HOLD_NS 12000000000ull

static bool sfoe_on(void) {
    static int on = -1;
    return obj_sw("SAVAGEWIND_COOP_STASISFOE", &on) && runes_stasis_on();
}
static bool sfoe_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_STASISFOELOG") != NULL;
    return on;
}
#define SFOE_LOG(...) do { if (sfoe_log()) LOG(__VA_ARGS__); } while (0)

// ---- sender
static struct { uint64_t actor; uint16_t serial; } sfoe_tx;
static struct Enemy *sfoe_find(uint32_t hash) {
    if (!hash) return NULL;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].hash == hash && enemy_alive(&enemies[i]) && (int32_t)LD32(enemies[i].actor + ENEMY_LIFE) > 0)
            return &enemies[i];
    return NULL;
}
static void stasisfoe_publish(Cpu *c, CoopState *s) {
    if (!sfoe_on() || !(s->flags & COOP_FLAG_IN_WORLD) || !s->area || load_on || !share_in_world() || !enemies_ready() ||
        !enemy_count || !runes_code()) {
        sfoe_tx.actor = 0;
        return;
    }
    if (s->stasisfx.hash) return;  // (an object: stasisfx_publish's)
    uint64_t actor = runes_stasis_target(c);
    if (!actor) {
        sfoe_tx.actor = 0;
        return;
    }
    uint64_t mgr = runes_stasis_mgr();
    if (!mgr) return;
    float left = LDF32(mgr + STASIS_LEFT);
    if (!(left > 0 && left < 100000)) return;
    struct Enemy *e = NULL;
    for (int i = 0; i < enemy_count && !e; i++)
        if (enemies[i].actor == actor && enemies[i].hash && enemy_alive(&enemies[i]) &&
            (int32_t)LD32(actor + ENEMY_LIFE) > 0) e = &enemies[i];
    if (!e) return;
    if (actor != sfoe_tx.actor) {  // (a new hold)
        sfoe_tx.actor = actor;
        if (!++sfoe_tx.serial) ++sfoe_tx.serial;
        LOG("[coop] stasisfoe: our Stasis holds %s %u (%.0f ticks)\n", e->name, e->hash, left);
    }
    s->stasisfx.hash = e->hash;
    s->stasisfx.serial = sfoe_tx.serial;
    s->stasisfx.foe_ticks = (uint8_t)fminf(255.0f, ceilf(left));
}

// ---- receiver
static struct {
    int phase;  // 0 nothing, 1 the follower is being given back to the game, 2 the lock was asked, 3 the manager holds it
    uint32_t hash, area, loads, unit_id;
    uint16_t serial;
    uint64_t actor, since_ns, deadline_ns, retry_ns;
    int tries;
} sfoe;
static struct { uint32_t hash; uint16_t serial; } sfoe_failed;  // a hold we gave up on or that ended: not locked again

// The lock is over. send: the scene is still there, so the actor is told to release (the recharge put back, runes_stasis_fx);
// else it is only forgotten (the manager already let go, or the scene is gone).
static void sfoe_end(Cpu *c, bool send, const char *why) {
    struct Enemy *e = sfoe.hash ? sfoe_find(sfoe.hash) : NULL;
    if (e && e->actor == sfoe.actor) e->nowrap_ns = 0;  // (a follower follows the runner again)
    if (sfoe.phase >= 2 && runes_stasis_shown == sfoe.actor) {
        if (send) {
            runes_stasis_fx(c, sfoe.actor, false);
        } else {
            runes_stasis_shown = 0;
            if (runes_cd.armed) runes_cd.armed = false, runes_cd.watch = true, runes_cd.until_ns = plat_now_ns() + 3000000000ull;
        }
    }
    LOG("[coop] stasisfoe: lock on enemy %u over (%s)\n", sfoe.hash, why);
    memset(&sfoe, 0, sizeof sfoe);
}

static void sfoe_frame(Cpu *c) {
    if (!sfoe_on()) {
        if (sfoe.phase) sfoe_end(c, false, "switched off");
        return;
    }
    uint64_t now = plat_now_ns();
    bool world = !load_on && share_in_world() && enemies_ready() && enemy_area && enemy_area == local_area();
    if (sfoe.phase) {
        struct Enemy *e = sfoe_find(sfoe.hash);
        if (!world || !e || e->actor != sfoe.actor || e->unit_id != sfoe.unit_id || load_count != sfoe.loads ||
            enemy_area != sfoe.area) {
            sfoe_end(c, false, "enemy or world gone");
            return;
        }
    } else if (!world || !runes_ready(now)) {
        return;
    }
    // the hold that a peer reports (one of them: the one we follow, else the first that qualifies)
    CoopState rs, best;
    double age = 99, best_age = 99;
    struct Enemy *cand = NULL;
    uint32_t peers = coop_net_world_players(0.5);
    for (int p = 0; p < COOP_MAX_PLAYERS && world; p++) {
        if (!(peers & (1u << p))) continue;
        coop_net_view(p);
        bool ok = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        const CoopStasisFx *sx = &rs.stasisfx;
        if (!ok || age >= 0.5 || rs.area != enemy_area || !sx->hash || !sx->serial || !sx->foe_ticks ||
            !isfinite(rs.pos[0] + rs.pos[1] + rs.pos[2])) continue;
        if (sfoe.phase ? (sx->hash != sfoe.hash || sx->serial != sfoe.serial) :
                         (sx->hash == sfoe_failed.hash && sx->serial == sfoe_failed.serial)) continue;
        struct Enemy *e = sfoe_find(sx->hash);
        float pos[3];
        if (!e || !(enemy_dist(e->actor, rs.pos, pos) <= STASISFX_RANGE)) continue;
        cand = e, best = rs, best_age = age;
        break;
    }
    if (!cand) {
        if (sfoe.phase) sfoe_end(c, true, "the caster let go");
        return;
    }
    const CoopStasisFx *sx = &best.stasisfx;
    if (!sfoe.phase) {
        if (framepace_in_event() || share_paused() || now < sfoe.retry_ns) return;
        if (cand->actor == runes_stasis_target(c)) return;  // (our own hold of the same enemy)
        sfoe.phase = 1, sfoe.hash = cand->hash, sfoe.serial = sx->serial, sfoe.actor = cand->actor;
        sfoe.unit_id = cand->unit_id, sfoe.area = enemy_area, sfoe.loads = load_count;
        sfoe.since_ns = now, sfoe.tries = 0, sfoe.retry_ns = 0;
        float limit = fminf((float)sx->foe_ticks / 30.0f + 1.0f, SFOE_MAX_NS * 1e-9f);
        sfoe.deadline_ns = now + (uint64_t)(limit * 1e9f);
        bool was = cand->following;
        if (was) {
            follow_end(cand);
            cand->following = false, cand->playing[0] = 0;
        }
        cand->nowrap_ns = now + SFOE_FOLLOW_HOLD_NS;
        LOG("[coop] stasisfoe: another player froze %s %u (%u ticks): %s\n", cand->name, cand->hash, sx->foe_ticks,
            was ? "follower given back to the game for the lock" : cand->mine ? "locking ours" : "locking the copy");
    }
    if (now > sfoe.deadline_ns || now - sfoe.since_ns > SFOE_MAX_NS) {
        sfoe_failed.hash = sfoe.hash, sfoe_failed.serial = sfoe.serial;
        sfoe_end(c, true, "time limit");
        return;
    }
    uint64_t mgr = runes_stasis_mgr();
    if (!mgr) {
        sfoe_failed.hash = sfoe.hash, sfoe_failed.serial = sfoe.serial;
        sfoe_end(c, false, "no manager");
        return;
    }
    if (sfoe.phase == 1) {
        // (the three frames in which coop_enemies.inc clears a skip bit that a late job wrapper set: not under the lock)
        if (cand->following || cand->unfreeze || now < sfoe.retry_ns) return;
        runes_stasis_fx(c, cand->actor, true);
        if (runes_stasis_shown == cand->actor) {
            sfoe.phase = 2, sfoe.since_ns = now;
            SFOE_LOG("[coop] stasisfoe: lock asked for %s %u\n", cand->name, cand->hash);
        } else if (++sfoe.tries >= SFOE_TRIES) {  // (our own Stasis is in use, or no manager id)
            sfoe_failed.hash = sfoe.hash, sfoe_failed.serial = sfoe.serial;
            sfoe_end(c, false, "the manager would not lock it");
        } else {
            sfoe.retry_ns = now + SFOE_RETRY_NS;
        }
        return;
    }
    uint64_t held = runes_stasis_mgr_target(c);
    if (held != cand->actor) {
        if (sfoe.phase == 3) {  // (our manager let go by itself: its time ran out; not locked again for this hold)
            sfoe_failed.hash = sfoe.hash, sfoe_failed.serial = sfoe.serial;
            sfoe_end(c, false, "the manager's time ran out");
        } else if (now - sfoe.since_ns > SFOE_ASK_NS) {
            sfoe_failed.hash = sfoe.hash, sfoe_failed.serial = sfoe.serial;
            sfoe_end(c, true, "the lock was not taken");
        }
        return;
    }
    if (sfoe.phase == 2) {
        sfoe.phase = 3;
        LOG("[coop] stasisfoe: our manager holds %s %u (%s), %u ticks left on the caster\n", cand->name, cand->hash,
            cand->mine ? "AI here" : "copy", sx->foe_ticks);
    }
    // the caster's time left, as the reference does: our manager counts from the same number
    float left = fmaxf(1.0f, (float)sx->foe_ticks - (float)best_age * 30.0f);
    if (left > 0 && left <= 300.0f) memcpy((void *)(uintptr_t)(mgr + STASIS_LEFT), &left, sizeof left);
}

static void stasisfoe_not_in_world(void) {  // (no world: the scene and its actors are gone)
    if (sfoe.phase && runes_stasis_shown == sfoe.actor) runes_stasis_shown = 0, runes_cd.armed = false;
    memset(&sfoe, 0, sizeof sfoe);
    memset(&sfoe_tx, 0, sizeof sfoe_tx);
    memset(&sfoe_failed, 0, sizeof sfoe_failed);
}
static void stasisfoe_reset(void) {  // (guest memory is gone)
    memset(&sfoe, 0, sizeof sfoe);
    memset(&sfoe_tx, 0, sizeof sfoe_tx);
    memset(&sfoe_failed, 0, sizeof sfoe_failed);
}
