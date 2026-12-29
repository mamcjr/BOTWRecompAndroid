// Part of runtime/coop.c (included there, same translation unit): the host's time of day and weather for every player.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/world.inc (time_frame) and runtime/coop/weather.inc (environment_publish,
// coop_weather_frame, weather_for_local_temperature). Also weather.inc's blood moon. Not yet:
// the host's weather kept over its game over, lightning.
//
// Time: every player publishes its hour (the enemy datagram's `hour`); a guest more than TIME_DRIFT off the host's sets
// its clock to the host's, through the time manager's mNewTime (the game applies it on its next update - what
// hle/benchmark.c uses). Less than that, but more than TIME_NEAR, is taken up in steps of at most TIME_STEP every 2 s, in the
// clock itself (no time jump for the game): townspeople go by it, and 10 minutes apart they stood elsewhere (two phones,
// 2026-12-01). LARECOMP_COOP_NO_TIME: off.
// Weather: the host sends its overworld weather (the world manager's current-weather getter, the forecast of its climate
// and four-hour slot unless something overrides it); a guest in the overworld asks for the same weather with the game's
// own temporary override (type, blend, a short timer refreshed every frame - native weather comes back when it stops),
// rain turned into snow where it is freezing for the guest. LARECOMP_COOP_NO_WEATHER: off.

// 1.9.0: ksys::world::Manager and its fields (hle/benchmark.c found them on the device; weather.inc's meanings)
#define A_WORLD_MGR 0x7001e57580ull
#define A_WORLD_WEATHER 0x7001431c3cull       // the current weather (x0 = the manager) -> x0 low byte, 0..8
#define A_WEATHER_TEMPERATURE 0x7001424af0ull // the weather manager's temperature (x0) -> v0
#define WORLD_SUBMGRS_N 0x5c0                 // its sub-managers: {u32 n, cap; ptr *}; [0] the TimeMgr
#define WORLD_SUBMGRS 0x5c8
#define WORLD_CLIMATE 0x780
#define WORLD_WEATHER_TIMER 0x794
#define WORLD_WEATHER_TYPE 0x7d1              // the temporary override's type (255: none)
#define WORLD_WEATHER_BLEND 0x7d5
#define WORLD_WEATHER_DEMO 0x7d6              // a cutscene owns the weather
#define TM_TIME 0xb8                          // 0..360 = 24 h
#define TM_NEW_TIME 0xc0                      // -1: none; the next update takes it
#define TIME_DRIFT 0.25f                      // hours (15 game minutes)
#define TIME_NEAR 0.02f                       // (1.2 game minutes)
#define TIME_STEP 0.07f

static uint64_t world_mgr(void) {
    uint64_t wm = LD64(G(A_WORLD_MGR));
    return in_window(wm) && in_window(wm + WORLD_WEATHER_DEMO) && LD32(wm + WORLD_SUBMGRS_N) >= 7 ? wm : 0;
}

static uint64_t time_mgr(uint64_t wm) {
    uint64_t mgrs = wm ? LD64(wm + WORLD_SUBMGRS) : 0, tm = in_window(mgrs) ? LD64(mgrs) : 0;
    return in_window(tm) ? tm : 0;
}

static bool in_overworld(void) {
    static uint32_t main_field;
    if (!main_field) main_field = crc32_text("MainField");
    return local_area() == main_field;
}

static bool env_off_once(const char *name, int *cache) {  // (LARECOMP_COOP_NO_x set and not "0", read once)
    if (*cache < 0) {
        const char *e = getenv(name);
        *cache = e && *e && strcmp(e, "0");
    }
    return *cache;
}

