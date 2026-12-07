// Cheats (the menu's Cheats page, ui/menu.mm): rules the player turns on while playing, 1.9.0 only. They run on co-op's
// game frame (runtime/coop.c, coop_cheats.inc: the game's own thread, Native and Recompiled alike), as plain writes to
// the actors' life - no code patched. Off at every start (not saved), and off while in a co-op room.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { CHEAT_INF_HEALTH, CHEAT_ONE_HIT, CHEAT_COUNT };

bool rt_cheats_available(void);  // the game is 1.9.0 (its code checked once the world is up)
bool rt_cheat_on(int which);
void rt_cheat_set(int which, bool on);

#ifdef __cplusplus
}
#endif
