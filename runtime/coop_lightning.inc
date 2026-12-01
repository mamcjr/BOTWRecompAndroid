// Part of runtime/coop.c (included there, same translation unit): lightning, and the host's weather kept over its death.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/weather.inc (the lightning_* functions and weather_hold_frame). The rest of weather.inc
// (the host's weather for everyone, its blood moon) is coop_world.inc.
//
// LIGHTNING (COOP_EV_LIGHTNING 30, protocol 93, host to guests only). In a thunderstorm the game strikes the ground near
// the player: a native request makes two "elements" (A_LIGHTNING_SHOCK_REQUEST / A_LIGHTNING_FIRE_REQUEST) whose callbacks
// create the actor "LightningShockwave" (the damaging shock, found in 1.9.0's rodata at 0x1619019) and the ignition. Each
// game has its own storm, so a guest saw strikes of its own where the host's were never. Here:
//  - the host tells the guests which strike it had (a position, the time, the area) when it is within 140 m of that guest,
//  - the guest strikes the same spot natively (the game's own request calls, "replay"): both games run their own collision
//    with their own Link, there is no damage event on the wire.
// DIFFERENCE FROM THE REFERENCE (no function hook): the reference hooked the two creation callbacks, which told the host
// exactly when and where a strike was made and let a guest suppress its own native strikes. Here the host finds the strike
// by POLLING: it scans the live actors every frame, only in the overworld in a thunderstorm (weather types 6 and 7),
// for "LightningShockwave*" actors it has not told about (the first sight of each is logged: an actor that lived shorter than
// 250 ms the strike is missed, and the log shows no "host strike" line). A guest cannot hold back its own native strikes;
// SAVAGEWIND_COOP_LIGHTNING_FOLLOW=1 (OFF by default) deletes, by the same polling, the "LightningShockwave" actors of its
// own storm that are not one of the replays (the game's own removal: up to 250 ms of the actor's life remain), so a guest
// sees the host's storm only.
//
// THE HOST'S WEATHER KEPT OVER ITS DEATH (weather_hold_frame). The game over (Demo006_*) reloads the last save and the weather
// forecast is rolled again, so the guests (who follow the host's weather) saw the weather jump. Now the host, back in the
// overworld after that reload, keeps the weather it had before dying (what the guests still show) with the same override the
// guests use, until the forecast's four-hour slot changes, at most six minutes, or until it leaves the overworld. The reload
// also turns the clock back to the save's time: the host's clock is set back to the time of the death in the frame it is back
// (TM_NEW_TIME, as coop_world.inc's time_frame). SAVAGEWIND_COOP_WEATHERHOLD=0 turns it off (weather and clock),
// SAVAGEWIND_COOP_TIMEHOLD=0 the clock only. SAVAGEWIND_COOP_LIGHTNING=0 turns the lightning off.
//
// Only polling and guest calls (no function hook). Not ported: `coop lightning` (the dev command; a reference's debugging tool).
//
// Integration (see the report): lightning_frame(c) and weather_hold_frame(c) once per frame in net_frame (after
// time_frame / weather_frame), lightning_event(c, type, data, len) from share_event's loop, weather_hold_not_in_world() in
// rt_coop_frame's not-in-world list, weather_hold_blocks() in weather_publish, lightning_reset().
#define LIGHTNING_A_SHOCK_REQUEST 0x700142ca08ull  // (pos xy, pos z + 1, 1): sub sp, sp, #0x160
#define LIGHTNING_A_FIRE_REQUEST 0x700142cf04ull   // (args *): adrp x8
#define LIGHTNING_RADIUS 140.0f
#define LIGHTNING_SCAN_NS 20000000ull   // (every frame: four a second saw no strike at all, two phones, 2026-12-01)
#define LIGHTNING_REPLAYS 8
static bool lightning_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_LIGHTNING", &on); }
static bool lightning_follow_on(void) {  // (OFF by default: =1)
    static int on = -1;
    if (on < 0) on = getenv("SAVAGEWIND_COOP_LIGHTNING_FOLLOW") && !strcmp(getenv("SAVAGEWIND_COOP_LIGHTNING_FOLLOW"), "1");
    return on;
}
static bool lightning_code_ok(void) {  // (first instructions as 1.9.0 has them)
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(LIGHTNING_A_SHOCK_REQUEST)) == 0xd10583ffu && LD32(G(LIGHTNING_A_FIRE_REQUEST)) == 0xd00049c8u;
        if (!ok) LOG("[coop] lightning: 1.9.0's code differs at the strike requests: lightning sharing off\n");
    }
    return ok > 0;
}
static uint64_t lightning_args;       // guest scratch: the request's arguments (reset on reboot)
static uint64_t lightning_scan_ns;
static Cpu *lightning_cur_c;
static bool lightning_cur_host;       // the scan runs for the host (tell) or a guest (delete the native ones)
static struct { uint64_t actor, unit; uint32_t id; } lightning_told[8];  // (host) strikes already sent
static int lightning_told_next;
static struct { float pos[3]; uint64_t at_ns; } lightning_replays[LIGHTNING_REPLAYS];
static int lightning_replay_next;
static uint32_t lightning_names_said;  // (bit set: how many distinct Lightning* actor names were logged)
static unsigned lightning_said;
#define LIGHTNING_LOG(...) do { if (lightning_said < 200) lightning_said++, LOG(__VA_ARGS__); } while (0)

