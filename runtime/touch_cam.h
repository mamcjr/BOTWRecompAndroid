// The touch controls' direct camera (runtime/hle/touch_cam.c; the fingers: runtime/ui/touch_controls.mm).
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// This game version has the hooks (1.8.2 and 1.9.0; true before a game is loaded: the settings show its options)
bool touch_cam_supported(void);
// The camera takes the finger's travel itself now: the setting is on and a camera read its input through the hook in
// the last quarter second (game code built without it, a menu, the map: false - the right stick's tilt is what counts)
bool touch_cam_live(void);
// An aiming camera (the bow's, the scope's, a held item's) turned in the last quarter second
bool touch_cam_aiming(void);
// A finger turned the camera this many degrees (right and up positive); counted with the game's next frame
void touch_cam_move(float yaw, float pitch);
// A finger drives the camera (the cameras don't see the stick's own tilt meanwhile), or let go
void touch_cam_hold(bool on);
// Nothing owed and no finger (the touches were cancelled, a menu came up)
void touch_cam_reset(void);
// hle/framepace.c rt_vfr_update, once a game frame: its length in 30 fps frames
void touch_cam_frame(float ratio);

#ifdef __cplusplus
}
#endif
