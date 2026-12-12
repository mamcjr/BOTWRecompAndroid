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
    if (on < 0) {
        if (g_game_version >= 182) on = env_int("LARECOMP_FRAMEPACE", 1) != 0;
        else on = g_game_version == 160 && env_int("LARECOMP_FRAMEPACE", 0) != 0;  // (1.6.0: only when asked for)
    }
    return on;
}

// ------------------------------------------------------------------ the frame rate
// The menus: the game is paused (pause menu, map), or the title screen's menu is up (screen 1 in the UI screen
// manager [0x7001c05d88]: +0x28 count, +0x30 screens by id).
static bool in_menu(void) {
    if (!KNOWN_GLOBALS) return false;
    if (*(uint32_t *)(uintptr_t)PAUSE_STATE) return true;
    uint64_t mgr = *(uint64_t *)(uintptr_t)*(uint64_t *)(uintptr_t)UI_SCREENS;
    return mgr && VF(uint32_t, mgr, 0x28) > 1 && VF(uint64_t, mgr, 0x30) &&
           *(uint64_t *)(uintptr_t)(VF(uint64_t, mgr, 0x30) + 8);
}

// (widescreen.c: the HUD stays in place in the menus)
bool framepace_in_menu(void) { return g_game_version >= 182 && in_menu(); }

// The menu flag is only the UI screen stack (not the pause state): the title's menu, or a screen the game puts over the
// world (an item pickup's popup, #620) - widescreen_in_menu tells them apart by the world being drawn.
bool framepace_menu_screens_only(void) { return g_game_version >= 182 && !*(uint32_t *)(uintptr_t)PAUSE_STATE && in_menu(); }

