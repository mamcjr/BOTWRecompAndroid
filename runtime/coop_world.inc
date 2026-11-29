// Part of runtime/coop.c (included there, same translation unit): the host's time of day and weather for every player.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/world.inc (time_frame) and runtime/coop/weather.inc (environment_publish,
// coop_weather_frame, weather_for_local_temperature). Not yet: the blood moon and the host's weather kept over its game
// over (both need the running event's name, which hle/framepace.c doesn't keep yet), lightning.
//
// Time: every player publishes its hour (the enemy datagram's `hour`); a guest more than TIME_DRIFT off the host's sets
// its clock to the host's, through the time manager's mNewTime (the game applies it on its next update - what
// hle/benchmark.c uses). LARECOMP_COOP_NO_TIME: off.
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
    if (d <= TIME_DRIFT) return;
    *(volatile float *)(uintptr_t)(tm + TM_NEW_TIME) = (theirs >= 24 ? 0 : theirs) * 15;
    if (logs++ < 20) LOG("[coop] time: %.2f h -> the host's %.2f h\n", hour, theirs);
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
    uint64_t wm = world_mgr();
    if (!wm || !in_overworld() || LD8(wm + WORLD_WEATHER_DEMO)) return;
    Cpu saved = *c;
    c->x[0] = wm;
    guest_call(c, G(A_WORLD_WEATHER));
    uint8_t type = (uint8_t)c->x[0];
    *c = saved;
    if (type >= COOP_WEATHER_TYPES) return;
    s->weather = weather_published = type + 1;
}

// (guest) The host's weather here, refreshed every frame while it is fresh
static void weather_frame(Cpu *c) {
    static int off = -1;
    if (coop_net_is_host() || env_off_once("LARECOMP_COOP_NO_WEATHER", &off)) return;
    uint64_t wm = world_mgr();
    CoopState host;
    double age;
    uint64_t session;
    uint8_t want = 0;
    if (wm && !LD8(wm + WORLD_WEATHER_DEMO) && in_overworld() && coop_net_get_host(&host, &age, &session) && age < 1.0 &&
        host.weather && host.weather <= COOP_WEATHER_TYPES)
        want = weather_for_local_temperature(c, wm, host.weather - 1) + 1;
    if (want) {
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_TYPE) = want - 1;
        *(volatile uint8_t *)(uintptr_t)(wm + WORLD_WEATHER_BLEND) = 0;
        *(volatile uint32_t *)(uintptr_t)(wm + WORLD_WEATHER_TIMER) = 4;
        if (want != weather_followed || host.weather != weather_source)
            LOG("[coop] weather: the host's type %u here as %u (climate %u)\n", host.weather - 1, want - 1,
                LD32(wm + WORLD_CLIMATE));
    } else if (weather_followed) {
        LOG("[coop] weather: the host's released\n");
    }
    weather_followed = want;
    weather_source = want ? host.weather : 0;
}

static void world_reset(void) { weather_published = weather_followed = weather_source = 0; }
