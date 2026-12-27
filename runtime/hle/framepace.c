// Frame rate for BOTW 1.8.2: 20 to 120, or no limit (Video > Frame rate), and the game's clock the same at every one of
// them - from SavageWindRecomp (MIT, runtime/hle/framepace.c), which worked this out for its PC port of 1.8.2.
//
// How BOTW 1.8.2 keeps time (main module, canonical addresses):
//   - Its frame loop (sead GameFrameworkNx, 0x700101287c) asks for a present interval of 2 vsyncs (30 fps), 3 (20 fps)
//     after three slow frames in a row. The frame loop's own vsync wait (0x7000d811fc) only runs for the first frames
//     after start-up; the present keeps the pace.
//   - ksys::VFR (the instance at [0x7001d32010]) turns that interval into the game's time step: one "delta frame" is
//     1/30 s. Every frame VFR::updateInterval (0x7001409230) sets the interval ratio (interval / 2: 1.0 at 30 fps,
//     1.5 at 20 fps), and delta frame = ratio x the slowest active time multiplier (slow motion). About 1600 call
//     sites read it: the time of day, the Blood Moon timer, the Havok step, stamina, animation, AI.
//   - The paused game (pause menu, map: the state at 0x7001cb48a4 is 2, 0 while playing) updates VFR twice a frame.
// So the game already runs at any frame rate as long as VFR is told how long a frame really took. The runtime:
//   - paces the presents at the chosen rate on a steady grid (nvnQueuePresentTexture, framepace_period_ns), and skips
//     the frame loop's vsync wait (rt_frame_wait, tools/patches.py);
//   - tells VFR how long the frame really took (rt_vfr_update, inside updateInterval after the game set its ratio):
//     ratio = seconds x 30, changing by a few percent a frame at most, and whatever it gave more or less than the
//     real time is paid back over the next frames. The interval follows the frame rate averaged over ~20 frames (1
//     above ~43 fps, 2 below ~35, 3 below ~23). A step is 1/20 s at most: frames slower than that for long slow the
//     game down, as on the console, instead of taking steps big enough to break the physics;
//   - holds 30 fps in the menus (title screen, pause menu, map), the events (cutscenes, talks: some of their waits
//     count frames) and while a movie plays (movie.c);
//   - steps the controllers' hold counters by the frame's length (CONTROLLER_STEP).
// 1.6.0 (opt-in: LARECOMP_FRAMEPACE=1; off otherwise, and the Video tab offers no 60 fps there): the clock's code is
// that of 1.8.2 at other addresses (tools/patches.py PATCHES_160: the vsync wait's two paths, 0x700124f20c and
// 0x700124f278; the VFR update, inlined into the function at 0x7001c01224). What 1.8.2 reads from its globals is
// not known there yet: the pause state (the VFR updates twice a frame while paused, which rt_vfr_update takes as the
// pause), the UI screens (no 30 fps in the menus), the event manager (no 30 fps in cutscenes: they run at the chosen
// rate), and the controllers' step (1.6.0's sead counts the hold counters in whole frames: no such float).
// Switches:
//   LARECOMP_FPS=<n>             frame rate instead of the setting (0: no limit)
//   LARECOMP_FRAMEPACE=0         the game's own pacing and clock (its 30 / 20 fps, as before)
//   LARECOMP_MOVIE_FPS / LARECOMP_MENU_FPS / LARECOMP_EVENT_FPS=<n>  the frame rate there (default 30; 0: the chosen one)
//   LARECOMP_LOG_FRAMEPACE=<n>   every n clock updates: target, frame length, VFR ratio and interval
//   LARECOMP_NO_CONTROLLER_STEP=1  the controllers count presented frames (as the game does)
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../platform.h"
#include "../settings.h"
#include "../framepace.h"
#include "../touch_cam.h"

#ifdef LARECOMP_NO_FFMPEG
static volatile int g_movie_playing;  // (no movie.c without FFmpeg: no movies)
#else
extern volatile int g_movie_playing;  // runtime/hle/movie.c: video decoders running
#endif

// a canonical address of main (0x7000000000 + offset) where the guest window is: 1.8.2's, or 1.9.0's (the same code
// elsewhere: tools/port_addrs.py found each one by the instructions that reach it)
#define GA(a) ((uint64_t)(a) - 0x7000000000ull + GUEST_LO)
#define GV(a182, a190) GA(g_game_version == 190 ? (a190) : (a182))
#define VF(T, base, off) (*(T *)(uintptr_t)((base) + (off)))
#define PAUSE_STATE GV(0x7001cb48a4ull, 0x7001e1611cull)  // (u32: 0 playing, 2 in the pause menu or the map)
#define UI_SCREENS GV(0x7001c05d88ull, 0x7001d66d58ull)
#define KNOWN_GLOBALS (g_game_version >= 182)  // (the addresses above and below exist for 1.8.2 and 1.9.0 only)

static int env_int(const char *name, int def) {
    const char *e = getenv(name);
    return e && *e ? atoi(e) : def;
}

bool framepace_on(void) {
    static int on = -1;
    int v = __atomic_load_n(&on, __ATOMIC_RELAXED);
    if (v < 0) {
        if (g_game_version >= 182) v = env_int("LARECOMP_FRAMEPACE", 1) != 0 ? 1 : 0;
        else v = (g_game_version == 160 && env_int("LARECOMP_FRAMEPACE", 0) != 0) ? 1 : 0;  // (1.6.0: only when asked for)
        __atomic_store_n(&on, v, __ATOMIC_RELAXED);
    }
    return v != 0;
}

// ------------------------------------------------------------------ the frame rate
// The menus: the game is paused (pause menu, map), or the title screen's menu is up (screen 1 in the UI screen
// manager [0x7001c05d88]: +0x28 count, +0x30 screens by id).
static bool in_menu(void) {
    if (!KNOWN_GLOBALS) return false;
    if (*(uint32_t *)(uintptr_t)PAUSE_STATE) return true;
    uint64_t holder = *(uint64_t *)(uintptr_t)UI_SCREENS;
    uint64_t mgr = holder ? *(uint64_t *)(uintptr_t)holder : 0;
    return mgr && VF(uint32_t, mgr, 0x28) > 1 && VF(uint64_t, mgr, 0x30) &&
           *(uint64_t *)(uintptr_t)(VF(uint64_t, mgr, 0x30) + 8);
}

// (widescreen.c: the HUD stays in place in the menus)
bool framepace_in_menu(void) { return g_nmodules > 0 && g_game_version >= 182 && in_menu(); }

// The menu flag is only the UI screen stack (not the pause state): the title's menu, or a screen the game puts over the
// world (an item pickup's popup, #620) - widescreen_in_menu tells them apart by the world being drawn.
bool framepace_menu_screens_only(void) { return g_nmodules > 0 && g_game_version >= 182 && !*(uint32_t *)(uintptr_t)PAUSE_STATE && in_menu(); }