// ---- time
static bool load_on;
static void time_frame(void) {
    static int off = -1;
    static uint64_t next_ns;
    static unsigned logs;
    uint64_t tm = time_mgr(world_mgr());
    float t = tm ? *(volatile float *)(uintptr_t)(tm + TM_TIME) : -1;
    float hour = t >= 0 && t <= 360 ? t / 15 : -1;
    coop_net_set_hour(hour);
    if (env_off_once("LARECOMP_COOP_NO_TIME", &off) || coop_net_is_host() || hour < 0) return;
    uint64_t now = plat_now_ns();
    if (now < next_ns) return;
    next_ns = now + 2000000000ull;  // (every 2 s: a sleep at a fire or a cutscene's jump on the host follows too)
    float theirs;
    double age;
    if (!coop_net_remote_hour(&theirs, &age) || age > 2.0 || theirs < 0) return;
    float d = fabsf(theirs - hour);
    if (d > 12) d = 24 - d;  // (around midnight)
    if (d <= TIME_DRIFT) {
        theirs += (float)age / 60.0f;  // (a second is a game minute)
        float diff = theirs - hour;
        // (not around midnight: a day must not begin twice)
        if (hour < 0.2f || hour > 23.8f || theirs < 0.2f || theirs > 23.8f || fabsf(diff) <= TIME_NEAR || load_on) return;
        if (diff > TIME_STEP) diff = TIME_STEP;
        if (diff < -TIME_STEP) diff = -TIME_STEP;
        *(volatile float *)(uintptr_t)(tm + TM_TIME) = (hour + diff) * 15;
        return;
    }
    *(volatile float *)(uintptr_t)(tm + TM_NEW_TIME) = (theirs >= 24 ? 0 : theirs) * 15;
    if (logs++ < 20) LOG("[coop] time: %.2f h -> the host's %.2f h\n", hour, theirs);
}

// ---- a save load (the pause menu's Load, a game over). Link's position and actor stay in place through it, so neither
// shows it: the save's flags and pouch come in while the old scene is still up, its enemies wake and go, and the game sets
// more flags (the DLC quests' _Ready) about 9 s later. It starts with the game's read of game_data.sav (fs.c; saving does
// not read it) and is over once the scene has been off the screen and back for 3 s; one that never comes: 20 s.
#define LOAD_AWAY_FRAMES 45
#define LOAD_BACK_NS 3000000000ull
#define LOAD_NONE_NS 20000000000ull
static uint32_t load_count;  // loads seen (a change: one starts)
static bool load_on;         // one is going on
static void load_frame(void) {
    extern uint32_t fs_save_loads(void);
    extern uint64_t vk_scene_frame(void), renderer_present_count(void);
    static uint64_t read_ns, back_ns;
    static bool away;
    uint64_t now = plat_now_ns();
    uint32_t loads = fs_save_loads();
    // (read while we had no world - the title screen: this world is that save's, up since our first frame. Taken for a load, it
    // held everything for LOAD_NONE_NS at the start: the arrival effect, the enemies, the townspeople: two phones, 2026-12-01)
    static uint64_t frame_ns;
    bool fresh = !frame_ns || now - frame_ns > 1500000000ull;
    frame_ns = now;
    if (loads != load_count && fresh && !load_on) {
        LOG("[coop] load: the save was read before this world\n");
        load_count = loads;
    } else if (loads != load_count) {
        LOG("[coop] load: the game reads a save\n");
        load_count = loads, load_on = true, read_ns = now, back_ns = 0, away = false;
    }
    if (!load_on) return;
    uint64_t seen = vk_scene_frame(), frame = renderer_present_count();
    bool scene = seen && frame - seen < 20;
    if (!away) {
        if (!seen || frame - seen >= LOAD_AWAY_FRAMES) away = true;
        else if (now - read_ns > LOAD_NONE_NS) load_on = false, LOG("[coop] load: none followed the read\n");
    } else if (!scene) {
        back_ns = 0;
    } else if (!back_ns) {
        back_ns = now;
    } else if (now - back_ns > LOAD_BACK_NS) {
        load_on = false;
        LOG("[coop] load: the world is back, %.1f s after the read\n", (now - read_ns) * 1e-9);
    }
}

// ---- weather
static uint8_t weather_published, weather_followed, weather_source;

