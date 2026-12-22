// The UI's height unit, in pixels: the window's height. Upright with Video > Portrait (a window taller than wide), the
// height of a 16:9 band as wide as the window instead, so the on-screen controls (ui/touch_controls.mm), the in-game menu
// (ui/menu.mm) and the start screen (ui/launcher.mm) fit across it. In landscape it is the height, Portrait on or off.
#pragma once

static inline float ui_span(float w, float h, bool portrait) { return portrait && w < h ? w * (9.0f / 16.0f) : h; }