// (widescreen.c) the title screen's menu is up - screen 1 in the UI screen manager, as in_menu - and the game isn't paused
bool framepace_on_title(void) {
    if (g_nmodules <= 0 || g_game_version < 182) return false;
    uint64_t holder = *(uint64_t *)(uintptr_t)UI_SCREENS;
    uint64_t mgr = holder ? *(uint64_t *)(uintptr_t)holder : 0;
    bool on = mgr && !*(uint32_t *)(uintptr_t)PAUSE_STATE && VF(uint32_t, mgr, 0x28) > 1 && VF(uint64_t, mgr, 0x30) &&
              *(uint64_t *)(uintptr_t)(VF(uint64_t, mgr, 0x30) + 8);
    static _Atomic int last = -1;
    static _Atomic int log_title = -1;
    int lt = atomic_load_explicit(&log_title, memory_order_relaxed);
    if (lt < 0) {
        lt = getenv("LARECOMP_LOG_TITLE") != NULL;
        atomic_store_explicit(&log_title, lt, memory_order_relaxed);
    }
    if (lt) {
        int prev = atomic_load_explicit(&last, memory_order_relaxed);
        if (on != prev) {
            atomic_store_explicit(&last, on, memory_order_relaxed);
            LOG("[framepace] title screen %d (screens %u, menu %d)\n", on, mgr ? VF(uint32_t, mgr, 0x28) : 0, in_menu());
        }
    }
    return on;
}

// An event is running: a cutscene, a talk, an item fanfare (ksys::evt::Manager [0x7001cd8db8]: its active event at
// +0x1d2b8). Some of their waits count frames: the new game's opening gave Link control 2 s early at 60 fps.
static bool in_event(void) {
    if (!KNOWN_GLOBALS) return false;
    uint64_t evt = *(uint64_t *)(uintptr_t)GV(0x7001cd8db8ull, 0x7001e3a638ull);
    return evt && *(uint64_t *)(uintptr_t)(evt + 0x1d2b8);
}

bool framepace_in_event(void) { return g_nmodules > 0 && g_game_version >= 182 && in_event(); }  // (hle/benchmark.c)

// The active event's name ("Demo011_0"; 1.9.0): a char pointer at +0x68 of the event (coop_world.inc; the layout is
// SavageWind-Coop's). "" when there is none or it isn't readable text.
const char *framepace_event_name(void) {
    if (g_game_version != 190 || !in_event()) return "";
    uint64_t evt = *(uint64_t *)(uintptr_t)GV(0x7001cd8db8ull, 0x7001e3a638ull);
    uint64_t ev = *(uint64_t *)(uintptr_t)(evt + 0x1d2b8), s = 0;
    if (ev < GUEST_LO || ev + 0x70 >= GUEST_HI) return "";
    s = *(uint64_t *)(uintptr_t)(ev + 0x68);
    if (s < GUEST_LO || s + 32 >= GUEST_HI) return "";
    const char *p = (const char *)(uintptr_t)s;
    size_t n = 0;
    while (n < 32 && p[n] >= 0x20 && p[n] < 0x7f) n++;
    return n && n < 32 && !p[n] ? p : "";
}