// The host's weather for where the guest is: WeatherMgr's rain / snow boundary (-2 C, altitude included). Thunder and
// thunder rain keep their lightning; a sun shower where it freezes becomes light snow.
static uint8_t weather_for_local_temperature(Cpu *c, uint64_t wm, uint8_t type) {
    if (type < 2 || type == 6 || type == 7) return type;
    uint64_t mgrs = LD64(wm + WORLD_SUBMGRS);
    uint64_t temp = in_window(mgrs + 0x20) ? LD64(mgrs + 0x20) : 0;
    if (!in_window(temp) || !in_window(temp + 0x60)) return type;
    Cpu saved = *c;
    c->x[0] = temp;
    guest_call(c, G(A_WEATHER_TEMPERATURE));
    float next;
    memcpy(&next, &c->v[0], sizeof next);
    *c = saved;
    float here;
    memcpy(&here, (const void *)(uintptr_t)(temp + 0x60), sizeof here);
    bool freezing = next <= -2.0f || here <= -2.0f;
    if (freezing && (type == 2 || type == 8)) return 4;
    if (freezing && type == 3) return 5;
    if (!freezing && (type == 4 || type == 5)) return type - 2;
    return type;
}

// (host) Into the state we send: the overworld weather (kept while indoors or while a cutscene owns it)
static void weather_publish(Cpu *c, CoopState *s) {
    static int off = -1;
    if (!coop_net_is_host() || env_off_once("LARECOMP_COOP_NO_WEATHER", &off)) return;
    s->weather = weather_published;
    if (weather_hold_blocks()) return;
    uint64_t wm = world_mgr();
    if (!wm || !in_overworld() || LD8(wm + WORLD_WEATHER_DEMO)) return;
    static int test = -1;  // (tests: LARECOMP_COOP_TESTWEATHER=0..8, this weather at the host: 6 thunder, 7 thunderstorm)
    if (test < 0) test = getenv("LARECOMP_COOP_TESTWEATHER") ? atoi(getenv("LARECOMP_COOP_TESTWEATHER")) : 99;
    if (test < COOP_WEATHER_TYPES) {
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_TYPE) = (uint8_t)test;
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_BLEND) = 0;
        *(volatile uint32_t *)(uintptr_t)(wm + WORLD_WEATHER_TIMER) = 4;
    }
    Cpu saved = *c;
    c->x[0] = wm;
    guest_call(c, G(A_WORLD_WEATHER));
    uint8_t type = (uint8_t)c->x[0];
    *c = saved;
    if (type >= COOP_WEATHER_TYPES) return;
    s->weather = weather_published = type + 1;
}

// (guest) Is the host near enough for its weather to be ours? Upstream's WEATHERNEAR (SavageWind-Coop 0.7.8): a guest far away
// keeps its own region's weather (no rain on Death Mountain because the host stands in Faron, no blue flame put out in Hateno).
// Followed within 300 m, let go past 360 m. SAVAGEWIND_COOP_WEATHERNEAR=0: at any distance, as before;
// SAVAGEWIND_COOP_WEATHERNEAR_M=<m>: another distance.
static bool weather_host_near(const CoopState *host, bool following, float *dist) {
    static int on = -1;
    static float lim;
    if (on < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_WEATHERNEAR"), *m = getenv("SAVAGEWIND_COOP_WEATHERNEAR_M");
        on = !(e && !strcmp(e, "0")), lim = m && atof(m) > 0 ? (float)atof(m) : 300.0f;
    }
    if (!on) return true;
    float me[3];
    if (!(host->flags & COOP_FLAG_IN_WORLD) || host->area != local_area() || !player_pos(me)) return false;
    *dist = hypotf(me[0] - host->pos[0], me[2] - host->pos[2]);
    return *dist <= (following ? lim * 1.2f : lim);
}
// (guest) The host's weather here, refreshed every frame while it is fresh and the host is near
static void weather_frame(Cpu *c) {
    static int off = -1;
    if (coop_net_is_host() || env_off_once("LARECOMP_COOP_NO_WEATHER", &off)) return;
    uint64_t wm = world_mgr();
    CoopState host;
    double age;
    uint64_t session;
    uint8_t want = 0;
    float dist = -1;
    if (wm && !LD8(wm + WORLD_WEATHER_DEMO) && in_overworld() && coop_net_get_host(&host, &age, &session) && age < 1.0 &&
        host.weather && host.weather <= COOP_WEATHER_TYPES && weather_host_near(&host, weather_followed != 0, &dist))
        want = weather_for_local_temperature(c, wm, host.weather - 1) + 1;
    if (want) {
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_TYPE) = want - 1;
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_BLEND) = 0;
        *(volatile uint32_t *)(uintptr_t)(wm + WORLD_WEATHER_TIMER) = 4;
        if (want != weather_followed || host.weather != weather_source)
            LOG("[coop] weather: the host's type %u here as %u (climate %u)\n", host.weather - 1, want - 1,
                LD32(wm + WORLD_CLIMATE));
    } else if (weather_followed) {
        if (dist >= 0) LOG("[coop] weather: the host's released (%.0f m away: ours again)\n", dist);
        else LOG("[coop] weather: the host's released\n");
    }
    weather_followed = want;
    weather_source = want ? host.weather : 0;
}

