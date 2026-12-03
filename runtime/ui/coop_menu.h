// The menu's Multiplayer (co-op) page (runtime/ui/coop_menu.mm), game version 1.9.0 only. Option rows as the Mods page
// (ui/mods_tab.mm): nickname, marker colour, "Enable co-op" (restarts the game: the co-op actor overlay is built at
// boot), rooms found on the Wi-Fi, join by address / link, create a room, and the lobby once a room runs.
// Hooks (menu.mm): the tab id 11 in tabs_body / settings_page / settings_icon; coop_menu_leave() when the menu closes.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "imgui.h"

// This game version has co-op (1.9.0): the tab is shown only then
bool coop_menu_available(void);
// The page, into the current window (like mods_tab_draw). in_game false: the start screen's Settings - only the options
// (enable, nickname, colour): a room is created or joined from the in-game menu.
void coop_menu_draw(float scale, bool in_game);
// The menu closed (or left the page for good): stops listening for rooms on the Wi-Fi
void coop_menu_leave(void);
void coop_voice_audio_options(void);
#ifdef __ANDROID__
enum CoopVoiceTouchState { VOICE_TOUCH_VISIBLE = 1, VOICE_TOUCH_OPEN = 2, VOICE_TOUCH_ARMED = 4, VOICE_TOUCH_LIVE = 8 };
int coop_voice_touch_state();
void coop_voice_touch_input(int value);  // 1 press, 0 release, -1 cancel
void coop_voice_mic_icon(ImDrawList *dl, ImVec2 center, float scale, ImU32 color, bool crossed);
#endif
// The tab's icon (menu.mm settings_icon): c the centre, r half the size, col, t the line width
void coop_menu_icon(ImDrawList *dl, ImVec2 c, float r, ImU32 col, float t);

// "botwcoop://<ip>[:<port>][/<code>]", or the same without the scheme, or just "<ip>[:<port>]": the parts (the code
// percent-decoded; "" none; port 0: not given). false: not an address.
bool coop_link_parse(const char *text, char *addr, size_t addr_cap, int *port, char *code, size_t code_cap);
// The link for that room (code may be ""): out "botwcoop://192.168.1.4:47000/<code>"
void coop_link_make(const char *addr, int port, const char *code, char *out, size_t cap);
