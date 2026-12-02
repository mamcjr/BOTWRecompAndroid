// SPDX-License-Identifier: MIT
// Include after the host's option_rows.h; the host supplies grouping and persistence.
#pragma once
#define LSFG_HUD_LABEL "Separate HUD"
#define LSFG_HUD_DESCRIPTION "Generate frames for the game scene only, then overlay the original HUD. If separation is unavailable, show the original frame."
#define LSFG_HUD_DEFAULT false
static inline bool lsfg_hud_menu(bool *enabled) {
    return opt_toggle(LSFG_HUD_LABEL, enabled, LSFG_HUD_DEFAULT, LSFG_HUD_DESCRIPTION);
}
