// runtime/hle/touch_cam.c on its own: a model of the game's camera (the turn it makes of the answer) gets the finger's
// degrees at any frame rate, none lost or doubled; the stick passes through when no finger has the camera.
//   <cc> -O1 -Wall tools/test_touch_cam.c -o /tmp/test_touch_cam -lm && /tmp/test_touch_cam
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// what touch_cam.c takes from the runtime
#define GUEST_LO 0x100000000ull
#define GUEST_HI 0x200000000ull
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
int g_game_version = 190;
static uint64_t now_ns = 1000000000ull;
uint64_t plat_now_ns(void) { return now_ns; }
struct { bool touch_cam_direct; } g_settings = {true};
#define TOUCH_CAM_TEST
#include "../runtime/hle/touch_cam.c"

// The game's CameraChase: yaw 1.6 x 1.78 degrees a 30th of a second for 1, the pitch squared but for the finger
static double yaw, pitch;
static int reads_a_frame = 1;
static void camera(float ratio) {
    float v[2] = {0, 0};
    for (int i = 0; i < reads_a_frame; i++)
        if (!rt_cam_stick((uint64_t)(uintptr_t)v)) v[0] = v[1] = 0;
    if (!reads_a_frame) return;
    yaw += v[0] * CAM_DEG_PER_TILT * ratio;
    float y = v[1];
    if (!rt_cam_pitch(&y)) y = y * fabsf(y);
    pitch += y * 2.0892 * ratio;
}
static void frame(float ratio) {
    now_ns += (uint64_t)(ratio / 30 * 1e9);
    touch_cam_frame(ratio);
    camera(ratio);
}
static void settle(void) { for (int i = 0; i < 12; i++) frame(1); yaw = pitch = 0; }
static void near_(double a, double b, const char *what) {
    if (fabs(a - b) > 1e-3) { printf("FAIL %s: %f, not %f\n", what, a, b); exit(1); }
}

int main(void) {
    // half a screen: 180 degrees, slow or fast, at 20 to 120 fps, the pitch too
    static const float ratio[] = {1.5f, 1.0f, 0.75f, 0.5f, 0.25f};
    for (int r = 0; r < 5; r++)
        for (int ms = 60; ms <= 4000; ms *= 4) {
            settle();
            touch_cam_hold(true);
            int n = (int)ceil(ms / 1000.0 * 30 / ratio[r]);
            for (int i = 0; i < n; i++) {
                touch_cam_move(180.0f / n, 40.0f / n);
                frame(ratio[r]);
            }
            touch_cam_hold(false);
            for (int i = 0; i < 10; i++) frame(ratio[r]);
            near_(yaw, 180, "swipe yaw"), near_(pitch, 40, "swipe pitch");
        }
    // no dead zone: a hundredth of a degree a frame
    settle();
    touch_cam_hold(true);
    for (int i = 0; i < 100; i++) touch_cam_move(0.01f, -0.01f), frame(1);
    near_(yaw, 1, "slow yaw"), near_(pitch, -1, "slow pitch");
    touch_cam_hold(false);
    // two cameras in one frame (a blend) get the same answer, once
    settle();
    reads_a_frame = 2;
    touch_cam_hold(true), touch_cam_move(10, 0);
    frame(1), frame(1), frame(1);
    near_(yaw, 10, "two reads");
    reads_a_frame = 1, touch_cam_hold(false);
    // a frame that read no camera input: kept for the next; a menu's worth of them: dropped
    settle();
    touch_cam_hold(true), touch_cam_move(10, 0);
    reads_a_frame = 0, frame(1);
    reads_a_frame = 1, frame(1), frame(1);
    near_(yaw, 10, "carried");
    settle();
    touch_cam_hold(true), touch_cam_move(10, 0);
    reads_a_frame = 0;
    for (int i = 0; i < 30; i++) frame(1);
    assert(!touch_cam_live());  // (no camera reads: the stick's tilt)
    reads_a_frame = 1;
    for (int i = 0; i < 5; i++) frame(1);
    near_(yaw, 0, "dropped");
    assert(touch_cam_live());
    touch_cam_hold(false);
    // it stops with the finger, and the stick's last tilt doesn't get through for a moment; then the stick is back
    float v[2];
    settle();
    touch_cam_hold(true), touch_cam_move(5, 0), frame(1);
    touch_cam_hold(false), frame(1);
    assert(rt_cam_stick((uint64_t)(uintptr_t)v) && v[0] == 0 && v[1] == 0);
    near_(yaw, 5, "stops");
    for (int i = 0; i < 10; i++) frame(1);
    assert(!rt_cam_stick((uint64_t)(uintptr_t)v));
    // a finger at rest holds the camera still
    touch_cam_hold(true), frame(1);
    assert(rt_cam_stick((uint64_t)(uintptr_t)v) && v[0] == 0 && v[1] == 0);
    touch_cam_hold(false);
    // the game's inverted axes
    settle();
    rt_cam_reverse(0, 1), rt_cam_reverse(1, 1);
    touch_cam_hold(true), touch_cam_move(3, 4), frame(1), frame(1);
    near_(yaw, -3, "inverted x"), near_(pitch, -4, "inverted y");
    rt_cam_reverse(0, 0);
    yaw = pitch = 0;
    touch_cam_move(3, 4), frame(1), frame(1);
    near_(yaw, 3, "x back"), near_(pitch, -4, "y still inverted");
    rt_cam_reverse(1, 0), touch_cam_hold(false);
    // the game's Camera speed option at its fastest: the same turn (its cameras turn 1.5 times as far for the answer)
    settle();
    rt_cam_speed(NAN), rt_cam_speed(2.4f);
    touch_cam_hold(true), touch_cam_move(30, 12), frame(1), frame(1);
    near_(yaw * 1.5, 30, "fast yaw"), near_(pitch * 1.5, 12, "fast pitch");
    rt_cam_speed(1.6f), touch_cam_hold(false);
    // the aiming cameras' pitch scale: the yaw's while the finger aims
    settle();
    assert(rt_cam_pitch_scale(1, 2) == 1);
    touch_cam_hold(true), frame(1);
    assert(rt_cam_pitch_scale(1, 2) == 2);
    touch_cam_hold(false);
    // cancelled touches owe nothing; nonsense is ignored
    settle();
    touch_cam_move(50, 50), touch_cam_move(NAN, 1), touch_cam_reset(), frame(1);
    near_(yaw, 0, "reset");
    // off: the stick, whatever the finger does
    settle();
    g_settings.touch_cam_direct = false;
    touch_cam_hold(true), touch_cam_move(50, 50), frame(1);
    assert(!rt_cam_stick((uint64_t)(uintptr_t)v) && !touch_cam_live());
    near_(yaw, 0, "off");
    g_settings.touch_cam_direct = true;
    touch_cam_hold(false), frame(1);
    near_(yaw, 0, "nothing left over from when it was off");
    g_game_version = 160;
    assert(!touch_cam_supported());
    printf("touch_cam: all ok\n");
    return 0;
}