// (widescreen.c) the title screen's menu is up - screen 1 in the UI screen manager, as in_menu - and the game isn't paused
bool framepace_on_title(void) {
    if (g_game_version < 182) return false;
    uint64_t holder = *(uint64_t *)(uintptr_t)UI_SCREENS;
    uint64_t mgr = holder ? *(uint64_t *)(uintptr_t)holder : 0;
    bool on = mgr && !*(uint32_t *)(uintptr_t)PAUSE_STATE && VF(uint32_t, mgr, 0x28) > 1 && VF(uint64_t, mgr, 0x30) &&
              *(uint64_t *)(uintptr_t)(VF(uint64_t, mgr, 0x30) + 8);
    static int last = -1;
    if (getenv("LARECOMP_LOG_TITLE") && on != last) {
        last = on;
        LOG("[framepace] title screen %d (screens %u, menu %d)\n", on, mgr ? VF(uint32_t, mgr, 0x28) : 0, in_menu());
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

bool framepace_in_event(void) { return g_game_version >= 182 && in_event(); }  // (hle/benchmark.c)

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
static volatile int g_thermal_hot;  // (1: capped now - 120 fps: to 60; 2: to 30)
static int thermal_cap_on(void) {
    static int env = -2;
    if (env == -2) env = getenv("LARECOMP_THERMAL_CAP") ? atoi(getenv("LARECOMP_THERMAL_CAP")) != 0 : -1;
    return env >= 0 ? env : g_settings.thermal_cap;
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
        if (!g_thermal_hot) {
            g_thermal_hot = 1, still = 0;
            LOG("[framepace] the phone is too hot (thermal status %d, headroom %.2f): %d fps until it cools%s\n", thermal,
                headroom, g_settings.fps_mode == 5 ? 60 : 30, thermal_cap_on() ? "" : " (cap off in the settings: not applied)");
        } else if (g_thermal_hot == 1 && ++still >= 60) {
            g_thermal_hot = 2;
            if (g_settings.fps_mode == 5)
                LOG("[framepace] still too hot at 60 (thermal status %d, headroom %.2f): 30 fps until it cools\n", thermal, headroom);
        }
    } else if (cold && g_thermal_hot && ++cool >= 30) {
        g_thermal_hot = 0, cool = 0, still = 0;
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
    static float hz = -1;
    static uint64_t next;
    if (hz <= 0) {  // (0: not known yet - asked again a second later; a rate once known stays)
        uint64_t now = plat_now_ns();
        if (now >= next) {
            extern float plat_max_refresh_hz(void);
            next = now + 1000000000ull;
            hz = plat_max_refresh_hz();
            if (hz > 0) LOG("[framepace] the screen offers up to %.0f Hz: 120 fps %s\n", hz, hz >= 110 ? "offered" : "not offered");
        }
    }
    return hz >= 110;
#else
    return true;
#endif
}
int fps_mode_now(void) {
    int m = g_settings.fps_mode;
    if (m == 5 && !framepace_120_ok()) m = 2;
    if (g_thermal_hot && (m == 2 || m == 4 || m == 5) && thermal_cap_on()) return m == 5 && g_thermal_hot == 1 ? 2 : 1;
    return m;
}
int fps_mode_fps(void) {
    extern int vk_between_fps(void);
    int m = fps_mode_now();
    return m == 1 ? 30 : m == 3 ? 20 : m == 4 ? vk_between_fps() : m == 5 ? 120 : 60;
}
bool framepace_thermal_capped(void) {
    int m = g_settings.fps_mode;
    return g_thermal_hot && thermal_cap_on() && (m == 2 || m == 4 || m == 5);
}

int framepace_target(void) {
    static int forced = -2, movie = -2, menu = -2, event = -2;
    if (forced == -2) forced = env_int("LARECOMP_FPS", -1);
    if (movie == -2) movie = env_int("LARECOMP_MOVIE_FPS", 30);
    if (menu == -2) menu = env_int("LARECOMP_MENU_FPS", 30);
    if (event == -2) event = env_int("LARECOMP_EVENT_FPS", -1);  // (-1: the setting - Cutscenes at 60 fps, else 30)
    // (Video > Frame rate: 20, 30, 40 / 45, 60, 120; Auto is 60 here - the clock follows whatever the frames really take.
    // 40 / 45: whichever the screen shows evenly, vulkan/device.c vk_between_fps - the game in its 60 fps way)
    // (120: framepace_120_ok)
    int fps = forced >= 0 ? forced : fps_mode_fps();
    if (movie > 0 && __atomic_load_n(&g_movie_playing, __ATOMIC_RELAXED) > 0 && (fps == 0 || fps > movie)) fps = movie;
    if (menu > 0 && (fps == 0 || fps > menu) && in_menu()) fps = menu;
    int ev = event >= 0 ? event : g_settings.event_fps_unlock ? 0 : 30;
    if (ev > 0 && (fps == 0 || fps > ev) && in_event()) fps = ev;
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
static int g_grid_streak;  // presents in a row that kept the pace

void framepace_presented(uint64_t t, bool on_grid) {
    if (!framepace_on()) return;
    static uint64_t prev;
    static double smooth;
    double s = prev && t > prev ? (t - prev) / 1e9 : 1.0 / 30;
    prev = t;
    if (s > 0.25) s = 0.25;
    smooth = smooth > 0 ? smooth + (s - smooth) * 0.25 : s;
    float step = (float)((on_grid ? s : smooth) * 30);
    g_step = step < 0.1f ? 0.1f : step > 1.5f ? 1.5f : step;
    g_grid_streak = on_grid ? g_grid_streak + 1 : 0;
    static int fixed = -1;
    if (fixed < 0) fixed = env_int("LARECOMP_NO_CONTROLLER_STEP", 0);
    if (!fixed && KNOWN_GLOBALS) *(float *)(uintptr_t)CONTROLLER_STEP = g_step;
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
uint32_t framepace_interval(void) { return g_vfr_iv; }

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
    if (!framepace_on()) { touch_cam_frame(VF(float, vfr, VFR_RATIO)); return; }
    static uint64_t last_t;
    static double real, given;  // seconds of real time and of game time handed out (only their gap matters)
    static double smooth;       // seconds between updates, averaged over about 20
    static double last_step;    // the step handed out last, seconds (0: none yet)
    static int last_target = -1;
    static double slow = 1;     // the step in console frames, averaged over about 20 (the interval follows it)
    static uint32_t last_iv;
    static int log_every = -1;
    static uint64_t nframe;
    if (log_every < 0) log_every = env_int("LARECOMP_LOG_FRAMEPACE", 0);
    uint64_t now = plat_now_ns();
    double s = last_t && now > last_t ? (now - last_t) / 1e9 : 1.0 / 30;
    last_t = now;
    float ratio;
    bool paused = paused_now();
    if (paused) {
        // paused (it updates twice a frame): the frame's length between presents, nothing owed
        ratio = g_step;
        real = given = 0;
        last_target = -1;
    } else {
        if (s > 0.25) s = 0.25;  // (a load: not owed)
        double period = framepace_period_ns() / 1e9;
        int target = framepace_target();
        if (target != last_target) smooth = period, last_step = 0;  // (a new pace: start from it)
        last_target = target;
        // Frame rate changed in the menu: the interval goes to the new one at once - its average took dozens of frames,
        // the frame loop's interval (nvn/objects.c, following this one) and the clock's ratio not matching meanwhile,
        // and Link sank into the ground going from 20 to 30 fps (2026-11-02)
        static int last_mode = -1;
        if (fps_mode_now() != last_mode) {
            if (last_mode >= 0) slow = period * 30;
            last_mode = fps_mode_now();
        }
        smooth += (s - smooth) * 0.05;
        real += s;
        // The step changes slowly: the game reads some deltas a frame late, and a step that jumps between frames
        // moves the camera and Link apart. One period once the presents have kept the pace for half a second, else
        // the average of ~20 frames; plus a fiftieth of what is owed; and at most 3% away from the last step.
        double step = (g_grid_streak >= 30 ? period : smooth) + (real - given) * 0.02;
        if (last_step > 0 && step > last_step * 1.03) step = last_step * 1.03;
        if (last_step > 0 && step < last_step * 0.97) step = last_step * 0.97;
        if (step < 1.0 / FPS_CEILING) step = 1.0 / FPS_CEILING;
        if (step > 0.05) step = 0.05;
        last_step = step;
        ratio = (float)(step * 30);
    }
    bool held = VF(uint8_t, vfr, VFR_OVERRIDE) && ratio > 1;  // (stage loading: the game asks for single steps)
    if (held) ratio = 1;
    if (!paused) {
        given += ratio / 30.0;
        if (held || fabs(real - given) > 0.25) real = given;  // (nothing owed for a deliberate slow down)
    }
    // The interval switches some of the game's code between its 60 fps and 30 fps ways: only on a lasting change of
    // the frame rate, never back and forth from one frame to the next.
    slow += (ratio - slow) * 0.05;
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
    if (fps_mode_now() == 4) iv = 1, slow = ratio;
    else if (iv == 1 && slow > 0.85) iv = 2;
    else if (iv == 2 && slow < 0.7) iv = 1;
    else if (iv == 2 && slow > 1.3 && !hitch_only) iv = 3;
    else if (iv == 3 && slow < 1.15) iv = 2;
    {   // Back from a slower interval once the work fits the faster one for 2 s. At interval 3 the game presents every
        // third refresh, so its ratio stays ~1.5 however light the frames get (at 2 in the 60 fps mode, 1): the rules
        // above never let it go, and a hitch (a save, a menu, a load) left the game at 20 fps (or 30) for good (#339
        // #374). Not in the 20 fps mode. LARECOMP_NO_INTERVAL_ESCAPE=1: as before.
        static int fits;
        bool can = (iv == 3 && fps_mode_now() != 3 && w > 0 && w < 26.0) ||
                   (iv == 2 && (fps_mode_now() == 2 || fps_mode_now() == 5) && w > 0 && w < 13.0);
        fits = can ? fits + 1 : 0;
        if (fits > 60) iv--, slow = iv == 1 ? 0.5f : 1.0f, fits = 0;
    }
    {   // ... and a try at 30 fps every few seconds at 20: there the GPU has room, its governor lowers the clock until
        // the frame fills it, and the work measured at 20 (27-40 ms) never fell under the 26 above although at 30 the
        // same frames fit (#374: ~15 s at 20 after each menu). A try that falls back within 5 s doubles the wait (4 s
        // up to 32 s); 10 s kept at 30 brings it back to 4.
        static uint64_t at3_since, tried_at, wait_ns = 4000000000ull;
        if (iv == 3 && g_vfr_iv != 3) at3_since = now;
        if (iv == 3 && tried_at && now - tried_at < 5000000000ull && g_vfr_iv == 2) {
            if (wait_ns < 32000000000ull) wait_ns *= 2;
            tried_at = 0;
        }
        if (iv == 2 && tried_at && now - tried_at > 10000000000ull) wait_ns = 4000000000ull, tried_at = 0;
        if (iv == 3 && g_vfr_iv == 3 && fps_mode_now() != 3 && !no_escape && !old_rules && at3_since &&
            now - at3_since > wait_ns && w > 0 && w < 45.0) {
            char clk[48] = "";
#ifdef __ANDROID__
            {   // (the GPU's clock and cap there, when the system lets the app read them: platform/android.c)
                extern void plat_gpu_clock_mhz(int *now_mhz, int *cap_mhz);
                int g, cap;
                plat_gpu_clock_mhz(&g, &cap);
                if (g > 0) snprintf(clk, sizeof clk, ", GPU %d MHz (cap %d)", g, cap);
            }
#endif
            LOG("[framepace] 20 fps for %.0f s, work %.1f ms%s: trying 30 again\n", (now - at3_since) / 1e9, w, clk);
            iv = 2, slow = 1.0f, tried_at = now, at3_since = 0;
        }
    }
    {   // (2026-12-12, #678) No change of interval inside an event (1.8.2 / 1.9.0): two players' game stopped in Master
        // Kohga's dialogue with the interval going 2 -> 3 -> 2 dozens of times (20 fps, a try at 30, back to 20); a third
        // went through on the AnTuTu-named APK, faster, with two changes. The event keeps the interval it began with
        // (frames slower than it: slow motion there, as at a fixed 30). LARECOMP_EVENT_INTERVAL_FREE=1: as before.
        static int free_iv = -1;
        static bool told;
        if (free_iv < 0) free_iv = env_int("LARECOMP_EVENT_INTERVAL_FREE", 0);
        bool ev = !free_iv && g_game_version >= 182 && fps_mode_now() != 4 && g_vfr_iv && in_event();
        if (ev && iv != g_vfr_iv) {
            if (!told) LOG("[framepace] in an event: the interval stays %u (not %u) until it ends\n", g_vfr_iv, iv);
            told = true;
            iv = g_vfr_iv;
        }
        if (!ev) told = false;
    }
    VF(float, vfr, VFR_RATIO) = ratio;
    VF(float, vfr, VFR_NEW_RATIO) = ratio;
    touch_cam_frame(ratio);
    VF(uint32_t, vfr, VFR_INTERVAL) = iv;
    VF(uint8_t, vfr, VFR_CHANGED) = last_iv && iv != last_iv;
    last_iv = g_vfr_iv = iv;
    if (log_every > 0 && nframe++ % (uint64_t)log_every == 0)
        LOG("[framepace] target %d fps, %.2f ms since the last update (avg %.2f), ratio %.3f, interval %u, owed "
            "%.2f ms%s%s\n", framepace_target(), s * 1e3, smooth * 1e3, ratio, iv, (real - given) * 1e3,
            paused ? ", paused" : "", g_movie_playing > 0 ? ", movie" : "");
}
