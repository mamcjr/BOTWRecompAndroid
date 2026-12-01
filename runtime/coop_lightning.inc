// Part of runtime/coop.c (included there, same translation unit): lightning, and the host's weather kept over its death.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/weather.inc (the lightning_* functions and weather_hold_frame). The rest of weather.inc
// (the host's weather for everyone, its blood moon) is coop_world.inc.
//
// LIGHTNING (COOP_EV_LIGHTNING 30). In a thunderstorm the game strikes the ground near the player or the metal he carries:
// the weather manager's strike (A_LIGHTNING_STRIKE: the bolt, its light, the shock "element" and the fire "element").
// Each game has its own storm, so a player saw strikes the other one never saw. Here every player tells the others which strike
// its game had (a position, the area) when it is within 140 m of them, and they strike the same spot with the game's own call:
// each game runs its own collision with its own Link, there is no damage event on the wire.
// DIFFERENCE FROM THE REFERENCE (host to guests only, the creation callbacks hooked, the shock and the fire without the bolt):
// no function hook here. The shock is neither an actor nor kept by the weather manager: it is an element of the chemical system
// (world manager's sub-manager 8, +0xae8; its element lists, LIGHTNING_LISTS), found there every frame by its vtable (seen on
// the phone, 2026-12-01). Looking for an actor "LightningShockwave" - that is the name of its rigid body - never found any.
// A guest keeps its own storm's strikes too (the host sees them now).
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
#define A_LIGHTNING_STRIKE 0x700142c1e0ull     // (the weather manager, pos *): sub sp, sp, #0x30
#define LIGHTNING_SHOCK_VT 0x7001d510b0ull     // the shock element's vtable; its position at +0x50
#define LIGHTNING_CHEM 0xae8                   // (sub-manager 8) -> the chemical system
#define LIGHTNING_LISTS {0xf8, 0x108, 0x130}   // (the chemical system) {u32 n, u32 cap, ptr *}: entries with their element at +0x10
#define LIGHTNING_RADIUS 140.0f
#define LIGHTNING_REPLAYS 8
static bool lightning_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_LIGHTNING", &on); }
static bool lightning_code_ok(void) {  // (first instructions as 1.9.0 has them)
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(A_LIGHTNING_STRIKE)) == 0xd100c3ffu;
        if (!ok) LOG("[coop] lightning: 1.9.0's code differs at the strike: lightning sharing off\n");
    }
    return ok > 0;
}
static uint64_t lightning_args;  // guest scratch: the strike's position (reset on reboot)
#define LIGHTNING_REPLAY_NS 5000000000ull
static struct { float pos[3]; uint64_t at_ns; } lightning_marks[LIGHTNING_REPLAYS];  // others' strikes made here, until their element shows
static int lightning_mark_next;
#define LIGHTNING_ELEMENTS 32
static struct { uint64_t el; float pos[3]; } lightning_els[LIGHTNING_ELEMENTS];      // the shock elements of the last frame
static int lightning_els_n;
static unsigned lightning_said;
#define LIGHTNING_LOG(...) do { if (lightning_said < 200) lightning_said++, LOG(__VA_ARGS__); } while (0)

