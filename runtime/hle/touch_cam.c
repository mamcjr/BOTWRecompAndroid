// The camera turned by a finger's travel on the screen (Controls > Direct camera): so many degrees for so many pixels,
// no dead zone, no top speed, no acceleration, and it stops with the finger - the pitch limits, the collision and each
// camera's own behaviour stay the game's. From SavageWindRecomp's mouse camera (MIT, runtime/hle/input.c and
// tools/patches.py _cam_*), which found how the game's cameras take their input:
//   - Every camera (the AI actions of GameRomCamera: CameraChase, CameraAiming, CameraHorse...) reads the right stick
//     through one function (1.9.0 0x7000d57fe0, 1.8.2 0x7000c44d10): a dead zone, the tilt squared (v |v|), kept in
//     the unit circle. rt_cam_stick answers it while a finger has the camera.
//   - They turn by that x their speeds x the frame's length (VFR). So the answer is the finger's degrees in the frame
//     over the turn a full tilt makes in it: CAM_DEG_PER_TILT per 30th of a second, CameraChase's yaw at the game's
//     default camera speed (1.6 x 1.78 x its lngStickScale, 1). Any frame rate turns the same.
//   - The yaw turns CAM_YAW_PER_PITCH times as fast as the pitch for a stick; the chase-like cameras square the pitch
//     once more (rt_cam_pitch leaves it out for the finger) and the bow's and a held item's scale it differently from
//     the yaw (rt_cam_pitch_scale). The finger's two axes turn alike.
//   - The game's Camera X-axis / Y-axis options (Inverted) are applied on the way to the stick, which the finger goes
//     around: rt_cam_reverse is told them, the finger's motion turns around alike.
//   - The game's Camera speed option (0.8 to 2.4, 1.6 by default; 1.9.0 0x7000d59c60) is told to rt_cam_speed and taken
//     out: the finger has its own sensitivity, and the same one whatever that option is (2026-11-30, the POCO with the
//     option at its fastest: every swipe turned exactly 1.5 times what was asked).
// Each camera's own speed stays (the bow's 0.7, its zoom's, the scope's).
// The hooks: tools/patches.py (Recompiled) and runtime/native.c (Native); 1.8.2 and 1.9.0. Everything else that reads
// the right stick still gets the drag's tilt (ui/touch_controls.mm drag_frame): the map, the menus, the rune wheel,
// and the cameras too wherever the hooks aren't there (touch_cam_live).
// LARECOMP_TOUCH_CAM=0 / 1 over the setting; LARECOMP_LOG_TOUCH_CAM=<n> logs n game frames with a finger on the camera,
// or the drag's tilt, and the second after (the motion, the camera reads, the camera's angles before it).
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifndef TOUCH_CAM_TEST  // (tools/test_touch_cam.c brings its own)
#include "../hle.h"
#include "../platform.h"
#include "../rt.h"
#include "../settings.h"
#endif
#include "../touch_cam.h"

#define CAM_YAW_PER_PITCH 1.78
#define CAM_SPEED 1.6f
#define CAM_DEG_PER_TILT (CAM_SPEED * CAM_YAW_PER_PITCH)
// (CameraChase's pitch, unsquared, turns 2.0892 degrees a 30th of a second for 1; SavageWind's measurement)
#define CAM_PITCH_LINEAR ((float)(CAM_DEG_PER_TILT / (2.0892 * CAM_YAW_PER_PITCH)))
#define LIVE_NS 250000000ull
// The stick goes on being ignored a moment after the finger lets go: the game still has the tilt of its last drag
#define LINGER_NS 150000000ull
// A turn no camera took (game frames that read no camera input) is kept this many frames, then dropped
#define CARRY_FRAMES 3

static _Atomic int64_t moved[2];     // the fingers' turn since the last game frame, 1e-6 degrees (yaw, pitch)
static _Atomic bool held;            // a finger drives the camera
static _Atomic uint64_t let_go_ns;   // since when none does
static _Atomic uint64_t read_ns;     // the last camera input read through the hook
static _Atomic uint64_t aim_ns;      // the last time an aiming camera ran (rt_cam_pitch_scale)
static _Atomic uint32_t reads;       // ... how many since the last game frame
static _Atomic bool mine;            // the finger gives this frame's camera input ...
static _Atomic float in_x, in_y;     // ... this one
static _Atomic float speed = CAM_SPEED;  // the game's Camera speed option, as the cameras took it last
static _Atomic int reversed;         // the game's Camera X-axis / Y-axis options: Inverted (bits 0 / 1)

bool touch_cam_supported(void) { return !g_game_version || g_game_version == 182 || g_game_version == 190; }

static bool on(void) {
    static int env = -2;
    if (env == -2) env = getenv("LARECOMP_TOUCH_CAM") ? atoi(getenv("LARECOMP_TOUCH_CAM")) != 0 : -1;
#if defined(__ANDROID__) || defined(TOUCH_CAM_TEST)
    return env >= 0 ? env : g_settings.touch_cam_direct;
#else
    return env > 0;
#endif
}

bool touch_cam_live(void) {
    uint64_t t = read_ns, now = plat_now_ns();
    return on() && t && (now <= t || now - t < LIVE_NS);
}

bool touch_cam_aiming(void) {
    uint64_t t = aim_ns, now = plat_now_ns();
    return t && (now <= t || now - t < LIVE_NS);
}