// ---- blood moon (weather.inc bloodmoon_*): the host's days and nights decide. Its red evening (the game flag behind
// TimeMgr's day handle) is mirrored on a guest, whose own schedule is held just below its threshold; the cutscene is
// counted by the host (a serial in its state) and each guest asks the game for its own when the count goes up. The
// damage totals of shared enemies start again with it (enemies_generation). SAVAGEWIND_COOP_BLOODMOON=0: off.
#define A_BLOODMOON_REQUEST 0x7001425c5cull
#define A_BLOODMOON_DAY_GET 0x7001426c34ull
#define A_BLOODMOON_DAY_SET 0x700064af38ull
#define A_MOON_GDT_MGR 0x7001e3b188ull  // (coop_share.inc's A_GDT_MGR)
#define MOON_TIMER 0xc8
#define MOON_DAY_HANDLE 0x11c
#define MOON_GATE_HANDLE 0x128  // (a midnight-only gate flag handle)
#define MOON_REQUEST 0x14a
#define MOON_DAY_CACHED 0x152
#define MOON_SCHEDULE_THRESHOLD 2520.0f
static void enemies_generation(uint16_t serial);
static uint16_t moon_serial;  // (host) the count sent
static struct {
    bool active;
    uint16_t serial;
    uint8_t pending;
    uint64_t requested_ns, session, prohibit_tm;
    uint32_t prohibit_handle;
} moon;