static bool lightning_near(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz <= LIGHTNING_RADIUS * LIGHTNING_RADIUS;
}
// The weather allows strikes (6 thunderstorm, 7 thunder rain; both are kept as type + 1)
static bool lightning_weather(void) {
    uint8_t w = coop_net_is_host() ? weather_published : weather_followed;
    return w == 7 || w == 8;
}
static uint64_t lightning_chem(void) {  // the chemical system, or 0
    uint64_t wm = world_mgr(), mgrs = wm ? LD64(wm + WORLD_SUBMGRS) : 0, env = in_window(mgrs) ? LD64(mgrs + 0x40) : 0;
    uint64_t chem = in_window(env) && in_window(env + LIGHTNING_CHEM) ? LD64(env + LIGHTNING_CHEM) : 0;
    return in_window(chem) && in_window(chem + 0x200) ? chem : 0;
}
static void lightning_mark(const float p[3], uint64_t now) {
    memcpy(lightning_marks[lightning_mark_next].pos, p, 12);
    lightning_marks[lightning_mark_next].at_ns = now;
    lightning_mark_next = (lightning_mark_next + 1) % LIGHTNING_REPLAYS;
}
static bool lightning_marked(const float p[3], uint64_t now, bool take) {  // another player's strike, made here a moment ago
    for (int i = 0; i < LIGHTNING_REPLAYS; i++)
        if (lightning_marks[i].at_ns && now - lightning_marks[i].at_ns < LIGHTNING_REPLAY_NS) {
            float dx = p[0] - lightning_marks[i].pos[0], dy = p[1] - lightning_marks[i].pos[1];
            float dz = p[2] - lightning_marks[i].pos[2];
            if (dx * dx + dy * dy + dz * dz < 4.0f) {
                if (take) lightning_marks[i].at_ns = 0;
                return true;
            }
        }
    return false;
}
static void lightning_found(const float p[3], uint64_t now) {
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || lightning_marked(p, now, true)) return;
    static struct { float pos[3]; uint64_t at_ns; } told[4];  // (a strike on a thing is found twice: as the target and as the element)
    static int told_next;
    for (int i = 0; i < 4; i++) {
        float dx = p[0] - told[i].pos[0], dz = p[2] - told[i].pos[2];
        if (told[i].at_ns && now - told[i].at_ns < 1000000000ull && dx * dx + dz * dz < 9.0f) return;
    }
    memcpy(told[told_next].pos, p, 12), told[told_next].at_ns = now, told_next = (told_next + 1) % 4;
    uint32_t here = cop_g.area, peers = coop_net_world_players(1.0);
    CoopLightning e = {.at_ns = now, .area = here, .pos = {p[0], p[1], p[2]}};
    if (!coop_lightning_ok(&e)) return;
    unsigned sent = 0;
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        if (!(peers >> pid & 1) || pid == coop_net_my_id()) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool present = coop_net_get_remote(&rs, &age);
        coop_net_view(-1);
        if (present && age < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here && lightning_near(p, rs.pos) &&
            coop_net_send_event_to(pid, COOP_EV_LIGHTNING, &e, sizeof e))
            sent++;
    }
    LIGHTNING_LOG("[coop] lightning: our strike %.1f %.1f %.1f sent to %u\n", p[0], p[1], p[2], sent);
}

// The strike on a conducting thing (chemical system +0x1b0: its chemical; +0xd8 {u32 n, u32, ptr}: the conducting ones there are;
// the target is dropped in the frame it is struck): told by its place, not waiting for a shock element (one was missed, 2026-12-01)
#define A_CHEM_POS 0x70010f293cull  // (chemical) -> its position in s0..s2
static struct { uint64_t t, since_ns; float pos[3]; } lightning_tgt;
static void lightning_target(Cpu *c, uint64_t chem, uint64_t now) {
    uint64_t t = LD64(chem + 0x1b0);
    if (lightning_tgt.t && t != lightning_tgt.t) {
        bool there = false;
        uint32_t n = LD32(chem + 0xd8);
        uint64_t p = LD64(chem + 0xe0);
        for (uint32_t i = 0; n <= 4096 && in_window(p) && in_window(p + 8 * (uint64_t)n) && i < n && !there; i++) there = LD64(p + 8 * i) == lightning_tgt.t;
        LIGHTNING_LOG("[coop] lightning: the target at %.1f %.1f %.1f is no more after %.1f s%s\n", lightning_tgt.pos[0], lightning_tgt.pos[1],
                      lightning_tgt.pos[2], (now - lightning_tgt.since_ns) * 1e-9, there && !t ? ": struck" : "");
        if (there && !t) lightning_found(lightning_tgt.pos, now);
        lightning_tgt.t = 0;
    }
    if (!in_window(t) || !in_window(t + 0x1d0)) return;
    if (!lightning_tgt.t) lightning_tgt.t = t, lightning_tgt.since_ns = now;
    Cpu saved = *c;
    c->x[0] = t;
    guest_call(c, G(A_CHEM_POS));
    for (int i = 0; i < 3; i++) memcpy(&lightning_tgt.pos[i], &c->v[i], 4);
    *c = saved;
}

