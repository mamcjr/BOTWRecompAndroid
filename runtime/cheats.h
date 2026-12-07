// Cheats (the menu's Cheats page, ui/menu.mm): rules the player turns on while playing. They run on co-op's game frame
// (runtime/coop.c, coop_cheats.inc: the game's own thread, Native and Recompiled alike) as plain writes to the game's
// state - no code patched. Off at every start (not saved), and off while in a co-op room. Each cheat names the game
// versions whose addresses it knows (rt_cheat_available); today that is 1.9.0 for all of them.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CHEAT_INF_HEALTH,
    CHEAT_ONE_HIT,
    CHEAT_RUPEES,
    CHEAT_ARROWS,
    CHEAT_DURABILITY,
    CHEAT_FREEZE_TIME,
    CHEAT_CLEAR_WEATHER,
    CHEAT_COUNT
};

typedef struct {
    const char *name;     // the menu's label (English: the i18n tables' key)
    const char *help;     // the line under it
    const char *section;  // the menu section it is listed in
} RtCheatInfo;

const RtCheatInfo *rt_cheat_info(int which);
bool rt_cheat_available(int which);  // known for the game version running
bool rt_cheats_available(void);      // any of them is
bool rt_cheat_on(int which);
void rt_cheat_set(int which, bool on);

#ifdef __cplusplus
}
#endif
