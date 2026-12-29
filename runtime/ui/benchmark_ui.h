// The benchmark's interface (benchmark_ui.mm; runtime/benchmark.h runs it): used by the menu and the start screen. Android.
#pragma once

void benchmark_rows(bool in_game);               // on the Video page: Start, and the last report
bool benchmark_page(float scale, bool in_game);  // the report in the Video page's place; false: not open, draw Video
void benchmark_page_open(void);
bool benchmark_page_shown(void);
bool benchmark_returned(void);                   // the start screen: true once when a run just ended (Settings > Video)
void benchmark_overlay_draw(void);               // over the game while it runs (one call an image shown)
void benchmark_back_pressed(void);               // the back button, B, Esc or the menu's own buttons while it runs