// ---- thermal cap (Video > "30 fps when the phone overheats", g_settings.thermal_cap; after totk-android's
// thermal_step, MIT): at 60 fps a phone heats until Android lowers its clocks, and the frame rate then jumps between 60
// and ~40; held at 30 it runs steady, cooler and on less power. Android's own reading, once a second (platform/android.c
// from BOTWRecompAndroidActivity.reportDeviceStats): thermal status SEVERE (3) or worse, or the headroom forecast 10 s
// ahead at 1.0 or more (throttling ahead) -> 30 fps; back after 30 readings in a row below both (status under SEVERE,
// headroom under 0.9), a gap of over 2 s between readings starting the count again. Only 60, 120 and 40 / 45 fps modes:
// the others are 30 or less already, or the game's own choice. LARECOMP_THERMAL_CAP=1 / 0 over the setting.
// (2026-12-11) At 120 fps the step is two: 60 first, then 30 if the phone is still too hot a minute (60 readings) later -
// 120 straight to 30 was a jump from the smoothest mode to the plainest for a phone a little hot.
static volatile int g_thermal_hot;  // (1: capped now - 120 fps: to 60; 2: to 30; accessed atomically across threads)
static int thermal_cap_on(void) {
#ifdef __ANDROID__
    extern bool g_benchmark;
    if (g_benchmark) return 0;
    static int env = -2;
    int e = __atomic_load_n(&env, __ATOMIC_RELAXED);
    if (e == -2) {
        const char *v = getenv("LARECOMP_THERMAL_CAP");
        e = v ? (atoi(v) != 0 ? 1 : 0) : -1;
        __atomic_store_n(&env, e, __ATOMIC_RELAXED);
    }
    return e >= 0 ? e : __atomic_load_n(&g_settings.thermal_cap, __ATOMIC_RELAXED);
#else
    return 0;
#endif
}
void framepace_thermal_sample(int thermal, float headroom) {
    static uint64_t last_ns;
    static int cool;  // readings in a row below both lines
    static int still;  // hot readings in a row once capped (120 fps: 60 -> 30)
    uint64_t now = plat_now_ns();
    bool gap = last_ns && now - last_ns > 2000000000ull;
    last_ns = now;
    {   // LARECOMP_THERMAL_TEST=<from>,<to> (a test): the readings between those seconds of the run say SEVERE - the POCO
        // F7 Ultra held 60 fps at 97 C for 12 minutes with HyperOS's status at 0 throughout
        static double from = -2, to;
        static uint64_t t0;
        if (from == -2) {
            from = -1;
            const char *e = getenv("LARECOMP_THERMAL_TEST");
            if (e && sscanf(e, "%lf,%lf", &from, &to) != 2) from = -1;
        }
        if (!t0) t0 = now;
        double s = (now - t0) / 1e9;
        if (from >= 0 && s >= from && s < to) thermal = 3;
    }
    bool hot = thermal >= 3 || headroom >= 1.0f;
    bool cold = thermal >= 0 && thermal < 3 && (headroom < 0 || headroom < 0.9f);
    if (gap) cool = 0, still = 0;
    if (hot) {
        cool = 0;
        int cur_th = __atomic_load_n(&g_thermal_hot, __ATOMIC_RELAXED);
#ifdef __ANDROID__
        int fm = __atomic_load_n(&g_settings.fps_mode, __ATOMIC_RELAXED);
#else
        int fm = 0;
#endif
        if (!cur_th) {
            __atomic_store_n(&g_thermal_hot, 1, __ATOMIC_RELAXED);
            still = 0;
            LOG("[framepace] the phone is too hot (thermal status %d, headroom %.2f): %d fps until it cools%s\n", thermal,
                headroom, fm == 5 ? 60 : 30, thermal_cap_on() ? "" : " (cap off in the settings: not applied)");
        } else if (cur_th == 1 && ++still >= 60) {
            __atomic_store_n(&g_thermal_hot, 2, __ATOMIC_RELAXED);
            if (fm == 5)
                LOG("[framepace] still too hot at 60 (thermal status %d, headroom %.2f): 30 fps until it cools\n", thermal, headroom);
        }
    } else if (cold && __atomic_load_n(&g_thermal_hot, __ATOMIC_RELAXED) && ++cool >= 30) {
        __atomic_store_n(&g_thermal_hot, 0, __ATOMIC_RELAXED);
        cool = 0;
        still = 0;
        LOG("[framepace] the phone has cooled (thermal status %d, headroom %.2f): the chosen frame rate again\n", thermal, headroom);
    }
}
// ---- 120 fps (Video > Frame rate 120, fps_mode 5): the clock below runs at any rate (SavageWindRecomp offers 90 and
// 120 on the PC), so 120 is 60's way at half the period - the game's 60 fps branches (interval 1), the clock's ratio
// 0.25, the menus, events and movies still at 30, the holds by the frame's length. Only where both hold: 1.8.2 or
// 1.9.0 (1.0.0 and 1.6.0 have no 60 either: their menus, events and holds aren't found yet, PR #702) and a screen
// that offers 110 Hz or more (BOTWRecompAndroidActivity.maxRefreshRate: the fastest mode at the current resolution;
// the window then asks the system for 120, vulkan/device.c android_frame_rate). Elsewhere a 120 in the ini runs as 60.
bool framepace_120_ok(void) {
    if (g_game_version && g_game_version < 182) return false;
#ifdef __ANDROID__
    static _Atomic int hz_x100 = -1;
    static _Atomic uint64_t next;
    int cur = atomic_load_explicit(&hz_x100, memory_order_relaxed);
    if (cur <= 0) {  // (0: not known yet - asked again a second later; a rate once known stays)
        uint64_t now = plat_now_ns();
        if (now >= atomic_load_explicit(&next, memory_order_relaxed)) {
            atomic_store_explicit(&next, now + 1000000000ull, memory_order_relaxed);
            float hz = plat_max_refresh_hz();
            cur = hz > 0.0f ? (int)(hz * 100.0f + 0.5f) : 0;
            atomic_store_explicit(&hz_x100, cur, memory_order_relaxed);
            if (hz > 0.0f) LOG("[framepace] the screen offers up to %.0f Hz: 120 fps %s\n", hz, hz >= 110.0f ? "offered" : "not offered");
        }
    }
    return cur >= 11000;
#else
    return true;
#endif
}
int fps_mode_now(void) {
#ifdef __ANDROID__
    int m = __atomic_load_n(&g_settings.fps_mode, __ATOMIC_RELAXED);
    if (m == 5 && !framepace_120_ok()) m = 2;
    int th = __atomic_load_n(&g_thermal_hot, __ATOMIC_RELAXED);
    if (th && (m == 2 || m == 4 || m == 5) && thermal_cap_on()) return m == 5 && th == 1 ? 2 : 1;
    return m;
#else
    return 0;
#endif
}
bool framepace_thermal_capped(void) {
#ifdef __ANDROID__
    int m = __atomic_load_n(&g_settings.fps_mode, __ATOMIC_RELAXED);
    return __atomic_load_n(&g_thermal_hot, __ATOMIC_RELAXED) && thermal_cap_on() && (m == 2 || m == 4 || m == 5);
#else
    return false;
#endif
}

int framepace_env_target_fps(void) {
    static int forced = -2;
    int f = __atomic_load_n(&forced, __ATOMIC_RELAXED);
    if (f == -2) {
        const char *e = getenv("LARECOMP_TARGET_FPS");
        if (!e || !*e) e = getenv("LARECOMP_FPS");
        f = (e && *e) ? atoi(e) : -1;
        __atomic_store_n(&forced, f, __ATOMIC_RELAXED);
    }
    return f;
}

bool framepace_is_between_mode(void) {
    int env_fps = framepace_env_target_fps();
    if (env_fps >= 0) return env_fps >= 35 && env_fps <= 50;
    return fps_mode_now() == 4;
}

bool framepace_wants_120hz(void) {
#ifdef __ANDROID__
    extern bool vk_mali_40fps_pacer_env_on(void);
    if (!vk_mali_40fps_pacer_env_on()) return false;
    int env_fps = framepace_env_target_fps();
    if (env_fps >= 0) return env_fps == 40;
    if (fps_mode_now() != 4) return false;
    extern int vk_between_target(void);
    return vk_between_target() == 40;
#else
    return false;
#endif
}
int fps_mode_fps(void) {
#ifdef __ANDROID__
    extern int vk_between_fps(void);
    int m = fps_mode_now();
    return m == 1 ? 30 : m == 3 ? 20 : m == 4 ? vk_between_fps() : m == 5 ? 120 : 60;
#else
    return 60;
#endif
}

int framepace_target(void) {
    static _Atomic int movie_c = -2, menu_c = -2, event_c = -2;
    int forced = framepace_env_target_fps();
    int movie = atomic_load_explicit(&movie_c, memory_order_relaxed);
    if (movie == -2) { movie = env_int("LARECOMP_MOVIE_FPS", 30); atomic_store_explicit(&movie_c, movie, memory_order_relaxed); }
    int menu = atomic_load_explicit(&menu_c, memory_order_relaxed);
    if (menu == -2) { menu = env_int("LARECOMP_MENU_FPS", 30); atomic_store_explicit(&menu_c, menu, memory_order_relaxed); }
    int event = atomic_load_explicit(&event_c, memory_order_relaxed);
    if (event == -2) { event = env_int("LARECOMP_EVENT_FPS", -1); atomic_store_explicit(&event_c, event, memory_order_relaxed); }  // (-1: the setting - Cutscenes at 60 fps, else 30)
    // (Video > Frame rate: 20, 30, 40 / 45, 60, 120; Auto is 60 here - the clock follows whatever the frames really take.
    // 40 / 45: whichever the screen shows evenly, vulkan/device.c vk_between_fps - the game in its 60 fps way)
    // (120: framepace_120_ok)
    int fps = forced >= 0 ? forced : fps_mode_fps();
    if (movie > 0 && __atomic_load_n(&g_movie_playing, __ATOMIC_RELAXED) > 0 && (fps == 0 || fps > movie)) fps = movie;
    if (menu > 0 && (fps == 0 || fps > menu) && framepace_in_menu()) fps = menu;
#ifdef __ANDROID__
    int ev = event >= 0 ? event : g_settings.event_fps_unlock ? 0 : 30;
#else
    int ev = event >= 0 ? event : 30;
#endif
    if (ev > 0 && (fps == 0 || fps > ev) && framepace_in_event()) fps = ev;
    return fps;
}