static bool lightning_near(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz <= LIGHTNING_RADIUS * LIGHTNING_RADIUS;
}
// The strike's request, as the reference made it: pos packed into x0 / x1 (z and a 1), the native water test (x2 = 1).
static void lightning_request(Cpu *c, const float pos[3]) {
    if (!lightning_args) lightning_args = (uint64_t)(uintptr_t)hle_alloc(16);
    if (!lightning_args) return;
    memcpy((void *)(uintptr_t)lightning_args, pos, 12);
    ST32(lightning_args + 12, 1);
    Cpu saved = *c;
    c->x[0] = LD64(lightning_args);
    c->x[1] = LD64(lightning_args + 8);
    c->x[2] = 1;
    guest_call(c, G(LIGHTNING_A_SHOCK_REQUEST));
    c->x[0] = lightning_args;
    guest_call(c, G(LIGHTNING_A_FIRE_REQUEST));
    *c = saved;
}

static int lightning_want(const char *n) { return !strncmp(n, "Lightning", 9) ? 0 : -1; }
static bool lightning_is_replay(const float p[3], uint64_t now) {
    for (int i = 0; i < LIGHTNING_REPLAYS; i++)
        if (lightning_replays[i].at_ns && now - lightning_replays[i].at_ns < 6000000000ull) {
            float dx = p[0] - lightning_replays[i].pos[0], dy = p[1] - lightning_replays[i].pos[1];
            float dz = p[2] - lightning_replays[i].pos[2];
            if (dx * dx + dy * dy + dz * dz < 25.0f) return true;
        }
    return false;
}
static void lightning_seen(uint64_t a, const char *name) {
    if (!in_window(a) || !in_window(a + 0x600)) return;
    uint64_t unit = LD64(a + PROC_UNIT);
    uint32_t id = in_window(unit) ? LD32(unit + UNIT_ID) : 0;
    float p[3];
    cop_pos(a, p);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || fabsf(p[0]) > 10000 || fabsf(p[1]) > 10000 ||
        fabsf(p[2]) > 10000)
        return;
    uint64_t now = plat_now_ns();
    if (strcmp(name, "LightningShockwave")) {  // (another Lightning* actor: its name is logged once, to learn the game)
        uint32_t bit = 1u << (crc_of(name) & 15);
        if (!(lightning_names_said & bit)) {
            lightning_names_said |= bit;
            LIGHTNING_LOG("[coop] lightning: actor %s at %.1f %.1f %.1f\n", name, p[0], p[1], p[2]);
        }
        return;
    }
    for (int i = 0; i < 8; i++)  // (already dealt with)
        if (lightning_told[i].actor == a && lightning_told[i].unit == unit && lightning_told[i].id == id) return;
    lightning_told[lightning_told_next] = (typeof(lightning_told[0])){a, unit, id};
    lightning_told_next = (lightning_told_next + 1) % 8;
    if (lightning_cur_host) {
        uint32_t here = cop_g.area, peers = coop_net_world_players(1.0);
        CoopLightning e = {.at_ns = now, .area = here, .pos = {p[0], p[1], p[2]}};
        if (!coop_lightning_ok(&e)) return;
        unsigned sent = 0;
        for (int pid = 1; pid < COOP_MAX_PLAYERS; pid++) {
            if (!(peers >> pid & 1)) continue;
            CoopState rs;
            double age = 99;
            coop_net_view(pid);
            bool present = coop_net_get_remote(&rs, &age);
            coop_net_view(-1);
            if (present && age < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here && lightning_near(p, rs.pos) &&
                coop_net_send_event_to(pid, COOP_EV_LIGHTNING, &e, sizeof e))
                sent++;
        }
        LIGHTNING_LOG("[coop] lightning: host strike %.1f %.1f %.1f sent to %u\n", p[0], p[1], p[2], sent);
    } else if (!lightning_is_replay(p, now)) {  // (a guest's own storm's strike, with FOLLOW on)
        despawn_now(lightning_cur_c, a);
        LIGHTNING_LOG("[coop] lightning: our own strike %.1f %.1f %.1f removed (we follow the host's)\n", p[0], p[1], p[2]);
    }
}

