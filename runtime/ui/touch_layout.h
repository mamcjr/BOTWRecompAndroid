// The on-screen controls' unit, in pixels (ui/touch_controls.mm: their sizes and gaps are hundredths of it): the UI's
// height unit (ui_span.h), so upright with Video > Portrait both layouts fit across the window; their saved places
// (shares of the window) don't change.
#pragma once

#include "ui_span.h"

static inline float touch_layout_span(float w, float h, bool portrait) { return ui_span(w, h, portrait); }