static void lightning_frame(Cpu *c) {
    if (!lightning_on() || !story_world() || !lightning_code_ok() || !lightning_weather()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here) || strcmp(cop_g.text, "MainField")) return;
    uint64_t wm = world_mgr();
    if (!wm || LD8(wm + WORLD_WEATHER_DEMO) || !coop_net_world_players(1.0)) return;
    uint64_t chem = lightning_chem();
    if (!chem) return;
    lightning_target(c, chem, now);
    static const uint16_t lists[] = LIGHTNING_LISTS;
    typeof(lightning_els) was;
    int was_n = lightning_els_n;
    memcpy(was, lightning_els, sizeof was);
    lightning_els_n = 0;
    for (unsigned l = 0; l < sizeof lists / sizeof lists[0]; l++) {
        uint32_t n = LD32(chem + lists[l]);
        uint64_t p = LD64(chem + lists[l] + 8);
        if (!n || n > 4096 || !in_window(p) || !in_window(p + 8 * (uint64_t)n)) continue;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t e = LD64(p + 8 * i), el = in_window(e) && in_window(e + 0x18) ? LD64(e + 0x10) : 0;
            if (!in_window(el) || !in_window(el + 0x60) || LD64(el) != G(LIGHTNING_SHOCK_VT)) continue;
            float pos[3];
            memcpy(pos, (const void *)(uintptr_t)(el + 0x50), 12);
            bool here_already = false;  // (the same element is in more than one list)
            for (int k = 0; k < lightning_els_n; k++) here_already |= lightning_els[k].el == el;
            if (here_already || lightning_els_n == LIGHTNING_ELEMENTS) continue;
            lightning_els[lightning_els_n].el = el;
            memcpy(lightning_els[lightning_els_n++].pos, pos, 12);
            bool old = false;
            for (int k = 0; k < was_n; k++) old |= was[k].el == el && !memcmp(was[k].pos, pos, 12);
            if (!old) lightning_found(pos, now);
        }
    }
}
// COOP_EV_LIGHTNING: another player's strike: struck here too when it is near our Link and we have a thunderstorm (game thread)
static void lightning_event(Cpu *c, uint16_t type, const uint8_t *data, int len) {
    if (type != COOP_EV_LIGHTNING || len != (int)sizeof(CoopLightning) || !lightning_on() || !lightning_weather()) return;
    if (!story_world() || share_paused() || load_on || story_event_ptr() || !lightning_code_ok()) return;
    CoopLightning e;
    memcpy(&e, data, sizeof e);
    uint32_t here;
    uint64_t now = plat_now_ns();
    if (!cop_gate(now, &here) || strcmp(cop_g.text, "MainField")) return;
    uint64_t pi = story_pinfo(), wm = world_mgr();
    if (!pi || !wm || LD8(wm + WORLD_WEATHER_DEMO)) return;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    if (!coop_lightning_ok(&e) || e.area != here || !lightning_near(e.pos, me) || lightning_marked(e.pos, now, false)) return;
    static uint64_t last_ns;  // (two a second at most)
    uint64_t mgrs = LD64(wm + WORLD_SUBMGRS), weather = in_window(mgrs) ? LD64(mgrs + 0x18) : 0;
    if (now - last_ns < 500000000ull || !in_window(weather)) return;
    if (!lightning_args) lightning_args = (uint64_t)(uintptr_t)hle_alloc(16);
    if (!lightning_args) return;
    last_ns = now;
    lightning_mark(e.pos, now);
    memcpy((void *)(uintptr_t)lightning_args, e.pos, 12);
    Cpu saved = *c;
    c->x[0] = weather, c->x[1] = lightning_args;
    guest_call(c, G(A_LIGHTNING_STRIKE));
    *c = saved;
    LIGHTNING_LOG("[coop] lightning: another player's strike %.1f %.1f %.1f here\n", e.pos[0], e.pos[1], e.pos[2]);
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
}
static void lightning_reset(void) {
    lightning_args = 0, lightning_mark_next = 0, lightning_els_n = 0;
    memset(&lightning_tgt, 0, sizeof lightning_tgt);
    memset(lightning_marks, 0, sizeof lightning_marks);
    memset(&whold, 0, sizeof whold);
}