void touch_cam_move(float yaw, float pitch) {
    if (!isfinite(yaw) || !isfinite(pitch)) return;
    atomic_fetch_add(&moved[0], llround((double)yaw * 1e6));
    atomic_fetch_add(&moved[1], llround((double)pitch * 1e6));
}

void touch_cam_hold(bool down) {
    if (atomic_exchange(&held, down) && !down) let_go_ns = plat_now_ns();
}

void touch_cam_reset(void) {
    touch_cam_hold(false);
    moved[0] = moved[1] = 0;
}

// (the log, 1.9.0: hle/benchmark.c's camera) where the camera looks, degrees
static bool log_angles(double *yaw, double *pitch) {
#define OK_PTR(p) ((p) >= GUEST_LO && (p) + 0x1000 < GUEST_HI && !((p) & 7))
    if (g_game_version != 190) return false;
    uint64_t m = *(volatile uint64_t *)(uintptr_t)(0x1e39d10ull + GUEST_LO);
    if (!OK_PTR(m)) return false;
    uint64_t b = m + 0x28 + 0xd0;
    uint32_t i = *(volatile uint32_t *)(uintptr_t)(b + 0xc);
    if (i == 0xffffffffu) return false;
    uint64_t c = *(volatile uint64_t *)(uintptr_t)(i < 2 ? b + 0x10 + 8 * (uint64_t)i : b + 0x10);
    if (!OK_PTR(c)) return false;
    float f[6];
    memcpy(f, (const void *)(uintptr_t)(c + 0x38), sizeof f);
    double d[3] = {f[3] - f[0], f[4] - f[1], f[5] - f[2]}, l = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 1e-4)) return false;
    *yaw = atan2(d[0], d[2]) * 180 / M_PI, *pitch = asin(d[1] / l) * 180 / M_PI;
    return true;
}

void touch_cam_frame(float ratio) {
    static double owed[2];
    static int age;  // (game frames the turn owed has waited for a camera)
    uint32_t r = atomic_exchange(&reads, 0);
    if (r || age >= CARRY_FRAMES) owed[0] = owed[1] = 0, age = 0;
    double now[2];
    for (int i = 0; i < 2; i++) {
        now[i] = (double)atomic_exchange(&moved[i], 0) / 1e6;
        owed[i] += now[i];
    }
    if (!on()) owed[0] = owed[1] = 0;
    bool any = owed[0] != 0 || owed[1] != 0, finger = held;
    age = any ? age + 1 : 0;
    uint64_t t = plat_now_ns(), lg = let_go_ns;
    bool own = on() && (finger || any || (lg && t - lg < LINGER_NS));
    if (own) {
        double k = 1 / (CAM_DEG_PER_TILT * (ratio > 0.05f ? ratio : 0.05f)) * (CAM_SPEED / speed);
        in_x = (float)(owed[0] * k);
        in_y = (float)(owed[1] * k * CAM_YAW_PER_PITCH);
    }
    mine = own;
    static int left = -1;
    if (left < 0) left = getenv("LARECOMP_LOG_TOUCH_CAM") ? atoi(getenv("LARECOMP_LOG_TOUCH_CAM")) : 0;
    if (left > 0) {
#ifdef __ANDROID__
        extern _Atomic int32_t g_touch_rx, g_touch_ry;  // (ui/touch_controls.mm: the drag's tilt, with the direct camera off)
        finger = finger || g_touch_rx || g_touch_ry;
#endif
        static uint64_t finger_t;
        if (finger || any) finger_t = t;
        if (!finger_t || t - finger_t > 1000000000ull) return;
        double yaw = 0, pitch = 0;
        bool a = log_angles(&yaw, &pitch);
        left--;
        LOG("[touch_cam] t %.1f finger %d moved %.4f %.4f ratio %.4f reads %u own %d yaw %.4f pitch %.4f aim %d%s\n", t / 1e6,
            finger, now[0], now[1], ratio, r, own, yaw, pitch, touch_cam_aiming(), a ? "" : " (no camera)");
    }
}

// ---- the hooks (tools/patches.py _cam_*; runtime/native.c)

// The cameras' stick input (two floats at out): 1 when the finger gives it, 0: the stick's
int rt_cam_stick(uint64_t out) {
    read_ns = plat_now_ns();
    atomic_fetch_add(&reads, 1);
    if (!mine) return 0;
    float *v = (float *)(uintptr_t)out;
    int rev = reversed;
    v[0] = rev & 1 ? -in_x : in_x, v[1] = rev & 2 ? -in_y : in_y;
    return 1;
}

// The game's Camera X-axis (0) / Y-axis (1) option is Inverted, read every frame
void rt_cam_reverse(int axis, int inverted) {
    if (inverted) atomic_fetch_or(&reversed, 1 << axis);
    else atomic_fetch_and(&reversed, ~(1 << axis));
}

// The game's Camera speed option, each time a camera takes it
void rt_cam_speed(float s) {
    if (s > 0.1f && s < 10) speed = s;  // (not NaN)
}

// The chase-like cameras' pitch input, to be squared (0) or, the finger's, scaled (1)
int rt_cam_pitch(float *y) {
    if (!mine) return 0;
    *y *= CAM_PITCH_LINEAR;
    return 1;
}

// The aiming cameras' scale for the pitch (float bits): their latStickScale or, for the finger, their lngStickScale
uint32_t rt_cam_pitch_scale(uint32_t lat, uint32_t lng) {
    aim_ns = plat_now_ns();
    return mine ? lng : lat;
}