static void lightning_frame(Cpu *c) {
    if (!lightning_on() || !story_world() || !lightning_code_ok()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here) || strcmp(cop_g.text, "MainField")) return;
    bool host = coop_net_is_host();
    if (!host && !lightning_follow_on()) return;
    uint64_t wm = world_mgr();
    if (!wm || LD8(wm + WORLD_WEATHER_DEMO)) return;
    if (now < lightning_scan_ns) return;
    if (host) {  // (a thunderstorm: type 6 thunderstorm, 7 thunder rain; published as type + 1)
        if (weather_published != 7 && weather_published != 8) { lightning_scan_ns = now + 1000000000ull; return; }
        if (!(coop_net_world_players(1.0) & ~1u)) { lightning_scan_ns = now + 1000000000ull; return; }  // (nobody to tell)
    } else if (weather_followed != 7 && weather_followed != 8) {
        lightning_scan_ns = now + 1000000000ull;
        return;
    }
    lightning_scan_ns = now + LIGHTNING_SCAN_NS;
    lightning_cur_c = c, lightning_cur_host = host;
    cop_walk(c, lightning_want, lightning_seen);
}
// COOP_EV_LIGHTNING: the host's strike, at a guest: struck here too when it is near our Link (game thread)
static void lightning_event(Cpu *c, uint16_t type, const uint8_t *data, int len) {
    if (type != COOP_EV_LIGHTNING || len != (int)sizeof(CoopLightning) || !lightning_on() || coop_net_is_host()) return;
    if (!story_world() || share_paused() || load_on || story_event_ptr() || !lightning_code_ok()) return;
    CoopLightning e;
    memcpy(&e, data, sizeof e);
    uint32_t here;
    if (!cop_gate(plat_now_ns(), &here) || strcmp(cop_g.text, "MainField")) return;
    uint64_t pi = story_pinfo();
    uint64_t wm = world_mgr();
    if (!pi || !wm || LD8(wm + WORLD_WEATHER_DEMO)) return;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    if (!coop_lightning_ok(&e) || e.area != here || !coop_net_lightning_recent(e.at_ns) || !lightning_near(e.pos, me)) return;
    static uint64_t last_ns;  // (two a second at most)
    uint64_t t = plat_now_ns();
    if (t - last_ns < 500000000ull) return;
    last_ns = t;
    lightning_replays[lightning_replay_next].at_ns = plat_now_ns();
    memcpy(lightning_replays[lightning_replay_next].pos, e.pos, 12);
    lightning_replay_next = (lightning_replay_next + 1) % LIGHTNING_REPLAYS;
    lightning_request(c, e.pos);
    LIGHTNING_LOG("[coop] lightning: replay of the host's strike %.1f %.1f %.1f\n", e.pos[0], e.pos[1], e.pos[2]);
}