// No limit still stops at 300 fps: shorter steps lose precision in the game's float clocks (the time of day, 0..360,
// takes 1/30 of a minute times the step each frame).
#define FPS_CEILING 300

uint64_t framepace_period_ns(void) {
    int fps = framepace_target();
    return 1000000000ull / (uint64_t)(fps > 0 ? fps : FPS_CEILING);
}

// The frame loop's vsync wait: the present keeps the pace instead (1: skipped; 0: the game's own wait).
int rt_frame_wait(void) { return framepace_on(); }

// A stale actor in the game's target manager was ignored (tools/patches.py _stale_actor_helper / _stale_actor_target;
// SavageWindRecomp's, #415 #596): the game would have crashed on it. Logged the first five times, then each power of two.
void rt_stale_actor(void) {
    static uint32_t n;
    uint32_t k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 5 || (k & (k - 1)) == 0) LOG("[game] a stale actor in the target manager was ignored (%u so far)\n", k);
}

// An actor the game can still ask for its link (SavageWindRecomp's, MIT, d13afb5): the actor, its link (+ 0x570) and the
// link's + 0x88 each 8-aligned and inside the game's heap, room for what the game reads of each included. A stale one
// is logged (rt_stale_actor) and answers 0. tools/patches.py's stale-actor sites (Recompiled) and runtime/native.c's
// (Native) call it; #401's 0.5.0 link was inside the guest window but in the game's code.
uint64_t kernel_heap_size(void);
static int heap_holds(uint64_t a, uint64_t n) {
    uint64_t top = HEAP_BASE + kernel_heap_size();
    return !(a & 7) && a >= HEAP_BASE && a + n <= top;
}
int rt_actor_link_valid(uint64_t actor) {
    if (heap_holds(actor, 0x578)) {
        uint64_t link = *(const uint64_t *)(uintptr_t)(actor + 0x570);
        if (heap_holds(link, 0x90) && heap_holds(*(const uint64_t *)(uintptr_t)(link + 0x88), 0x770)) return 1;
    }
    rt_stale_actor();
    return 0;
}

// ------------------------------------------------------------------ presents
// The controllers (sead::ControllerBase::updateDerivativeParams_, 0x7000d9d8a0) count how long each button has been
// held, in frames, by a step the game keeps at 1 (a float at 0x7001c4ba40, read there only): the runtime sets it to
// the frame's length in console frames, so holds last as long as on the console.
#define CONTROLLER_STEP GV(0x7001c4ba40ull, 0x7001dad0e0ull)
static float g_step = 1;   // the last frame's length between presents, in console frames
static float g_present_step = 1;  // ... in real time, averaged over about 4 (g_step follows the grid): the GUI's speed
static int g_grid_streak;  // presents in a row that kept the pace
static uint64_t g_pres_prev;
static double g_pres_smooth;
static uint64_t g_pres_prev_real;
static double g_pres_real_smooth;

void framepace_presented(uint64_t t, bool on_grid) {
    if (!framepace_on()) return;
    double s = g_pres_prev && t > g_pres_prev ? (t - g_pres_prev) / 1e9 : 1.0 / 30;
    g_pres_prev = t;
    if (s > 0.25) s = 0.25;
    g_pres_smooth = g_pres_smooth > 0 ? g_pres_smooth + (s - g_pres_smooth) * 0.25 : s;
    float step = (float)((on_grid ? s : g_pres_smooth) * 30);
    g_step = step < 0.1f ? 0.1f : step > 1.5f ? 1.5f : step;
    g_grid_streak = on_grid ? g_grid_streak + 1 : 0;
    // The real time between presents, averaged: a late frame keeps the grid (catch-up: up to 3 periods at 120 fps), so
    // a game held at ~65 fps by its CPU had g_step at 0.25, a quarter, for frames half a console frame long.
    uint64_t now = plat_now_ns();
    double r = g_pres_prev_real && now > g_pres_prev_real ? (now - g_pres_prev_real) / 1e9 : 1.0 / 30;
    g_pres_prev_real = now;
    if (r > 0.25) r = 0.25;
    g_pres_real_smooth = g_pres_real_smooth > 0 ? g_pres_real_smooth + (r - g_pres_real_smooth) * 0.25 : r;
    // Held between the chosen rate's own step (exact while the pace is kept, within a tenth) and 1, the game's own at
    // 30 fps. A GUI animation that loops takes its length off once per frame, so in one a frame long (the map's) a
    // speed that goes above 1 and back takes the frame back over a whole number, and the game starts that animation's
    // effect again: the flash of the map's opening came back at random (#788). Up to 1 it stays inside the loop.
    int fps = framepace_target();
    float own = 30.0f / (float)(fps > 0 ? fps : FPS_CEILING), most = own > 1 ? own : 1;
    float real_step = (float)(g_pres_real_smooth * 30);
    g_present_step = real_step < own * 1.1f ? own : real_step > most ? most : real_step;
    static int fixed = -1;
    if (fixed < 0) fixed = env_int("LARECOMP_NO_CONTROLLER_STEP", 0);
    if (!fixed && KNOWN_GLOBALS) *(float *)(uintptr_t)CONTROLLER_STEP = g_step;
}

// ------------------------------------------------------------------ the game's code above 30 fps
// SavageWindRecomp's fixes (MIT, Revivedx: runtime/hle/framepace.c and tools/patches.py, commits 85597d6 d13afb5
// 6a3725d 0dd614b bc4f61f 33dcf5b afdbf32 7c05d25 f86f6b6 d192206; their issue numbers below). Some of the game's
// code steps a value once per update without the frame's length: right at 30 fps, wrong at 60 and 120. Each site is
// replaced where the game runs it (tools/patches.py HIGH_FPS_SITES, Recompiled; runtime/native.c, the same sites, for
// Native), 1.8.2 and 1.9.0 (1.6.0's code is laid out differently, and its frame pacing is off unless asked for). At 30
// fps (ratio 1) every one of them gives the game's own value. LARECOMP_HIGH_FPS_FIXES=0: none of them (the game's own).

// The frame's length in console frames (VFR's interval ratio as rt_vfr_update sets it: 1 at 30 fps, 0.5 at 60, 0.25
// at 120; slow motion left out; the last frame played, not a paused one's)
static volatile float g_frame_ratio = 1;
static uint64_t g_game_frames;  // rt_vfr_update calls: the game's frames

static int fixes_on(void) {
    static int on = -1;
    if (on < 0) on = env_int("LARECOMP_HIGH_FPS_FIXES", 1) != 0;
    return on;
}
static float frame_ratio(void) { return fixes_on() ? g_frame_ratio : 1.0f; }

