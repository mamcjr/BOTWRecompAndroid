// The on-screen controls' unit, in pixels (ui/touch_controls.mm: their sizes and gaps are hundredths of it): the window's
// height. Upright with Video > Portrait, the height of a 16:9 band as wide as the window instead, so both layouts fit
// across it; their saved places (shares of the window) don't change.
#pragma once

static inline float touch_layout_span(float w, float h, bool portrait) { return portrait && w < h ? w * (9.0f / 16.0f) : h; }