// ---- the host's weather kept over its death
#define WHOLD_MAX_NS (6ull * 60 * 1000000000ull)
static struct {
    int state;  // 0 idle, 1 game over seen, 2 reload seen (out of the world), 3 holding
    bool have_type, out;
    uint8_t type;
    float hour;  // at the death (-1: unknown)
    int slot;
    uint64_t since_ns;
} whold;
// weather_publish: the new forecast of the reload is not sent
static bool weather_hold_blocks(void) { return whold.state == 1 || whold.state == 2; }
static float whold_hour(void) {  // (the host's clock in hours, -1: unknown)
    uint64_t tm = time_mgr(world_mgr());
    float t = tm ? *(volatile float *)(uintptr_t)(tm + TM_TIME) : -1;
    return t >= 0 && t <= 360 ? t / 15 : -1;
}
static void weather_hold_frame(Cpu *c) {
    static int on = -1, tholdc = -1;
    if (!cop_on("SAVAGEWIND_COOP_WEATHERHOLD", &on) || !coop_net_is_host()) return;
    uint64_t now = plat_now_ns();
    uint64_t wm = world_mgr();
    float hour = whold_hour();
    if (!strncmp(framepace_event_name(), "Demo006_", 8)) {
        if (whold.state != 1) {
            memset(&whold, 0, sizeof whold);
            whold.state = 1, whold.since_ns = now;
            whold.have_type = weather_published != 0, whold.type = weather_published ? weather_published - 1 : 0;
            whold.hour = hour;
            LOG("[coop] weather: host game over: keeping weather type %d and clock %.2f h for after the reload (WEATHERHOLD)\n",
                whold.have_type ? whold.type : -1, whold.hour);
        }
        return;
    }
    if (!whold.state) return;
    bool here = wm && in_overworld() && hour >= 0;
    if (whold.state == 1) {  // (the scene is over: wait for the reload: the world goes away, weather_hold_not_in_world)
        if (whold.out) whold.state = 2, whold.out = false;
        else if (now - whold.since_ns > 60000000000ull) { whold.state = 0; return; }  // (no reload came: a revival)
        else return;
    }
    if (whold.state == 2) {
        if (hour < 0) return;
        uint64_t tm = time_mgr(wm);
        if (tm && whold.hour >= 0 && cop_on("SAVAGEWIND_COOP_TIMEHOLD", &tholdc)) {
            LOG("[coop] time: host back after the game over: clock %.2f -> %.2f h (the time of the death, TIMEHOLD)\n", hour,
                whold.hour);
            *(volatile float *)(uintptr_t)(tm + TM_NEW_TIME) = (whold.hour >= 24 ? 0 : whold.hour) * 15;
            hour = whold.hour;
        }
        if (!here || !whold.have_type) { whold.state = 0; return; }  // (a shrine)
        whold.state = 3, whold.slot = (int)(hour / 4), whold.since_ns = now;
        LOG("[coop] weather: host back after the game over: weather type %u kept (%.2f h)\n", whold.type, hour);
    }
    if (!here || (int)(hour / 4) != whold.slot || now - whold.since_ns > WHOLD_MAX_NS) {
        whold.state = 0;
        LOG("[coop] weather: host's kept weather released (%s)\n", here ? "the forecast moved on" : "left the overworld");
        return;
    }
    if (LD8(wm + WORLD_WEATHER_DEMO)) return;
    *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_TYPE) = weather_for_local_temperature(c, wm, whold.type);
    *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_BLEND) = 0;
    *(volatile uint32_t *)(uintptr_t)(wm + WORLD_WEATHER_TIMER) = 4;
}
// (rt_coop_frame: no world, loading or the title screen)
static void weather_hold_not_in_world(void) {
    if (whold.state == 1) whold.out = true;
    lightning_scan_ns = 0;
}
static void lightning_reset(void) {
    lightning_args = 0, lightning_scan_ns = 0, lightning_names_said = 0, lightning_replay_next = lightning_told_next = 0;
    memset(lightning_told, 0, sizeof lightning_told), memset(lightning_replays, 0, sizeof lightning_replays);
    memset(&whold, 0, sizeof whold);
}