static bool moon_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_BLOODMOON") && !strcmp(getenv("SAVAGEWIND_COOP_BLOODMOON"), "0"));
    return on;
}
static uint64_t moon_tm(void) {
    uint64_t tm = time_mgr(world_mgr());
    return tm && in_window(tm + MOON_DAY_CACHED) ? tm : 0;
}
static bool moon_day_get(Cpu *c, uint64_t tm) {
    Cpu saved = *c;
    c->x[0] = tm;
    guest_call(c, G(A_BLOODMOON_DAY_GET));
    bool day = (c->x[0] & 1) != 0;
    *c = saved;
    return day;
}
// (host) Into the state we send
static void moon_publish(Cpu *c, CoopState *s) {
    if (!coop_net_is_host()) return;
    s->bloodmoon = moon_serial;
    s->moon_day = COOP_MOON_DAY_UNKNOWN;
    uint64_t tm = moon_tm();
    if (!moon_on() || !tm || !in_window(LD64(G(A_MOON_GDT_MGR))) || LD32(tm + MOON_DAY_HANDLE) == UINT32_MAX) return;
    s->moon_day = !moon.active && moon_day_get(c, tm) ? COOP_MOON_DAY_ON : COOP_MOON_DAY_OFF;
}
static void moon_follow_day(Cpu *c, uint64_t tm, bool want) {
    *(volatile uint8_t *)(uintptr_t)(tm + MOON_REQUEST) = 0;
    volatile float *timer = (volatile float *)(uintptr_t)(tm + MOON_TIMER);
    if (*timer >= MOON_SCHEDULE_THRESHOLD - 1.0f) *timer = MOON_SCHEDULE_THRESHOLD - 1.0f;
    uint64_t gdt = LD64(G(A_MOON_GDT_MGR));
    uint32_t handle = LD32(tm + MOON_DAY_HANDLE);
    if (!in_window(gdt) || handle == UINT32_MAX) return;
    bool controlled = moon.prohibit_tm == tm && LD32(tm + MOON_GATE_HANDLE) == handle;
    bool day = moon_day_get(c, tm);
    if (day != want) {
        Cpu saved = *c;
        c->x[0] = gdt, c->x[1] = want, c->x[2] = handle;
        guest_call(c, G(A_BLOODMOON_DAY_SET));
        *c = saved;
        if (want && !moon_day_get(c, tm)) return;
    }
    *(volatile uint8_t *)(uintptr_t)(tm + MOON_DAY_CACHED) = want;
    if (want && !controlled) {
        // The guest's own midnight request is blocked: one of the midnight gate's flag handles (read only by the
        // midnight rollover) points at the mirrored day flag while that is true; put back before the host's cutscene.
        moon.prohibit_tm = tm;
        moon.prohibit_handle = LD32(tm + MOON_GATE_HANDLE);
        ST32(tm + MOON_GATE_HANDLE, handle);
        LOG("[coop] blood moon: the host's red evening here\n");
    } else if (!want && controlled) {
        ST32(tm + MOON_GATE_HANDLE, moon.prohibit_handle);
        moon.prohibit_tm = 0;
        LOG("[coop] blood moon: the host's red evening over\n");
    } else if (!want && day) {
        LOG("[coop] blood moon: our own schedule held back (the host decides)\n");
    }
}
static void moon_release_day(Cpu *c) {
    if (!moon.prohibit_tm) return;
    uint64_t tm = moon_tm();
    if (tm == moon.prohibit_tm) moon_follow_day(c, tm, false);
    else if (tm) moon.prohibit_tm = 0;
}
static void moon_frame(Cpu *c) {
    extern const char *framepace_event_name(void);
    extern bool framepace_in_event(void);
    bool on = moon_on(), host = coop_net_is_host();
    bool active = !strcmp(framepace_event_name(), "Demo011_0");
    if (active && !moon.active) {
        if (host && on) {
            enemies_generation(++moon_serial);
            LOG("[coop] blood moon: host cutscene started (%u)\n", moon_serial);
        } else if (moon.requested_ns && moon.pending) {
            --moon.pending;
            enemies_generation(moon.serial);
            LOG("[coop] blood moon: guest cutscene started (%u waiting)\n", moon.pending);
        }
        moon.requested_ns = 0;
    }
    if (moon.active && !active) LOG("[coop] blood moon: cutscene ended\n");
    moon.active = active;
    if (host) {
        moon_release_day(c);
        return;
    }
    CoopState state;
    uint64_t session;
    double age;
    if (!coop_net_get_host(&state, &age, &session)) {
        moon_release_day(c);
    } else {
        if (session != moon.session) {
            moon.session = session, moon.serial = state.bloodmoon;
            moon.pending = 0, moon.requested_ns = 0;
            enemies_generation(state.bloodmoon);
        }
        uint16_t delta = state.bloodmoon - moon.serial;
        if (delta && delta < 0x8000) {
            moon.serial = state.bloodmoon;
            // (one revival covers the moons missed while away; one more when a request is already loading)
            if (on) {
                moon.pending = moon.requested_ns ? 2 : 1;
                LOG("[coop] blood moon: the host's cutscene (%u)\n", state.bloodmoon);
            } else {
                enemies_generation(state.bloodmoon);
            }
        }
        uint64_t tm = moon_tm();
        if (on && tm && !active && !load_on)
            moon_follow_day(c, tm, age < 1.0 && state.moon_day == COOP_MOON_DAY_ON && !moon.pending && in_overworld());
        else if (!on) moon_release_day(c);
    }
    if (!on || !moon.pending || load_on || !in_overworld() || framepace_in_event()) return;
    uint64_t now = plat_now_ns(), tm = moon_tm();
    if (!tm || (moon.requested_ns && now - moon.requested_ns < 15000000000ull)) return;
    moon.requested_ns = now;
    *(volatile float *)(uintptr_t)(tm + MOON_TIMER) = 0.0f;
    Cpu saved = *c;
    guest_call(c, G(A_BLOODMOON_REQUEST));
    *c = saved;
    LOG("[coop] blood moon: the game's cutscene asked for\n");
}

// (the serial belongs to the network session, which outlives a reboot of the game)
static void world_reset(void) {
    weather_published = weather_followed = weather_source = 0;
    memset(&moon, 0, sizeof moon);
}