// Arrows (#144): once in their fall, an arrow's velocity is its last direction x its speed plus a gravity vector,
// added once per update with no time step: above 30 fps arrows fell 2 or 4 times as fast a second and landed short.
// The gravity is scaled to the frame's length. LARECOMP_LOG_ARROW=1 logs each falling arrow's update.
float rt_arrow_gravity(uint64_t arrow, float g) {
    static int log = -1;
    if (log < 0) log = env_int("LARECOMP_LOG_ARROW", 0);
    if (log > 0)
        LOG("[arrow] %.3f s %#llx ratio %.3f gravity %.2f velocity %.2f %.2f %.2f\n", plat_now_ns() / 1e9,
            (unsigned long long)arrow, g_frame_ratio, g, VF(float, arrow, 0x110), VF(float, arrow, 0x114),
            VF(float, arrow, 0x118));
    return g * frame_ratio();
}

// The paraglider (d13afb5): its stick-gated update takes its OverSpeedDec parameter off velocity +0x181c / +0x1824 once
// per update (or adds it, toward a target under 0), no time step: above 30 fps a windbomb launch lost its momentum ~9x
// sooner. Scaled to the frame's length, both directions.
float rt_glide_overspeed_dec(float v, float dec) { return v - dec * frame_ratio(); }
float rt_glide_overspeed_add(float v, float dec) { return v + dec * frame_ratio(); }

// The physics step's solver microsteps (#161 #425): the game asks for round(delta frame x 6): 6 at 30 fps, 3 at 60,
// 1 or 2 at 120. Holding a cucco over his head, Link's jump (0.61-0.63 m at 30 fps) depends on that count: 2 gave
// 0.13-0.20, 3 0.25, 1 0.56-0.61; and many microsteps a second throw a Magnesis door off its hinges (Oman Au's doors
// opened in 1 of 5 tries with 12 a step at 120 fps). Up to ~75 fps 6 / sqrt(delta frame) (6 at 30, 8.5 at 60), above
// that 1 (120 fps: cucco 0.59, the doors open).
static float g_solver_game, g_solver_given, g_gui_game, g_gui_given;  // (the last of each, for LARECOMP_LOG_FRAMEPACE)
static uint32_t g_phys_steps, g_phys_ticks;                             // (world steps and those that completed a frame)
float rt_solver_steps(float delta_frame, float per_frame) {
    float k = delta_frame * per_frame;
    if (fixes_on() && framepace_on() && delta_frame > 0 && delta_frame < 1)
        k = delta_frame >= 0.4f ? per_frame / sqrtf(delta_frame) : 1.0f;
    g_solver_game = delta_frame * per_frame, g_solver_given = k;
    return k;
}

// Keyframed bodies' turn (#209): the angle of a keyframed body's turn toward its target is 2 acos(|w|) of the turn's
// quaternion, which reads turns under about a milliradian - a Divine Beast's floor over one 120 fps frame - as none: the
// floor stood still a few steps and caught up at once, and Link on it hopped. 2 atan2(|xyz|, |w|): the same angle.
float rt_kf_angle(uint64_t q) {
    const float *v = (const float *)(uintptr_t)q;
    float w = fabsf(v[3]);
    if (!fixes_on()) return w >= 1.0f ? 0.0f : 2.0f * acosf(w);
    return 2.0f * atan2f(sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), w);
}

// Havok's deactivation at the console's pace (#398). Havok judges whether a body has come to rest once a physics step,
// and the game takes one step a frame: a body's island sleeps after 6 checks in a row (every 4 steps) within 2 cm of
// where it was - 0.8 s at 30 fps, 0.2 s at 120 - and in its last step the solver slows a body under its deactivation
// class's speed (a multiplier, 0.97 to 0.94) and stops it under the class's sleep speed, while a step from rest adds
// only gravity x the step. Ree Dahee Shrine's ball stops a moment on the long ramp before rolling back: above ~120 fps
// it fell asleep there for good. The runtime counts console frames for each physics world and lets only the steps that
// complete one count a check; the solver's slowing and stopping are scaled to the step (the multiplier to the power r,
// the sleep speed x r). LARECOMP_PHYS_TICK=0: every step and the game's values.
#define PHYS_WORLDS 8
#define PHYS_SOLVER_INFO 0x2b0  // hkpWorld: its hkpSolverInfo (what the bodies' check is handed)
#define PHYS_CLASSES 0x314      // hkpWorld: the solver's 6 deactivation classes, 0x20 bytes each
typedef struct {
    uint64_t world;    // (0: free)
    float frames;      // console frames since the last step that completed one
    int tick;          // this step completes one
    float game[6][2];  // the game's multiplier and sleep speed for each class
    float put[6][2];   // what was put there for the last step
    float put_r;       // the step length they were scaled for
} PhysWorld;
static PhysWorld g_phys[PHYS_WORLDS];
static int g_phys_tick = -1;

RT_ON_RESET(phys_tick_reset) { memset(g_phys, 0, sizeof g_phys); }

static PhysWorld *phys_world(uint64_t world, bool add) {
    for (int i = 0; i < PHYS_WORLDS; i++) {
        uint64_t w = __atomic_load_n(&g_phys[i].world, __ATOMIC_ACQUIRE);
        if (w == world) return &g_phys[i];
        uint64_t none = 0;
        if (!w && add && __atomic_compare_exchange_n(&g_phys[i].world, &none, world, false, __ATOMIC_ACQ_REL,
                                                     __ATOMIC_ACQUIRE)) {
            LOG("[phys] world %#llx: deactivation at the console's pace\n", (unsigned long long)world);
            return &g_phys[i];
        }
        if (!w && !add) return NULL;
        if (!w && none == world) return &g_phys[i];  // (another thread added it)
    }
    return NULL;
}

// A world's step (its deactivation counter's update): whether it completes a console frame
int rt_phys_tick(uint64_t world) {
    if (g_phys_tick < 0) g_phys_tick = fixes_on() && framepace_on() && env_int("LARECOMP_PHYS_TICK", 1) != 0;
    if (!g_phys_tick) return 1;
    PhysWorld *p = phys_world(world, true);
    if (!p) return 1;
    float r = g_frame_ratio;
    if (!(r > 0) || r > 1) r = 1;  // (a frame of 1/30 s or longer: the game's values, as on the console)
    p->frames += r;
    int tick = p->frames >= 0.999f;
    if (tick) p->frames = fmaxf(p->frames - 1, 0);
    p->tick = tick;
    __atomic_fetch_add(&g_phys_steps, 1, __ATOMIC_RELAXED);
    if (tick) __atomic_fetch_add(&g_phys_ticks, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 6; i++) {
        float *m = (float *)(uintptr_t)(world + PHYS_CLASSES + 0x20 * i + 8);
        if (m[0] != p->put[i][0] || m[1] != p->put[i][1]) p->game[i][0] = m[0], p->game[i][1] = m[1], p->put_r = 0;
        if (r == p->put_r) continue;  // (already scaled for this length)
        m[0] = p->put[i][0] = r == 1 ? p->game[i][0] : powf(p->game[i][0], r);
        m[1] = p->put[i][1] = p->game[i][1] * r;
    }
    p->put_r = r;
    return tick;
}

