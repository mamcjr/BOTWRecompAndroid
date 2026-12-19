// BOTW Mobile UI v2.1 (the design package in design/mobile-menu-v2, never shipped itself): the menus' tokens, Karla fonts,
// icons, background and the shared pieces the option rows (option_rows.mm), the menu's frame (menu.mm), the start
// screen's settings (launcher.mm) and the Multiplayer page (coop_menu.mm) are made of.
//
// Measures are the package's logical units (Android dp): ui::k is how many of the target's pixels one is, set once a
// frame by ui::frame_begin (the screen's density, the swapchain's share of the screen and Android's font scale).
// Colours are theme.tokens.json's (#RRGGBBAA, straight alpha) in ImGui's packing.
#pragma once
#include <stddef.h>

#include "imgui.h"

namespace ui {

// ------------------------------------------------------------------ tokens (theme.tokens.json)
#define UI_RGBA(r, g, b, a) ((ImU32)(((ImU32)(a) << 24) | ((ImU32)(b) << 16) | ((ImU32)(g) << 8) | (ImU32)(r)))
namespace col {
constexpr ImU32 background_start = UI_RGBA(0x10, 0x21, 0x26, 0xF5), background_end = UI_RGBA(0x14, 0x28, 0x2B, 0xF7);
constexpr ImU32 text_primary = UI_RGBA(0xED, 0xF1, 0xE9, 0xFF), text_secondary = UI_RGBA(0xA3, 0xB7, 0xB1, 0xFF);
constexpr ImU32 gold = UI_RGBA(0xE0, 0xCD, 0x95, 0xFF), gold_text = UI_RGBA(0xD8, 0xC9, 0x95, 0xFF);
constexpr ImU32 icon = UI_RGBA(0xD9, 0xC9, 0x92, 0xFF), focus = UI_RGBA(0x7E, 0xE0, 0xD3, 0xFF);
constexpr ImU32 panel_fill = UI_RGBA(0xE3, 0xEE, 0xE6, 0x05), panel_border = UI_RGBA(0xB0, 0xCE, 0xC3, 0x1B);
constexpr ImU32 row_divider = UI_RGBA(0xAC, 0xC8, 0xB3, 0x13);
constexpr ImU32 choice_fill = UI_RGBA(0x30, 0x47, 0x42, 0xFF), choice_border = UI_RGBA(0x91, 0xB9, 0xA1, 0x2B);
constexpr ImU32 choice_text = UI_RGBA(0xE9, 0xE3, 0xC7, 0xFF);
constexpr ImU32 primary_fill = UI_RGBA(0xE0, 0xCD, 0x95, 0xFF), primary_text = UI_RGBA(0x1D, 0x30, 0x2B, 0xFF);
constexpr ImU32 secondary_fill = UI_RGBA(0x31, 0x4A, 0x44, 0xFF), secondary_text = UI_RGBA(0xE9, 0xE7, 0xD2, 0xFF);
constexpr ImU32 secondary_border = UI_RGBA(0x76, 0x95, 0x86, 0x55);
constexpr ImU32 danger_fill = UI_RGBA(0xAD, 0x68, 0x5A, 0x20), danger_text = UI_RGBA(0xEF, 0xB4, 0x9F, 0xFF);
constexpr ImU32 danger_border = UI_RGBA(0xBB, 0x7C, 0x66, 0x55);
constexpr ImU32 field_fill = UI_RGBA(0x0D, 0x21, 0x1E, 0xFF), field_border = UI_RGBA(0x78, 0x9A, 0x82, 0x44);
constexpr ImU32 field_text = UI_RGBA(0xEE, 0xE9, 0xD6, 0xFF);
constexpr ImU32 notice_fill = UI_RGBA(0xD4, 0xBE, 0x66, 0x10), notice_border = UI_RGBA(0xDB, 0xC5, 0x7D, 0x30);
constexpr ImU32 notice_text = UI_RGBA(0xE0, 0xCD, 0xA0, 0xFF);
constexpr ImU32 error_fill = UI_RGBA(0xAE, 0x65, 0x58, 0x0D), error_border = UI_RGBA(0xAE, 0x65, 0x58, 0x45);
constexpr ImU32 error_text = UI_RGBA(0xF0, 0xB5, 0xA5, 0xFF);
constexpr ImU32 modal_fill = UI_RGBA(0x18, 0x2D, 0x29, 0xFF), modal_border = UI_RGBA(0x82, 0x9A, 0x76, 0x60);
constexpr ImU32 modal_backdrop = UI_RGBA(0x02, 0x0D, 0x10, 0xC9);
constexpr ImU32 switch_off_track = UI_RGBA(0x40, 0x56, 0x51, 0xFF), switch_off_thumb = UI_RGBA(0xB9, 0xC6, 0xBC, 0xFF);
constexpr ImU32 switch_on_track = UI_RGBA(0xD5, 0xC1, 0x86, 0xFF), switch_on_thumb = UI_RGBA(0x23, 0x3C, 0x35, 0xFF);
constexpr ImU32 slider_track = UI_RGBA(0x40, 0x56, 0x51, 0xFF), slider_thumb = UI_RGBA(0xD8, 0xC6, 0x89, 0xFF);
constexpr ImU32 tab_idle = UI_RGBA(0xA7, 0xBB, 0xB8, 0xFF), tab_selected = UI_RGBA(0xED, 0xDF, 0xB0, 0xFF);
constexpr ImU32 tab_underline = UI_RGBA(0xDF, 0xC9, 0x8A, 0xFF);
constexpr ImU32 footer_fill = UI_RGBA(0x0F, 0x24, 0x23, 0xFF), footer_back_fill = UI_RGBA(0x30, 0x45, 0x3C, 0xFF);
constexpr ImU32 status_online = UI_RGBA(0x8E, 0xD2, 0xB6, 0xFF), status_connecting = UI_RGBA(0xDF, 0xCA, 0x94, 0xFF);
// (style.css values the token list leaves out)
constexpr ImU32 header_border = UI_RGBA(0xB6, 0xAE, 0x76, 0x24), app_label = UI_RGBA(0xB7, 0xBC, 0xA4, 0xFF);
constexpr ImU32 crest_border = UI_RGBA(0x95, 0x86, 0x58, 0xFF), crest_fill = UI_RGBA(0xD3, 0xBD, 0x65, 0x10);
constexpr ImU32 session_text = UI_RGBA(0xA9, 0xC4, 0xBD, 0xFF), page_sub = UI_RGBA(0x9E, 0xB4, 0xB0, 0xFF);
constexpr ImU32 tag_fill = UI_RGBA(0x9D, 0xC9, 0xBE, 0x14), tag_border = UI_RGBA(0x8F, 0xB7, 0xA9, 0x36);
constexpr ImU32 tag_text = UI_RGBA(0xB9, 0xD7, 0xCA, 0xFF), tab_glow = UI_RGBA(0xE6, 0xD4, 0x93, 0x12);
constexpr ImU32 chevron = UI_RGBA(0x9C, 0xB8, 0xA7, 0xFF), range_value = UI_RGBA(0xE0, 0xD3, 0xAD, 0xFF);
constexpr ImU32 footer_back_text = UI_RGBA(0xE9, 0xE3, 0xC8, 0xFF), footer_subtle = UI_RGBA(0xD4, 0xC3, 0x90, 0xFF);
constexpr ImU32 footer_note = UI_RGBA(0x8F, 0xA6, 0x9C, 0xFF), subgroup_line = UI_RGBA(0xD1, 0xBA, 0x74, 0x44);
constexpr ImU32 room_hover = UI_RGBA(0xD8, 0xE0, 0xC9, 0x09), avatar_fill = UI_RGBA(0x60, 0x8B, 0x74, 0x20);
constexpr ImU32 avatar_border = UI_RGBA(0xA7, 0xC9, 0xAE, 0x3B), room_right = UI_RGBA(0xB9, 0xC6, 0xB9, 0xFF);
constexpr ImU32 empty_text = UI_RGBA(0xB8, 0xC4, 0xB7, 0xFF), modal_text = UI_RGBA(0xF3, 0xEE, 0xE0, 0xFF);
constexpr ImU32 modal_body = UI_RGBA(0xB7, 0xC7, 0xB7, 0xFF), option_selected = UI_RGBA(0xA8, 0xBC, 0x7C, 0x22);
constexpr ImU32 option_selected_text = UI_RGBA(0xEA, 0xD9, 0xA5, 0xFF), toast_fill = UI_RGBA(0xE2, 0xD4, 0xAA, 0xFF);
constexpr ImU32 toast_text = UI_RGBA(0x1F, 0x30, 0x29, 0xFF), field_placeholder = UI_RGBA(0x75, 0x87, 0x7F, 0xFF);
}  // namespace col

// ------------------------------------------------------------------ fonts (Karla: Regular / Text 550 / SemiBold / Bold)
enum Font {
    F_APP,           // 12, 400, tracking 1.2
    F_HEADER,        // 28, 600, tracking -0.7
    F_TITLE,         // 25, 600, tracking -0.4
    F_TAB,           // 17, 600
    F_SECTION,       // 12, 700, capitals, tracking 2
    F_OPTION,        // 19, 550, line height 1.35
    F_HELP,          // 14, 400, line height 1.5
    F_VALUE,         // 17, 400
    F_BUTTON,        // 16, 600
    F_NOTICE,        // 15, 400, line height 1.55
    F_BADGE,         // 11, 600, tracking 1
    F_MODAL_TITLE,   // 24, 700
    F_MODAL_OPTION,  // 19, 400
    F_SESSION,       // 13, 400 (the header's status, a room's details)
    // the start screen (TELA-INICIAL.md)
    F_HERO,          // 65, 500, line height 0.98, tracking -2.3: "Breath of the Wild" only (its letters are all it has)
    F_BRAND,         // 21, 700
    F_PLAY,          // 22, 700
    F_HOME_BUTTON,   // 18, 600
    F_PROMO_TITLE,   // 23, 600
    F_COUNT
};
// Draws with role f's face at another CSS size while it lives (the start screen's compact title: 48 instead of 65)
struct SizeOverride {
    explicit SizeOverride(float css);
    ~SizeOverride();
    float prev;
};
// Adds the Karla faces to the atlas of the current ImGui context (before it is built), baked for px_per_dp. False: the
// fonts are missing (the menus then use the context's default font). again: the same context's atlas built anew (new
// letters, #791): its textures (icons, background) stay.
bool add_fonts(ImFontAtlas *atlas, float px_per_dp, bool again = false);
ImFont *font(Font f);
float size(Font f);  // in pixels at ui::k
// The pixels a logical unit is for a target `target_h` pixels tall (the screen's density times the swapchain's share of
// it, times Android's font size setting); the fonts are baked for it.
float px_per_dp(float target_h);
float font_scale(void);  // Android's font size setting (1: default), clamped

extern float k;  // this frame's pixels per logical unit
// Once a frame before drawing a menu: k for a target `target_h` pixels tall
void frame_begin(float target_h);
inline float dp(float v) { return v * k; }

// The safe area (the camera cutout, the gesture bar): set by the main thread as fractions of the window's width / height
void set_insets(float l, float t, float r, float b);
ImVec4 insets(void);  // in the current ImGui context's display pixels: x left, y top, z right, w bottom

// ------------------------------------------------------------------ text
// line_height: a multiple of the size (0: the font's own); tracking in logical units; wrap 0: one line
ImVec2 text_size(Font f, const char *s, float wrap = 0, float line_height = 0, float tracking = 0, const char *end = NULL);
// Draws it; returns its height
float text(ImDrawList *dl, Font f, ImVec2 p, ImU32 c, const char *s, float wrap = 0, float line_height = 0,
           float tracking = 0, const char *end = NULL);
ImU32 alpha(ImU32 c, float a);  // c with its alpha times a

// ------------------------------------------------------------------ icons (assets/atlas/icons@3x.png)
enum Icon { I_CREST, I_CHEVRON_DOWN, I_ARROW_LEFT, I_ARROW_RIGHT, I_ARROW_OUT, I_COPY, I_CHECK, I_CLOSE, I_HOME, I_LOCK,
            I_NETWORK, I_PLAYER, I_PLUS, I_WARNING, I_NONE };
// centred on c, `size` logical units (20-24; the crest 28); tint multiplies the gold art (white: as drawn)
void icon(ImDrawList *dl, Icon i, ImVec2 c, float size, ImU32 tint = IM_COL32_WHITE);

// The approved illustrated Sheikah icons (v3: assets/icons-concept/sheikah-icons-balanced-v3.png, cut and cleaned into
// assets/artwork/ui-icons-sheikah-v3@3x.png): drawn in their own colours (no tint), `size` logical units (tabs 32-40,
// buttons 28-36, rooms 24-28); alpha dims them (disabled 0.4)
enum SheikahIcon { S_VIDEO, S_AUDIO, S_TOUCH, S_FILES, S_MODS, S_MULTIPLAYER, S_SETTINGS, S_PLAY, S_EXIT, S_HOME, S_LOCK,
                   S_COPY, S_NONE };
void sicon(ImDrawList *dl, SheikahIcon i, ImVec2 c, float size, float alpha = 1);

// ------------------------------------------------------------------ the background: the Great Plateau art, covering,
// under the 115° gradient (#102126F5 -> #14282BF7)
void background(ImDrawList *dl, ImVec2 a, ImVec2 b);
// The art alone, covering a..b (focus_x: which part of a wider picture stays, 0.5 the middle) - the start screen lays
// its own gradients over it
void background_art(ImDrawList *dl, ImVec2 a, ImVec2 b, float focus_x = 0.5f);

// ------------------------------------------------------------------ shared controls
enum ButtonKind { B_PRIMARY, B_SECONDARY, B_DANGER, B_BACK, B_SUBTLE };
// A button (height 50, radius 10; footer ones 48): an icon before (or after: icon_after) the label. Its size for layout:
ImVec2 button_size(const char *label, ButtonKind kind, Icon ic = I_NONE);
bool button(const char *label, ButtonKind kind, Icon ic = I_NONE, bool icon_after = false, bool disabled = false,
            float min_w = 0);
// Buttons in a row with a gap of 12, wrapping: actions_begin, then each button with actions_next before it
void actions_begin(void);
void actions_next(const char *label, ButtonKind kind, Icon ic = I_NONE);
void actions_end(void);
// A notice (15, line height 1.55): attention (gold) or an error; full width
void notice(const char *text, bool error = false);
// A small capitals badge (11, 600, tracking 1), e.g. EXPERIMENTAL; returns its size; draw = false: measure only
ImVec2 badge(ImDrawList *dl, ImVec2 p, const char *text, bool draw = true);
// The focus ring (focus colour, 3 wide, 3 out) around a rectangle
void focus_ring(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding);
bool nav_focused(void);  // the last item has the controller's cursor (visible)

// Modals (max 500 wide, 12 from the screen's edges, padding 26, radius 22, the backdrop): between modal_begin (true:
// open) and modal_end. Open one with ImGui::OpenPopup(id).
bool modal_begin(const char *id);
void modal_end(void);
void modal_title(const char *t);
void modal_body(const char *t);
// A confirmation: title, body, Cancel on the left, `yes` on the right (danger: the danger look). Returns 1 confirmed,
// -1 cancelled (Cancel, B, the Android back), 0 neither (or not open).
int confirm(const char *id, const char *title, const char *body, const char *yes, bool danger = false);

// The project's Discord server (README.md's badge): a pill with the logo and "Discord" at the right of the start
// screen's and the menu's headers. discord_size: its size for layout; discord_button: drawn at p (its top left), true
// when tapped (the caller opens DISCORD_INVITE)
constexpr const char *DISCORD_INVITE = "https://discord.gg/XvfThEkx8S";
ImVec2 discord_size(float h);
bool discord_button(ImVec2 p, float h);

// A brief confirmation at the bottom (3.2 s): copied, saved
void toast(const char *text);
void toast_draw(void);  // once a frame, last

}  // namespace ui