// A body's deactivation check (handed the world's solver info): whether its world's step completes a console frame
int rt_phys_ticked(uint64_t solver_info) {
    PhysWorld *p = g_phys_tick > 0 ? phys_world(solver_info - PHYS_SOLVER_INFO, false) : NULL;
    return !p || p->tick;
}

// A player demo move's arrival (#364): the move that walks Link in a cutscene ends when the distance left is under
// the body's speed, in metres per console frame. Leaving the Shrine of Resurrection above ~100 fps Link came within
// 0.185 m of the rail's point at its first node and the walk ended there. One frame of walking at the frame's length.
// (Events run at 30 fps unless Video > Cutscenes at the chosen frame rate.)
float rt_demo_move_arrive(float speed, float delta_frame) {
    if (!fixes_on() || !(delta_frame > 0) || delta_frame >= 1) return speed;
    return speed * delta_frame;
}

// A player rail move's point (#364): Link walks to a point on the rail that moves on by half a radius whenever Link is
// within the radius of it, and the radius is the delta frame in metres (1 at 30 fps, 0.25 at 120): the point waited
// at a node until Link was nearly on it, and the move's own end test stopped the walk. At least the console's 1 m.
float rt_rail_point_radius(float radius) { return fixes_on() && radius < 1.0f ? 1.0f : radius; }

// The sound system's frame (#145): the game hands it the delta frame, at least 0.5 (a 60 fps frame), and every sound
// timer and fade steps by it: above 60 fps the sound's clock ran ahead (x2 at 120) and the field battle music started
// each segment while the last one still played. The floor is 0.5 x the frame's length: 0.5 at 30 and 60 fps.
float rt_snd_frame_floor(void) { return fixes_on() && framepace_on() ? 0.5f * g_frame_ratio : 0.5f; }

// The GUI's speed: every frame the game stores its integer interval x 0.5 (1 at 30 fps, 0.5 at 60 and never lower) as
// the GUI speed, so the HUD's and menus' animations ran twice as fast at 120 fps (and slow at 40 / 45). It becomes the
// frame's length in console frames, as Cemu's FPS++ does: the real time between presents (not the pacer's grid, which
// stays at a quarter at 120 fps while late frames catch up), never more than 1 (framepace_presented above).
// LARECOMP_NO_GUI_SPEED=1: the game's own.
float rt_gui_speed(float game) {
    static int off = -1;
    if (off < 0) off = env_int("LARECOMP_NO_GUI_SPEED", 0);
    g_gui_game = game, g_gui_given = off || !fixes_on() || !framepace_on() ? game : g_present_step;
    return g_gui_given;
}

// Shield surfing's takeoff at 120 fps (#305): the surf controller can still report contact on the update after the
// takeoff, and taking its 11-unit boost off again then cancelled the jump. Above ~100 fps the takeoff is protected for
// one console frame, with one impulse only. LARECOMP_LOG_SURF=1 logs it.
static struct {
    uint64_t controller, frame;
    float remaining;  // console frames, at most one
} surf_takeoff;

static int surf_takeoff_on(void) { return fixes_on() && framepace_on(); }

static void surf_takeoff_log(const char *event) {
    static int log = -1;
    if (log < 0) log = env_int("LARECOMP_LOG_SURF", 0);
    if (log)
        LOG("[surf] %s controller %#llx frame %llu ratio %.4f grace %.4f\n", event,
            (unsigned long long)surf_takeoff.controller, (unsigned long long)surf_takeoff.frame, g_frame_ratio,
            surf_takeoff.remaining);
}

void rt_surf_contact(uint64_t controller, unsigned flags) {
    uint64_t frame = __atomic_load_n(&g_game_frames, __ATOMIC_RELAXED);
    if (surf_takeoff.controller != controller || frame - surf_takeoff.frame > 1 || !surf_takeoff_on())
        surf_takeoff.remaining = 0;
    if (surf_takeoff.remaining > 0 && frame != surf_takeoff.frame) {
        if (!(flags & 2)) {
            surf_takeoff.remaining = 0;
            surf_takeoff_log("airborne");
        } else {
            surf_takeoff.remaining -= g_frame_ratio;
            if (surf_takeoff.remaining <= 0) surf_takeoff_log("timeout");
        }
    }
    surf_takeoff.controller = controller;
    surf_takeoff.frame = frame;
}

int rt_surf_takeoff_pending(uint64_t controller) {
    return surf_takeoff_on() && surf_takeoff.controller == controller && surf_takeoff.remaining > 0 &&
           surf_takeoff.frame == __atomic_load_n(&g_game_frames, __ATOMIC_RELAXED);
}

int rt_surf_jump_request(uint64_t controller) {
    if (rt_surf_takeoff_pending(controller)) return 0;
    if (surf_takeoff_on() && g_frame_ratio > 0 && g_frame_ratio < 0.30f) {
        surf_takeoff.controller = controller;
        surf_takeoff.frame = __atomic_load_n(&g_game_frames, __ATOMIC_RELAXED);
        surf_takeoff.remaining = 1;
        surf_takeoff_log("launch");
    }
    return 1;
}

// ------------------------------------------------------------------ the game's clock (ksys::VFR)
// VFR fields (1.8.2; the layout of zeldaret's ksys::VFR): +0x28 interval changed, +0x29 interval override on,
// +0x30 new interval ratio, +0x34 interval, +0x3c interval ratio.
#define VFR_CHANGED 0x28
#define VFR_OVERRIDE 0x29
#define VFR_NEW_RATIO 0x30
#define VFR_INTERVAL 0x34
#define VFR_RATIO 0x3c

// The clock's interval (1 / 2 / 3: its 60 / 30 / 20 fps ways), as last set: the frame loop's follows it at 3
// (nvn/objects.c nvnWindowSetPresentInterval)
static uint32_t g_vfr_iv = 2;
static uint64_t g_vfr_last_t, g_vfr_at3_since, g_vfr_tried_at, g_vfr_wait_ns = 4000000000ull;
static double g_vfr_real, g_vfr_given, g_vfr_smooth, g_vfr_last_step, g_vfr_slow = 1.0;
static int g_vfr_last_target = -1, g_vfr_last_mode = -1, g_vfr_fits;
static uint32_t g_vfr_last_iv;
static uint64_t g_vfr_nframe;
static uint32_t g_vfr_ratio_bits;
static uint64_t g_vfr_addr;

RT_ON_RESET(framepace_reset) {
    g_step = 1.0f;
    g_present_step = 1.0f;
    g_grid_streak = 0;
    g_pres_prev = 0;
    g_pres_smooth = 0.0;
    g_pres_prev_real = 0;
    g_pres_real_smooth = 0.0;
    g_vfr_iv = 2;
    g_vfr_last_t = g_vfr_at3_since = g_vfr_tried_at = 0;
    g_vfr_wait_ns = 4000000000ull;
    g_vfr_real = g_vfr_given = g_vfr_smooth = g_vfr_last_step = 0.0;
    g_vfr_slow = 1.0;
    g_vfr_last_target = g_vfr_last_mode = -1;
    g_vfr_fits = 0;
    g_vfr_last_iv = 0;
    g_vfr_nframe = 0;
    __atomic_store_n(&g_vfr_ratio_bits, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_vfr_addr, 0ull, __ATOMIC_RELAXED);
}

uint32_t framepace_interval(void) { return g_vfr_iv; }

float framepace_vfr_ratio(void) {
    if (!framepace_on()) return 0.0f;
    uint32_t bits = __atomic_load_n(&g_vfr_ratio_bits, __ATOMIC_RELAXED);
    if (!bits) return 0.0f;
    float r = 0.0f;
    memcpy(&r, &bits, 4);
    return isfinite(r) && r > 0.0f ? r : 0.0f;
}

uint64_t framepace_vfr_addr(void) {
    return __atomic_load_n(&g_vfr_addr, __ATOMIC_RELAXED);
}

// The game is paused (the pause menu, the map). 1.8.2 and 1.9.0 have the state in a variable; for 1.6.0 (its variable
// not found) the pause shows in the clock: a paused game updates it twice a frame, so a second update since the last
// present, or two in the frame before, says so. Called once an update.
static bool paused_now(void) {
    if (KNOWN_GLOBALS) return *(uint32_t *)(uintptr_t)PAUSE_STATE != 0;
    extern uint64_t renderer_present_count(void);
    static uint64_t seen;
    static int calls, before;
    uint64_t p = renderer_present_count();
    if (p != seen) before = calls, calls = 0, seen = p;
    return ++calls >= 2 || before >= 2;
}

void rt_vfr_update(uint64_t vfr) {
    extern bool g_benchmark;
    extern void benchmark_vfr(void);
    if (g_benchmark) benchmark_vfr();  // (its held time and weather)
    {   // co-op's game frame (runtime/coop.c): Recompiled from here; Native calls it from its VFR fix with the registers
        extern bool native_on(void);
        extern void rt_coop_frame(Cpu *c);
        if (!native_on()) rt_coop_frame(kernel_current_cpu());
    }
    __atomic_fetch_add(&g_game_frames, 1, __ATOMIC_RELAXED);
    if (!framepace_on()) {
        g_frame_ratio = VF(float, vfr, VFR_RATIO);
        touch_cam_frame(VF(float, vfr, VFR_RATIO));
        return;
    }
    static int log_every = -1;
    if (log_every < 0) log_every = env_int("LARECOMP_LOG_FRAMEPACE", 0);
    uint64_t now = plat_now_ns();
    double s = g_vfr_last_t && now > g_vfr_last_t ? (now - g_vfr_last_t) / 1e9 : 1.0 / 30;
    g_vfr_last_t = now;
    float ratio;
    bool paused = paused_now();
    if (paused) {
        // paused (it updates twice a frame): the frame's length between presents, nothing owed
        ratio = g_step;
        g_vfr_real = g_vfr_given = 0;
        g_vfr_last_target = -1;
    } else {
        if (s > 0.25) s = 0.25;  // (a load: not owed)
        double period = framepace_period_ns() / 1e9;
        int target = framepace_target();
        if (target != g_vfr_last_target) g_vfr_smooth = period, g_vfr_last_step = 0;  // (a new pace: start from it)
        g_vfr_last_target = target;
        // Frame rate changed in the menu: the interval goes to the new one at once - its average took dozens of frames,
        // the frame loop's interval (nvn/objects.c, following this one) and the clock's ratio not matching meanwhile,
        // and Link sank into the ground going from 20 to 30 fps (2026-11-02)
        if (fps_mode_now() != g_vfr_last_mode) {
            if (g_vfr_last_mode >= 0) g_vfr_slow = period * 30;
            g_vfr_last_mode = fps_mode_now();
        }
        g_vfr_smooth += (s - g_vfr_smooth) * 0.05;
        g_vfr_real += s;
        // The step changes slowly: the game reads some deltas a frame late, and a step that jumps between frames
        // moves the camera and Link apart. One period once the presents have kept the pace for half a second, else
        // the average of ~20 frames; plus a fiftieth of what is owed; and at most 3% away from the last step.
        double step = (g_grid_streak >= 30 ? period : g_vfr_smooth) + (g_vfr_real - g_vfr_given) * 0.02;
        if (g_vfr_last_step > 0 && step > g_vfr_last_step * 1.03) step = g_vfr_last_step * 1.03;
        if (g_vfr_last_step > 0 && step < g_vfr_last_step * 0.97) step = g_vfr_last_step * 0.97;
        if (step < 1.0 / FPS_CEILING) step = 1.0 / FPS_CEILING;
        if (step > 0.05) step = 0.05;
        g_vfr_last_step = step;
        ratio = (float)(step * 30);
    }
    bool held = VF(uint8_t, vfr, VFR_OVERRIDE) && ratio > 1;  // (stage loading: the game asks for single steps)
    if (held) ratio = 1;
    if (!paused) {
        g_vfr_given += ratio / 30.0;
        if (held || fabs(g_vfr_real - g_vfr_given) > 0.25) g_vfr_real = g_vfr_given;  // (nothing owed for a deliberate slow down)
    }
    // The interval switches some of the game's code between its 60 fps and 30 fps ways: only on a lasting change of
    // the frame rate, never back and forth from one frame to the next.
    g_vfr_slow += (ratio - g_vfr_slow) * 0.05;
    uint32_t iv = g_vfr_iv;
    // (Frame rate 40 / 45: the game's 60 fps way, interval 1, whatever the ratio - at 40 (0.75) the rule below kept 2
    // while the frame loop ran at 1 (nvn/objects.c), the mismatch that sank Link at 20 fps)
    extern double vk_frame_work_ms(void);
    static int no_escape = -1;
    if (no_escape < 0) no_escape = env_int("LARECOMP_NO_INTERVAL_ESCAPE", 0);
    double w = no_escape ? -1 : vk_frame_work_ms();
    // Into 20 fps only when the frames themselves are slow: a hitch's frames (a menu closing, a save, shaders compiling;
    // over 100 ms, left out of the work) pushed the average over 1.3 while the work still fit 30 fps' 33 ms, and the
    // game spent the next ~15 s at 20 (#374 #439 #433, POCO F7).
    static int old_rules = -1;  // (LARECOMP_INTERVAL_OLD=1: 0.4.3's - no hitch check, no tries at 30; a test)
    if (old_rules < 0) old_rules = env_int("LARECOMP_INTERVAL_OLD", 0);
    bool hitch_only = !old_rules && w > 0 && w < 30.0;
    if (framepace_is_between_mode()) iv = 1, g_vfr_slow = ratio;
    else if (iv == 1 && g_vfr_slow > 0.85) iv = 2;
    else if (iv == 2 && g_vfr_slow < 0.7) iv = 1;
    else if (iv == 2 && g_vfr_slow > 1.3 && !hitch_only) iv = 3;
    else if (iv == 3 && g_vfr_slow < 1.15) iv = 2;
    {   // Back from a slower interval once the work fits the faster one for 2 s. At interval 3 the game presents every
        // third refresh, so its ratio stays ~1.5 however light the frames get (at 2 in the 60 fps mode, 1): the rules
        // above never let it go, and a hitch (a save, a menu, a load) left the game at 20 fps (or 30) for good (#339
        // #374). Not in the 20 fps mode. LARECOMP_NO_INTERVAL_ESCAPE=1: as before.
        bool can = (iv == 3 && fps_mode_now() != 3 && w > 0 && w < 26.0) ||
                   (iv == 2 && (fps_mode_now() == 2 || fps_mode_now() == 5) && w > 0 && w < 13.0);
        g_vfr_fits = can ? g_vfr_fits + 1 : 0;
        if (g_vfr_fits > 60) iv--, g_vfr_slow = iv == 1 ? 0.5f : 1.0f, g_vfr_fits = 0;
    }
    {   // ... and a try at 30 fps every few seconds at 20: there the GPU has room, its governor lowers the clock until
        // the frame fills it, and the work measured at 20 (27-40 ms) never fell under the 26 above although at 30 the
        // same frames fit (#374: ~15 s at 20 after each menu). A try that falls back within 5 s doubles the wait (4 s
        // up to 32 s); 10 s kept at 30 brings it back to 4.
        if (iv == 3 && g_vfr_iv != 3) g_vfr_at3_since = now;
        if (iv == 3 && g_vfr_tried_at && now - g_vfr_tried_at < 5000000000ull && g_vfr_iv == 2) {
            if (g_vfr_wait_ns < 32000000000ull) g_vfr_wait_ns *= 2;
            g_vfr_tried_at = 0;
        }
        if (iv == 2 && g_vfr_tried_at && now - g_vfr_tried_at > 10000000000ull) g_vfr_wait_ns = 4000000000ull, g_vfr_tried_at = 0;
        if (iv == 3 && g_vfr_iv == 3 && fps_mode_now() != 3 && !no_escape && !old_rules && g_vfr_at3_since &&
            now - g_vfr_at3_since > g_vfr_wait_ns && w > 0 && w < 45.0) {
            char clk[48] = "";
#ifdef __ANDROID__
            {   // (the GPU's clock and cap there, when the system lets the app read them: platform/android.c)
                extern void plat_gpu_clock_mhz(int *now_mhz, int *cap_mhz);
                int g, cap;
                plat_gpu_clock_mhz(&g, &cap);
                if (g > 0) snprintf(clk, sizeof clk, ", GPU %d MHz (cap %d)", g, cap);
            }
#endif
            LOG("[framepace] 20 fps for %.0f s, work %.1f ms%s: trying 30 again\n", (now - g_vfr_at3_since) / 1e9, w, clk);
            iv = 2, g_vfr_slow = 1.0f, g_vfr_tried_at = now, g_vfr_at3_since = 0;
        }
    }
    {   // (2026-12-12, #678) No change of interval inside an event (1.8.2 / 1.9.0): two players' game stopped in Master
        // Kohga's dialogue with the interval going 2 -> 3 -> 2 dozens of times (20 fps, a try at 30, back to 20); a third
        // went through on the AnTuTu-named APK, faster, with two changes. The event keeps the interval it began with
        // (frames slower than it: slow motion there, as at a fixed 30). LARECOMP_EVENT_INTERVAL_FREE=1: as before.
        static int free_iv = -1;
        static bool told;
        if (free_iv < 0) free_iv = env_int("LARECOMP_EVENT_INTERVAL_FREE", 0);
        bool ev = !free_iv && g_game_version >= 182 && !framepace_is_between_mode() && g_vfr_iv && framepace_in_event();
        if (ev && iv != g_vfr_iv) {
            if (!told) LOG("[framepace] in an event: the interval stays %u (not %u) until it ends\n", g_vfr_iv, iv);
            told = true;
            iv = g_vfr_iv;
        }
        if (!ev) told = false;
    }
    VF(float, vfr, VFR_RATIO) = ratio;
    VF(float, vfr, VFR_NEW_RATIO) = ratio;
    if (!paused) g_frame_ratio = ratio;  // (the high frame rate fixes above)
    touch_cam_frame(ratio);
    VF(uint32_t, vfr, VFR_INTERVAL) = iv;
    VF(uint8_t, vfr, VFR_CHANGED) = g_vfr_last_iv && iv != g_vfr_last_iv;
    g_vfr_last_iv = g_vfr_iv = iv;
    uint32_t ratio_bits = 0;
    memcpy(&ratio_bits, &ratio, 4);
    __atomic_store_n(&g_vfr_ratio_bits, ratio_bits, __ATOMIC_RELAXED);
    __atomic_store_n(&g_vfr_addr, vfr, __ATOMIC_RELAXED);
    if (log_every > 0 && g_vfr_nframe++ % (uint64_t)log_every == 0) {
        // (and the high frame rate fixes: the GUI speed and the solver's microsteps given (the game's), the physics
        // world steps since the last line and how many of them completed a console frame)
        uint32_t ps = __atomic_exchange_n(&g_phys_steps, 0, __ATOMIC_RELAXED);
        uint32_t pt = __atomic_exchange_n(&g_phys_ticks, 0, __ATOMIC_RELAXED);
        LOG("[framepace] target %d fps, %.2f ms since the last update (avg %.2f), ratio %.3f, interval %u, owed "
            "%.2f ms%s%s; gui %.3f (game %.3f), solver %.2f (game %.2f), phys %u/%u steps\n", framepace_target(),
            s * 1e3, g_vfr_smooth * 1e3, ratio, iv, (g_vfr_real - g_vfr_given) * 1e3, paused ? ", paused" : "",
            g_movie_playing > 0 ? ", movie" : "", g_gui_given, g_gui_game, g_solver_given, g_solver_game, pt, ps);
    }
}
