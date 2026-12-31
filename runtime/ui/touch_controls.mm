// On-screen controls on Android (docs/las/ANDROID-PORT.md, Fase 4): both sticks, A / B / X / Y, L / R / ZL / ZR,
// L3 / R3 (the sticks' clicks), the d-pad, Minus / Plus and a button for the in-game menu, drawn over the game with
// ImGui (ui/menu.mm menu_render) while no controller is connected. Fingers come from SDL's touch events (ui_run,
// runtime/nvn/vulkan/device.c); what they hold joins the controller's buttons and sticks in runtime/hle/input.c
// (g_touch_buttons, g_touch_lx / ly, g_touch_rx / ry). Both sticks float: the left one starts where a finger lands in
// the left part of the screen, the right one (BOTW's camera) where it lands on the right, off the buttons. With the
// menu or the name entry up, touches stay mouse clicks for the menu. The Android back button opens the menu too.
// FPS-style options (Controls tab): the camera by dragging - by the finger's travel where the game version has the hooks
// (hle/touch_cam.c, cam_drag), else its speed as the stick's tilt (drag_frame) -, the sticks drawn only while touched,
// and each stick's area a whole half of the screen.
// The layout is the player's (the Controls tab, ui/controls_ui.mm): each control's place (g_settings.touch_pos, a
// share of the screen; negative: the default), their size and opacity. Editing it (touch_edit_begin) closes the menu
// and lets the controls be dragged; a bar on the screen saves, resets or cancels.
// The icon layout (g_settings.touch_scheme 1; design/touch-controls-concept/IMPLEMENTACAO-TOUCH-V1.md): while playing in
// the world (hle/widescreen.c widescreen_world_play), buttons drawn as what they do - the game's own item icons, read
// from its RomFS (services/fs.c fs_romfs_read), and assets/artwork/touch-actions-v1.png - at places of their own
// (g_settings.touch_pos2). Some are gestures: the bow, weapon and shield hold their button while the same finger's
// drag tilts the right stick (aiming, the game's pickers); the power taps L, or held opens the rune wheel (d-pad up).
// The game's menus keep the classic layout.
// Options asked for by players (settings.h touch_lock_toggle and on): a tap that keeps the shield or the sprint held, running
// by the stick's edge, the d-pad in the icon layout, nothing drawn during a cutscene, A in the attack's place while riding:
// hold_frame, event_frame, shown2, pos_of2.
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "coop_menu.h"
#include "i18n.h"
#include "touch_layout.h"
#include "imgui.h"

extern "C" {
#include "settings.h"
#include "paths.h"
#include "touch_cam.h"
uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);
uint64_t vk_imgui_texture_rgba_dyn(const void *rgba, int w, int h);  // nvn/vulkan/imgui_glue.cpp: one that can be dropped
void vk_imgui_texture_drop(uint64_t id);
void vk_imgui_textures_collect(void);
void vk_imgui_textures_stats(uint32_t *live, uint64_t *live_bytes, uint32_t *dying, uint64_t *dying_bytes);
bool menu_input_captured(void);  // ui/menu.mm
void menu_test_open(void);       // ui/menu.mm: opens the in-game menu
int nfp_reader_state(void);      // services/nfp.c: 1 while the game looks for an amiibo
void menu_request_close(void);   // ui/menu.mm
bool input_pad_present(void);    // hle/input.c: a controller with axes (not a fingerprint sensor, #477)
bool input_pad_usable(uint32_t id);
_Atomic uint64_t g_touch_buttons;  // (runtime/hle/input.c) Switch button bits held on the screen
_Atomic int32_t g_touch_lx, g_touch_ly;  // left stick, -32767..32767, y up
_Atomic int32_t g_touch_rx, g_touch_ry;  // right stick
bool widescreen_world_play(void);                       // hle/widescreen.c
bool widescreen_minimap_at(float w, float h, float *x, float *y, float *r);
bool widescreen_talk(void);
bool widescreen_minimap_up(void);
bool framepace_in_event(void);  // hle/framepace.c: a cutscene, a talk, an item's fanfare
bool framepace_in_menu(void), framepace_on_title(void);
int rt_ride_state(void);        // coop.c: 0, 1 riding an animal, 2 the Master Cycle
uint8_t *fs_romfs_read_ex(const char *path, size_t *size, int *why);  // services/fs.c
uint32_t fs_romfs_generation(void);
}
#include "icon_cache.h"
enum { FS_ROMFS_OK, FS_ROMFS_NOT_READY, FS_ROMFS_ABSENT, FS_ROMFS_IO };  // (services/fs.c fs_romfs_read_ex)

// the Switch button bits (runtime/hle/input.c)
enum { TB_A = 0, TB_B, TB_X, TB_Y, TB_LSTICK, TB_RSTICK, TB_L, TB_R, TB_ZL, TB_ZR, TB_PLUS, TB_MINUS,
       TB_LEFT, TB_UP, TB_RIGHT, TB_DOWN };
enum { C_NONE = -1, C_STICK = 100, C_MENU = 101, C_DONE = 102, C_RESET = 103, C_CANCEL = 104, C_RSTICK = 105, C_VOICE = 108 };
// the controls, in g_settings.touch_pos order (TOUCH_NCTL entries; LAS's first twelve keep their places in saved layouts)
enum { K_A, K_B, K_X, K_Y, K_L, K_ZL, K_R, K_ZR, K_MINUS, K_PLUS, K_MENU, K_STICK,
       K_RSTICK, K_LS, K_RS, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_N };
_Static_assert(K_N == TOUCH_NCTL, "settings.h TOUCH_NCTL");

// The icon layout's controls, in g_settings.touch_pos2 order (TOUCH_NCTL2 entries): what each holds (a Switch button
// bit, -1 none), its default place (a share of the screen) and radius (a share of its height)
enum { I_MOVE, I_CROUCH, I_WEAPON, I_SHIELD, I_WHISTLE, I_SLATE, I_SCOPE, I_INVENTORY, I_ATTACK, I_POWER, I_BLOCK, I_BOW,
       I_JUMP, I_SPRINT, I_A, I_R, I_MENU, I_PUSH, I_PULL, I_MLEFT, I_MRIGHT, I_CANCEL, I_ARROWS, I_ALBUM, I_MAP, I_N };
_Static_assert(I_N == TOUCH_NCTL2, "settings.h TOUCH_NCTL2");
static const struct { int bit; float x, y, r; } IC[I_N] = {
    {-1, 0.09f, 0.77f, 0},               // the left stick's resting place
    {TB_LSTICK, 0.19f, 0.895f, 0.046f},  // crouch
    {TB_RIGHT, 0.0544f, 0.5638f, 0.05f}, // weapon: held, the right stick picks one in the game's bar
    {TB_LEFT, 0.1167f, 0.565f, 0.05f},   // shield: the same
    {TB_DOWN, 0.46f, 0.90f, 0.043f},     // whistle
    {TB_RSTICK, 0.54f, 0.90f, 0.043f},   // the Sheikah Slate: its scope (R3) - the map opens from the minimap
    {-1, 0.62f, 0.90f, 0},               // (was the scope: kept for saved layouts, not shown)
    {TB_PLUS, 0.89f, 0.32f, 0.045f},     // inventory
    {TB_Y, 0.83f, 0.70f, 0.11f},         // attack: the largest
    {TB_L, 0.83f, 0.4781f, 0.0624f},     // power: L on a tap; held, the rune fan
    {TB_ZL, 0.94f, 0.635f, 0.052f},      // shield up / lock on
    {TB_ZR, 0.72f, 0.635f, 0.07f},       // bow: held, the same finger's drag aims (the phone with motion controls on)
    {TB_X, 0.72f, 0.80f, 0.05f},         // jump
    {TB_B, 0.83f, 0.875f, 0.05f},        // sprint
    {TB_A, 0.94f, 0.80f, 0.05f},         // interact (talk, pick up, open)
    {TB_R, 0.94f, 0.47f, 0.045f},        // throw: held, the same finger's drag aims (as the bow)
    {C_MENU, 0.5f, 0.06f, 0.045f},       // the app's menu (the Sheikah eye)
    {TB_UP, 0.735f, 0.375f, 0.04f},      // Magnesis: the d-pad, a cross (only with Magnesis selected: shown2) - up
    {TB_DOWN, 0.735f, 0.505f, 0.04f},    //   pushes the object away, down pulls it closer
    {TB_LEFT, 0.695f, 0.44f, 0.04f},     //   left
    {TB_RIGHT, 0.775f, 0.44f, 0.04f},    //   right
    {TB_B, 0.085f, 0.40f, 0.05f},        // cancel (B): only while the bow or a throw is held - the left thumb's (shown2)
    {TB_LEFT, 0.19f, 0.40f, 0.05f},      // arrows: only while the bow is held - held, the game's arrow picker (the d-pad's
                                         //   left with the bow drawn), picked by the same finger's drag as the weapons
    {TB_MINUS, 0.735f, 0.44f, 0.045f},   // the album (Minus): only with the camera rune selected, where Magnesis's cross
                                         //   sits - the map moved to the minimap and left the camera without it (#202)
    {TB_MINUS, 0.62f, 0.90f, 0.043f},    // the map (Minus): while there is no minimap up top to tap twice (map_button) -
                                         //   a Divine Beast's hologram, a shrine, the HUD off (#623, #629)
};
enum { C_ICON = 300, C_EDIT2 = 400 };  // (a finger's ctl: an icon control, C_ICON + I_*; dragged while editing, C_EDIT2 + I_*)
#define POWER_HOLD_MS 280  // (the power held this long: the rune wheel, and no L)
#define PULSE_MS 100       // (a button tapped shorter stays held this long: the game reads it at least once)

typedef struct { float x, y, r; int bit; const char *label; bool rect; float w, h; int k; } Ctl;

static pthread_mutex_t t_lock = PTHREAD_MUTEX_INITIALIZER;
// (icon gestures: sx / sy where the finger landed, t0 when, wheel: the power held into the rune wheel)
// (cam: a finger that turns the camera by its travel, latched as it lands: touch_cam_live. slid: on the shield, it parried;
// on the bow or a throw with motion controls on, it swipes, and aims while it does: swipe_step, ax to rest_ms)
static struct { SDL_FingerID id; int ctl; float x, y, dx, dy, sx, sy; uint64_t t0; bool wheel, cam, slid; float ax, ay; uint64_t a_ms, rest_ms; } fingers[10];
static uint64_t pulse_until[16];  // (icon layout) button bits still held after a short tap, until then (ms)
static uint64_t keep_icons_until;  // (icon layout) kept through a game menu until then (ms): mode_check
// Shield surfing (the game's: shield up, jump, then A in the air): the shield button tapped twice and held - the
// second touch jumps (X) and presses A a moment later, the shield up while it's held
#define SURF_TAP_MS 300  // (the second touch this soon after the first let go)
#define SURF_A_MS 150    // (A this long after the jump: in the air)
#define PARRY_MS 600     // (a parry, a slide on the held shield: the next no sooner - a controller's A mashed: 0.45-0.63 s)
static uint64_t block_up_ms, surf_a_at;
static bool icons_on;  // the icon layout is the one in use (as of the last event or frame)
static int nfingers;
// the sticks (0 left, 1 right): where each started and where its knob is (pixels)
static struct { bool on; float cx, cy, kx, ky; } stick[2];
static float disp_w = 1, disp_h = 1;  // the window in pixels (as last drawn)
static atomic_bool used;  // a touch since the last controller: show the controls
static atomic_bool hide_auto;  // a controller is connected (as of the last event or check)
static atomic_bool editing;
static float edit_pos[K_N][2];  // (editing) the layout being edited
static bool edit_icons;          // (editing) the icon layout, in edit_pos2
static float edit_pos2[I_N][2];
static float edit_size[K_N], edit_size2[I_N];  // (editing) each control's own size (g_settings.touch_size / _size2)
static int edit_sel = -1;  // (editing) the control the bar's - / + resize: its entry in the layout edited
static _Atomic uint64_t last_draw_ms;

static ImVec2 voice_button_center() { return ImVec2(disp_w * 0.24f, disp_h * 0.72f); }
static float voice_button_radius() { return disp_h * 0.048f; }
static bool voice_button_hit(float x, float y) {
    ImVec2 center = voice_button_center();
    float dx = x - center.x, dy = y - center.y;
    return dx * dx + dy * dy <= voice_button_radius() * voice_button_radius();
}

// The icon layout is in use: its setting on, playing in the world (or editing it)
static bool icons_wanted(void) {
    if (editing) return edit_icons;
    return g_settings.touch_scheme == 1 && widescreen_world_play();
}

static void default_pos(int k, float *x, float *y) {  // in pixels
    float w = disp_w, h = disp_h, u = touch_layout_span(w, h, g_settings.portrait) / 100.0f, gap = 13.0f * u, fx = w - 20 * u, fy = h - 27 * u, sw = 15 * u;
    float dx = 15 * u, dy = h - 58 * u, dg = 7.5f * u;  // the d-pad: above the left stick
    switch (k) {
    case K_A: *x = fx + gap, *y = fy; break;  // face buttons: a diamond, Switch layout (A east)
    case K_B: *x = fx, *y = fy + gap; break;
    case K_X: *x = fx, *y = fy - gap; break;
    case K_Y: *x = fx - gap, *y = fy; break;
    case K_L: *x = 4 * u + sw / 2, *y = 20 * u; break;  // shoulders: L / ZL top left, R / ZR top right
    case K_ZL: *x = 4 * u + sw / 2, *y = 10 * u; break;
    case K_R: *x = w - 4 * u - sw / 2, *y = 20 * u; break;
    case K_ZR: *x = w - 4 * u - sw / 2, *y = 10 * u; break;
    case K_MINUS: *x = w / 2 - 9 * u, *y = h - 7 * u; break;
    case K_PLUS: *x = w / 2 + 9 * u, *y = h - 7 * u; break;
    case K_MENU: *x = w / 2, *y = 6 * u; break;
    case K_RSTICK: *x = w - 62 * u, *y = h - 27 * u; break;  // the right stick's resting place
    case K_LS: *x = 40 * u, *y = h - 8 * u; break;  // the sticks' clicks, under each stick's resting place
    case K_RS: *x = w - 50 * u, *y = h - 8 * u; break;
    case K_UP: *x = dx, *y = dy - dg; break;
    case K_DOWN: *x = dx, *y = dy + dg; break;
    case K_LEFT: *x = dx - dg, *y = dy; break;
    case K_RIGHT: *x = dx + dg, *y = dy; break;
    default: *x = 20 * u, *y = h - 27 * u; break;  // the left stick's resting place
    }
}

static void pos_of(int k, float *x, float *y) {
    const float *p = editing ? edit_pos[k] : g_settings.touch_pos[k];
    if (p[0] >= 0 && p[1] >= 0) *x = p[0] * disp_w, *y = p[1] * disp_h;
    else default_pos(k, x, y);
}

static float size_scale(void) { return g_settings.touch_scale > 0.2f ? g_settings.touch_scale : 1.0f; }
// each control's own size, times size_scale (a classic layout entry / an icon layout entry)
static float size_of(int k) { float s = editing ? edit_size[k] : g_settings.touch_size[k]; return s > 0.1f ? s : 1.0f; }
static float size_of2(int k) { float s = editing ? edit_size2[k] : g_settings.touch_size2[k]; return s > 0.1f ? s : 1.0f; }
static float stick_radius(void) { return touch_layout_span(disp_w, disp_h, g_settings.portrait) * 0.13f * size_scale(); }
static float stick_r(int s) {  // (a stick's own: the left one's size in either layout, the classic right one's)
    return stick_radius() * (icons_on ? (s ? 1.0f : size_of2(I_MOVE)) : size_of(s ? K_RSTICK : K_STICK));
}

// While riding, A (spur, the Master Cycle's throttle) and the attack trade places and sizes: A is the one held then
static int place2(int k) {
    if (editing || !g_settings.touch_ride || !rt_ride_state()) return k;
    return k == I_A ? I_ATTACK : k == I_ATTACK ? I_A : k;
}
static void pos_of2(int k, float *x, float *y) {  // (icon layout) in pixels
    k = place2(k);
    const float *p = editing ? edit_pos2[k] : g_settings.touch_pos2[k];
    if (p[0] >= 0 && p[1] >= 0) *x = p[0] * disp_w, *y = p[1] * disp_h;
    else *x = IC[k].x * disp_w, *y = IC[k].y * disp_h;
}
static float radius2(int k) { k = place2(k); return IC[k].r * touch_layout_span(disp_w, disp_h, g_settings.portrait) * size_scale() * size_of2(k); }
static bool shown2(int k);
static bool talk_on(void);

enum { C_SMALLER = 106, C_BIGGER = 107 };
static bool is_bar(int bit) { return (bit >= C_DONE && bit <= C_CANCEL) || bit == C_SMALLER || bit == C_BIGGER; }
static int edit_bar(Ctl *c) {  // (editing) the bar: save, defaults, cancel - and with a control selected, - / + its size
    float u = touch_layout_span(disp_w, disp_h, g_settings.portrait) / 100.0f, bw = 16 * u, bh = 8 * u, y = 30 * u;
    c[0] = (Ctl){disp_w / 2 - 18 * u, y, 0, C_DONE, "Done", true, bw, bh, -1};
    c[1] = (Ctl){disp_w / 2, y, 0, C_RESET, "Default", true, bw, bh, -1};
    c[2] = (Ctl){disp_w / 2 + 18 * u, y, 0, C_CANCEL, "Cancel", true, bw, bh, -1};
    if (edit_sel < 0) return 3;
    c[3] = (Ctl){disp_w / 2 - 6 * u, y + 11 * u, 0, C_SMALLER, "-", true, 10 * u, bh, -1};
    c[4] = (Ctl){disp_w / 2 + 6 * u, y + 11 * u, 0, C_BIGGER, "+", true, 10 * u, bh, -1};
    return 5;
}

static int layout(Ctl *c) {  // in pixels of the window (landscape)
    float u = touch_layout_span(disp_w, disp_h, g_settings.portrait) / 100.0f, z0 = size_scale();
    static const struct { int k, bit; const char *label; int shape; } T[] = {
        {K_A, TB_A, "A", 0}, {K_B, TB_B, "B", 0}, {K_X, TB_X, "X", 0}, {K_Y, TB_Y, "Y", 0},
        {K_L, TB_L, "L", 1}, {K_ZL, TB_ZL, "ZL", 1}, {K_R, TB_R, "R", 1}, {K_ZR, TB_ZR, "ZR", 1},
        {K_MINUS, TB_MINUS, "-", 2}, {K_PLUS, TB_PLUS, "+", 2}, {K_MENU, C_MENU, "=", 2},
        {K_LS, TB_LSTICK, "L3", 2}, {K_RS, TB_RSTICK, "R3", 2},
        {K_UP, TB_UP, "^", 3}, {K_DOWN, TB_DOWN, "v", 3}, {K_LEFT, TB_LEFT, "<", 3}, {K_RIGHT, TB_RIGHT, ">", 3}};
    int n = 0;
    for (const auto &t : T) {
        float x, y, z = z0 * size_of(t.k);
        float br = 7.5f * u * z, sw = 15 * u * z, sh = 7 * u * z, sr = 4.5f * u * z, dr = 3.8f * u * z;
        pos_of(t.k, &x, &y);
        c[n++] = t.shape == 1 ? (Ctl){x, y, 0, t.bit, t.label, true, sw, sh, t.k}
                              : (Ctl){x, y, t.shape == 2 ? sr : t.shape == 3 ? dr : br, t.bit, t.label, false, 0, 0, t.k};
    }
    if (editing) n += edit_bar(c + n);
    return n;
}

static bool in_ctl(const Ctl *c, float x, float y) {
    float u = touch_layout_span(disp_w, disp_h, g_settings.portrait) / 100.0f;
    if (c->rect) return fabsf(x - c->x) <= c->w / 2 + u && fabsf(y - c->y) <= c->h / 2 + u;
    float dx = x - c->x, dy = y - c->y, r = c->r * 1.25f;  // (a bit larger than drawn: thumbs)
    return dx * dx + dy * dy <= r * r;
}

// (icon layout) the control under (x, y): the edit bar, the nearest icon control (in a circle a bit larger than drawn),
// else a stick's area as in the classic layout. *k: its entry in touch_pos2.
static int hit2(float x, float y, int *k) {
    if (editing) {
        Ctl c[5];
        for (int i = 0, n = edit_bar(c); i < n; i++)
            if (fabsf(x - c[i].x) <= c[i].w / 2 && fabsf(y - c[i].y) <= c[i].h / 2) { *k = -1; return c[i].bit; }
    }
    int best = -1;
    float bd = 1e30f;
    for (int i = 0; i < I_N; i++) {
        if (i == I_MOVE || !shown2(i)) continue;
        if (i == I_MAP && best >= 0 && !editing) continue;  // (a control moved to its place goes first: no map by accident)
        float cx, cy, r = radius2(i) * 1.25f;  // (thumbs)
        pos_of2(i, &cx, &cy);
        float d = ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (r * r);
        if (d <= 1 && d < bd) bd = d, best = i;
    }
    if (best >= 0) { *k = best; return best == I_MENU ? C_MENU : C_ICON + best; }
    float R = stick_r(0);
    if (editing) {  // the left stick's resting place can be dragged
        float sx, sy;
        pos_of2(I_MOVE, &sx, &sy);
        *k = I_MOVE;
        if ((x - sx) * (x - sx) + (y - sy) * (y - sy) <= R * R) return C_STICK;
        *k = -1;
        return C_NONE;
    }
    bool half = g_settings.touch_half_areas, right_half = true;  // (the camera by dragging, on the whole right half)
    *k = I_MOVE;
    if (half ? x < disp_w * 0.5f : x < disp_w * 0.45f && y > disp_h * 0.30f) return C_STICK;
    *k = -1;
    if (right_half ? x >= disp_w * 0.5f : x > disp_w * 0.50f && y > disp_h * 0.25f) return C_RSTICK;  // (the camera)
    return C_NONE;
}

static int hit(float x, float y, int *k) {  // the control under (x, y) (*k: its layout entry)
    // (the minimap, up top with the on-screen controls: a double tap opens the map - Minus. One tap goes on to what's
    // under it - the classic layout's R and ZR sit there, and a touch meant for them opened the map: #209, #218)
    float mx, my, mr;
    static uint64_t map_tap_ms;
    if (!editing && widescreen_minimap_at(disp_w, disp_h, &mx, &my, &mr) && (x - mx) * (x - mx) + (y - my) * (y - my) <= mr * mr) {
        uint64_t now = SDL_GetTicks();
        if (map_tap_ms && now - map_tap_ms < 350) {
            map_tap_ms = 0, *k = -1;
            return TB_MINUS;
        }
        map_tap_ms = now;
    }
    if (icons_on) return hit2(x, y, k);
    Ctl c[32];
    int n = layout(c);
    for (int i = n; i-- > 0;)  // (the bar first)
        if (in_ctl(&c[i], x, y)) { *k = c[i].k; return c[i].bit; }
    if (editing) {  // the sticks' resting places can be dragged
        for (int s = 0; s < 2; s++) {
            float sx, sy;
            pos_of(s ? K_RSTICK : K_STICK, &sx, &sy);
            if ((x - sx) * (x - sx) + (y - sy) * (y - sy) <= stick_r(s) * stick_r(s)) { *k = s ? K_RSTICK : K_STICK; return s ? C_RSTICK : C_STICK; }
        }
        *k = -1;
        return C_NONE;
    }
    // (Larger areas: each a whole half of the screen, the buttons still in front; the drag camera has no stick of its own
    // to stay near, so it takes the whole right half too)
    bool half = g_settings.touch_half_areas, right_half = half || g_settings.touch_drag_camera;
    *k = K_STICK;
    if (half ? x < disp_w * 0.5f : x < disp_w * 0.45f && y > disp_h * 0.30f) return C_STICK;
    *k = K_RSTICK;
    if (right_half ? x >= disp_w * 0.5f : x > disp_w * 0.50f && y > disp_h * 0.25f) return C_RSTICK;  // (the camera)
    *k = -1;
    return C_NONE;
}

static void stick_update(int s) {  // (t_lock held)
    float R = stick_r(s);
    float dx = stick[s].kx - stick[s].cx, dy = stick[s].ky - stick[s].cy, d = sqrtf(dx * dx + dy * dy);
    if (d > R) { dx *= R / d, dy *= R / d; stick[s].kx = stick[s].cx + dx, stick[s].ky = stick[s].cy + dy; }
    int32_t x = (int32_t)(dx / R * 32767), y = (int32_t)(-dy / R * 32767);
    if (s) g_touch_rx = x, g_touch_ry = y;
    else g_touch_lx = x, g_touch_ly = y;
}

// The camera by dragging (g_settings.touch_drag_camera; FPS-style, a Reddit request): the finger's speed, not where it
// is, tilts the right stick - the camera turns while the finger moves and stops with it. Its travel since the last frame
// (drag_dx / dy, pixels) becomes the tilt once a frame (drag_frame): a full tilt at 80% of the screen's height a second
// (times touch_drag_sens), a little smoothed (touch events and frames come at different rates), and past the stick's
// first 15% (the game's dead zone: slow drags would turn nothing).
static float drag_dx, drag_dy, drag_vx, drag_vy;
static uint64_t drag_last_ns;

// (the icon layout: always - no right stick drawn, the camera dragged anywhere on the right half)
static bool drag_camera(void) { return (g_settings.touch_drag_camera || icons_on) && !editing; }

static void drag_frame(void) {  // (t_lock held) once a presented frame
    uint64_t now = SDL_GetTicksNS();
    double dt = drag_last_ns ? (double)(now - drag_last_ns) / 1e9 : 0;
    drag_last_ns = now;
    if (!drag_camera() || !stick[1].on) { drag_vx = drag_vy = drag_dx = drag_dy = 0; return; }
    if (dt <= 0 || dt > 0.25) dt = 1.0 / 30;
    float sens = g_settings.touch_drag_sens > 0.1f ? g_settings.touch_drag_sens : 1.0f;
    float full = touch_layout_span(disp_w, disp_h, g_settings.portrait) * 0.8f / sens;  // (pixels a second for a full tilt)
    float vx = (float)(drag_dx / dt) / full, vy = (float)(-drag_dy / dt) / full;
    drag_dx = drag_dy = 0;
    drag_vx = 0.5f * drag_vx + 0.5f * vx, drag_vy = 0.5f * drag_vy + 0.5f * vy;
    float m = sqrtf(drag_vx * drag_vx + drag_vy * drag_vy), out = m < 0.01f ? 0 : fminf(1.0f, 0.15f + 0.85f * m);
    float k = m > 0 ? out / m : 0;
    g_touch_rx = (int32_t)(drag_vx * k * 32767), g_touch_ry = (int32_t)(drag_vy * k * 32767);
}

// The direct camera (g_settings.touch_cam_direct, hle/touch_cam.c): a finger's travel as a turn - half the screen's width
// is half a turn at sensitivity 1, the same for the pitch times its own share. Aiming (the bow's and the throw's drag,
// or the camera's finger while their camera or the scope's runs), times the aim sensitivity (those cameras turn 0.7 and
// less of the rest already). The drag's tilt (drag_frame) goes on meanwhile for
// whatever else reads the right stick; the cameras don't see it while the finger has them.
static void cam_drag(float dx, float dy, bool aims) {  // (t_lock held) pixels
    float sens = !aims && !touch_cam_aiming() ? 1.0f : g_settings.touch_cam_aim > 0.05f ? g_settings.touch_cam_aim : 1.0f;
    float k = 360.0f / fmaxf(disp_w, disp_h) * (g_settings.touch_cam_sens > 0.05f ? g_settings.touch_cam_sens : 1.0f) * sens;
    touch_cam_move(dx * k, -dy * k * (g_settings.touch_cam_sens_y > 0.05f ? g_settings.touch_cam_sens_y : 1.0f));
}

static void stick_release(int s) {  // (t_lock held)
    stick[s].on = false;
    if (s) g_touch_rx = 0, g_touch_ry = 0, drag_dx = drag_dy = drag_vx = drag_vy = 0;
    else g_touch_lx = 0, g_touch_ly = 0;
}

static bool aiming;  // (icon layout) a gesture finger tilts the right stick
static bool cam_busy;  // (icon layout) a picker or the rune wheel has the right stick: no finger turns the camera

// The rune wheel in steps: the game's moves one rune a tilt of the right stick, and a tilt that followed the finger
// overshot. Each WHEEL_STEP of the screen's width the finger slides sideways is one short tilt that way: the finger that holds
// the wheel open, or another on the right half while there is one (as the game's pickers: recompute).
#define WHEEL_STEP 0.06f
#define FLICK_MS 110   // (a step's tilt, then that much more upright before the next)
static float wheel_base;  // (the finger's x as of the last step)
static bool wheel_right;  // (that finger is the right half's)
static int wheel_pending, flick_dir;
static uint64_t flick_until, flick_gap_until;
static void wheel_steps(float x, bool right, bool start, uint64_t now) {  // (t_lock held) -> g_touch_rx / ry
    float step = WHEEL_STEP * disp_w;
    if (start) wheel_pending = 0;
    if (start || right != wheel_right) wheel_base = x, wheel_right = right;  // (the other finger: from where it is; the steps due stay)
    while (x - wheel_base >= step) wheel_pending++, wheel_base += step;
    while (wheel_base - x >= step) wheel_pending--, wheel_base -= step;
    if (now >= flick_gap_until && wheel_pending) {
        flick_dir = wheel_pending > 0 ? 1 : -1;
        wheel_pending -= flick_dir;
        flick_until = now + FLICK_MS, flick_gap_until = flick_until + FLICK_MS;
    }
    g_touch_rx = now < flick_until ? flick_dir * 32767 : 0, g_touch_ry = 0;
}

// The rune fan, where the game's flags are read (hle/gdt_runes.c: the selected rune, the ones the player has): the
// power held shows the player's runes in an arc above it; let go over one, the game's wheel is opened (d-pad up) and
// stepped a rune at a time until the game's own selection is that one, then let go. Without them (1.0.0): the wheel in
// steps above.
extern "C" int gdt_rune(uint32_t *owned);
static const char *const rune_item[8] = {"Obj_RemoteBombBall", "Obj_RemoteBombCube", "Obj_Magnetglove", "Obj_StopTimer",
                                         "Obj_IceMaker", "Obj_Camera", "Obj_Motorcycle", "Obj_AmiiboItem"};
static int rune_now = -1;  // the game's selected rune (0-7; -1 unknown)

static bool bow_held;  // (icon layout) a finger holds the bow or throw (recompute)
static bool bow_drawn;  // (icon layout) a finger holds the bow (recompute)

// (icon layout) the map's button is on the screen: no minimap up top for a moment, so there's nothing to tap twice - in
// the Divine Beasts (the game draws a hologram of the Beast there, not the disc), shrines, with "Minimap at the top" off,
// the game's HUD off (Pro), before 1.8.2. Not for a minimap away only while an aim or a talk lasts.
#define MAP_BUTTON_MS 700
static bool map_button;
static void map_button_frame(void) {  // once a presented frame
    static uint64_t up_ms;
    float x, y, r;
    uint64_t now = SDL_GetTicks();
    if (!icons_on || widescreen_minimap_at(disp_w, disp_h, &x, &y, &r) || ((bow_held || talk_on()) && !map_button)) up_ms = now;
    map_button = now - up_ms > MAP_BUTTON_MS;
}

// (icon layout) a control on screen: Magnesis's d-pad (up pushes, down pulls; #199) only while it's the rune selected,
// the cancel only while the bow or a throw is held (or editing the layout); the others always, but the old scope's place
static bool shown2(int k) {
    if (IC[k].r == 0) return false;
    if (talk_on()) return k == I_A || k == I_SPRINT || k == I_MENU;  // (a talk: A, B, the app's menu - and the stick)
    if (k == I_CROUCH && place2(I_A) != I_A) return false;  // (riding: nothing to crouch with)
    if (k >= I_PUSH && k <= I_MRIGHT) return editing || g_settings.touch_dpad || rune_now == 2 ||
                                             (rune_now == 5 && (k == I_PUSH || k == I_PULL));  // (the camera's zoom, #202)
    if (k == I_CANCEL) return editing || bow_held;
    if (k == I_ARROWS) return editing || bow_drawn;
    if (k == I_ALBUM) return editing || rune_now == 5;
    if (k == I_MAP) return editing || map_button;
    return true;
}

// (touch_dpad) the cross as the game's d-pad, not Magnesis's (or the camera's zoom): up the runes, left the shields - the
// arrows with the bow drawn -, right the weapons, each held while the finger slides to one
static bool dpad_picks(int k) {
    if (!g_settings.touch_dpad || rune_now == 2) return false;
    return k == I_MLEFT || k == I_MRIGHT || (k == I_PUSH && rune_now != 5);
}

// A talk (hle/widescreen.c widescreen_talk: its box on screen) in the icon layout: the controls give way to it but the
// stick, A and B (its answers picked with them, as on a controller: tapping them sent the game past the stable's horse list)
static bool talk_on(void) { return icons_on && !editing && g_settings.touch_talk && widescreen_talk(); }
static uint32_t runes_owned = 0xFF;
static bool fan_open;
static int fan_items[8], fan_n, fan_sel = -1;  // (open) the runes shown, the one under the finger
static int rune_goal = -1;                     // (the game's wheel being stepped to it)
static uint64_t goal_start, goal_done;

// The fan: a half ring above the power button, from its left round to its right, one slice a rune (in the game's order)
#define FAN_PI 3.14159265f
static void fan_ring(float *cx, float *cy, float *ri, float *ro) {
    float rp = radius2(I_POWER);
    pos_of2(I_POWER, cx, cy);
    *ri = rp * 1.2f, *ro = rp * 3.2f;
}

static void fan_update(float fx, float fy) {  // (t_lock held) the runes shown and the slice the finger points at
    fan_n = 0;
    for (int i = 0; i < 8; i++) if (runes_owned >> i & 1) fan_items[fan_n++] = i;
    float cx, cy, ri, ro;
    fan_ring(&cx, &cy, &ri, &ro);
    float dx = fx - cx, dy = fy - cy, a = atan2f(dy, dx);  // (screen y down: the upper half is -pi..0)
    fan_sel = -1;
    if (dx * dx + dy * dy < ri * ri * 0.36f || fan_n == 0) return;  // (still on the button: none)
    if (a > 0) a = dx < 0 ? -FAN_PI : 0;  // (below the button: the nearer end)
    int s = (int)((a + FAN_PI) / (FAN_PI / fan_n));
    fan_sel = s < 0 ? 0 : s >= fan_n ? fan_n - 1 : s;
}

// (t_lock held) stepping the game's wheel to rune_goal: d-pad up held, then as many flicks as the goal is places away
// in the wheel (the player's runes, in order) - the game's selection flag changes only once the wheel closes, so it
// can't be watched on the way - a moment more, then let go
static int goal_steps;
static bool goal_step(uint64_t now) {
    if (rune_goal < 0) return false;
    if (now - goal_start > 4000) { rune_goal = -1; return false; }  // (safety)
    if (goal_steps == 0) {
        if (!goal_done) goal_done = now + 250;
        if (now >= goal_done) { rune_goal = -1; g_touch_rx = 0; return false; }
    } else if (now - goal_start > 250 && now >= flick_gap_until) {  // (the wheel open first)
        flick_dir = goal_steps > 0 ? 1 : -1;
        goal_steps -= flick_dir;
        flick_until = now + FLICK_MS, flick_gap_until = flick_until + FLICK_MS;
    }
    g_touch_rx = now < flick_until ? flick_dir * 32767 : 0, g_touch_ry = 0;
    return true;
}
static int wheel_place(int rune) {  // (its place among the player's runes)
    int p = 0;
    for (int i = 0; i < rune; i++) p += runes_owned >> i & 1;
    return p;
}

// ---- buttons a tap keeps held (touch_lock_toggle: ZL, touch_run_toggle: B), and running by the stick (touch_auto_run).
// Only while the player has Link: a talk, an event, a menu or a load lets go of all of it (a held B would skip a talk).
// A tap is a touch shorter than TAP_MS; a longer one holds the button as ever, and lets go with the finger.
#define TAP_MS 300
#define RUN_EDGE 1.7f         // (the finger this many stick radii from where it landed: sprint)
#define RUN_IDLE_MS 400       // (the stick let go this long ends a tapped sprint)
static uint64_t latched;      // button bits a tap keeps held
static bool autorun;          // Link runs on with no finger on the stick
static bool run_lock;         // the finger is where letting go starts that
static uint64_t stick_used_ms;

static bool link_free(void) { return !editing && widescreen_world_play() && !widescreen_talk() && !framepace_in_event(); }

static bool lock_tap_on(int bit) {
    return bit == TB_ZL ? g_settings.touch_lock_toggle : bit == TB_B && g_settings.touch_run_toggle && !rt_ride_state();  // (riding: B brakes, or gets off)
}
static int finger_bit(int c) { return c >= C_ICON && c < C_ICON + I_N ? IC[c - C_ICON].bit : c >= 0 && c < 16 ? c : -1; }

static void autorun_stop(void) {
    if (autorun && !stick[0].on) g_touch_lx = 0, g_touch_ly = 0;
    autorun = false;
}

// A finger is off the control c (before icon_release and its stick's release)
static void hold_release(int f, bool cancelled) {  // (t_lock held)
    int c = fingers[f].ctl, bit = finger_bit(c);
    if (editing || cancelled) return;
    if (c == C_STICK && run_lock) { autorun = true; return; }
    if (c == C_ICON + I_CANCEL || bit < 0 || !lock_tap_on(bit)) return;
    uint64_t m = 1ull << bit;
    bool tap = SDL_GetTicks() - fingers[f].t0 < TAP_MS;
    if (fingers[f].slid) return;  // (a parry: the shield stays as it was)
    // (a sprint starts only while Link moves: B alone is still a tap of B - put away, let go of a wall)
    if (!tap || !link_free() || (bit == TB_B && !stick[0].on && !autorun)) latched &= ~m;
    else latched ^= m;
}

// once a frame and on each event: what to hold now
static uint64_t hold_frame(uint64_t now, bool picking) {  // (t_lock held)
    run_lock = false;
    if (!g_settings.touch_lock_toggle) latched &= ~(1ull << TB_ZL);
    if (!g_settings.touch_run_toggle) latched &= ~(1ull << TB_B);
    if (!g_settings.touch_auto_run) autorun_stop();
    if (!latched && !autorun && !g_settings.touch_auto_run) return 0;
    if (!link_free()) {
        if (picking) return latched;  // (the game's own weapon or rune picker, open from here: a lock-on lasts through it)
        latched = 0, autorun_stop();
        return 0;
    }
    uint64_t b = 0;
    int32_t lx = g_touch_lx, ly = g_touch_ly;
    if (autorun && !stick[0].on) g_touch_lx = 0, g_touch_ly = 32767;
    if (autorun || (stick[0].on && (int64_t)lx * lx + (int64_t)ly * ly > 10000ll * 10000)) stick_used_ms = now;
    if (now - stick_used_ms > RUN_IDLE_MS) latched &= ~(1ull << TB_B);
    for (int i = 0; i < nfingers && g_settings.touch_auto_run && stick[0].on; i++) {
        if (fingers[i].ctl != C_STICK) continue;
        float R = stick_r(0), dx = (fingers[i].x - stick[0].cx) / R, dy = (fingers[i].y - stick[0].cy) / R, d = sqrtf(dx * dx + dy * dy);
        if (d < RUN_EDGE) continue;
        b |= 1ull << TB_B;
        run_lock = -dy > 0.8f * d;
    }
    return b | latched;
}

// ---- no controls while a cutscene plays (touch_hide_events): an event of the game's with neither a talk's box nor the
// minimap up (some events run while the player plays). A touch brings them back for a few seconds - it presses nothing - so
// a cutscene can still be skipped.
#define EVENT_SHOW_MS 4000
#define EVENT_WAIT_MS 500    // (this long into it, and after its last box)
static atomic_bool event_hidden;
static _Atomic uint64_t event_show_until;
static void event_frame(void) {  // once a presented frame
    static uint64_t clear_ms;
    uint64_t now = SDL_GetTicks();
    // (not widescreen_world_play: a new game's opening plays before the world is drawn)
    bool quiet = g_settings.touch_hide_events && !editing && framepace_in_event() && !framepace_in_menu() && !framepace_on_title() &&
                 !widescreen_talk() && !widescreen_minimap_up();
    if (!quiet) clear_ms = now;
    event_hidden = quiet && now - clear_ms > EVENT_WAIT_MS && now >= event_show_until;
}

// With motion controls on the phone aims the bow and a throw, and the finger that holds them only while it swipes. The
// game leaves its motion aiming out while the right stick is in use, so a thumb that creeps or trembles as the phone turns
// must not aim (#877: 2.5 mm since it landed were enough, until it lifted, and the gyroscope seemed to stop). (ax, ay) goes
// after the finger, SWIPE_MS behind: how far it trails is the finger's speed. Over SWIPE_START the finger aims - without the
// direct camera, a stick tilted by that much: recompute -, and under SWIPE_REST for SWIPE_REST_MS the phone does again.
#define SWIPE_MS 120.0f
#define SWIPE_START 0.035f  // (of the screen's height: about 2.5 mm on a phone, so some 20 mm a second)
#define SWIPE_REST 0.007f
#define SWIPE_REST_MS 150
static bool aim_holds(int c) { return c == C_ICON + I_BOW || c == C_ICON + I_R; }
static void swipe_step(int f, float px, float py, uint64_t now) {  // (t_lock held; px, py: where the finger was since the last)
    auto &g = fingers[f];
    float k = 1 - expf(-(float)(now - g.a_ms) / SWIPE_MS);
    g.a_ms = now;
    g.ax += (px - g.ax) * k, g.ay += (py - g.ay) * k;
    float far = hypotf(g.x - g.ax, g.y - g.ay);
    if (far > disp_h * (g.slid ? SWIPE_REST : SWIPE_START)) g.slid = true, g.rest_ms = now;
    else if (g.slid && now - g.rest_ms >= SWIPE_REST_MS) g.slid = false;
}

static void recompute(void) {  // (t_lock held; also once a frame: the power's hold, the taps' pulses)
    uint64_t b = 0, now = SDL_GetTicks();
    int aim = -1;  // (icon layout) the finger whose drag tilts the right stick: the bow, throw, weapon, shield
    int wheel = -1;  // (the power's, held into the rune wheel: wheel_steps)
    bool wheel_start = false;
    if (icons_on) rune_now = gdt_rune(&runes_owned);
    fan_open = false;
    bow_held = bow_drawn = false;
    int pick = -1;  // (a picker's finger: its drag picks, before the bow's aims)
    bool cam_hold = false;  // (a finger has the camera by its travel)
    for (int i = 0; i < nfingers && !editing; i++) {
        int c = fingers[i].ctl;
        if (c == C_RSTICK && fingers[i].cam) cam_hold = true;
        if (c >= 0 && c < 16) b |= 1ull << c;
        if (c < C_ICON || c >= C_ICON + I_N) continue;
        int k = c - C_ICON;
        if (k == I_POWER) {
            bool start = !fingers[i].wheel && now - fingers[i].t0 >= POWER_HOLD_MS;
            if (start) fingers[i].wheel = true;
            if (fingers[i].wheel && rune_now >= 0 && rune_goal < 0) fan_open = true, fan_update(fingers[i].x, fingers[i].y);
            else if (fingers[i].wheel && rune_now < 0) b |= 1ull << TB_UP, wheel = i, wheel_start = start;
            continue;
        }
        if (IC[k].bit >= 0 && IC[k].bit < 16) b |= 1ull << IC[k].bit;
        if (k == I_WEAPON || k == I_SHIELD || k == I_ARROWS) aim = pick = i;
        if (dpad_picks(k)) {  // (touch_dpad: its left, right and up open the game's pickers, as the icons for them do)
            if (k == I_PUSH) wheel_start = !fingers[i].wheel, fingers[i].wheel = true, wheel = i;
            else aim = pick = i;
        }
        if (aim_holds(c) && g_settings.motion) swipe_step(i, fingers[i].x, fingers[i].y, now);
        if (aim_holds(c) && (!g_settings.motion || fingers[i].slid)) {
            if (fingers[i].cam) cam_hold = true;  // (its travel: the motion event)
            else aim = i;
        }
        if (k == I_BOW || k == I_R) bow_held = true;
        if (k == I_BOW) bow_drawn = true;
    }
    if (pick >= 0) aim = pick;
    if (surf_a_at && now >= surf_a_at) pulse_until[TB_A] = now + PULSE_MS, surf_a_at = 0;  // (shield surfing: A in the air)
    for (int i = 0; i < 16; i++) if (pulse_until[i] > now) b |= 1ull << i;
    b |= hold_frame(now, pick >= 0 || wheel >= 0 || rune_goal >= 0 || now < keep_icons_until);
    bool goal = goal_step(now);
    if (goal) b |= 1ull << TB_UP;
    g_touch_buttons = b;
    // (a picker or the rune wheel held: the right stick is theirs)
    cam_busy = goal || wheel >= 0 || pick >= 0;
    touch_cam_hold(cam_hold && !cam_busy);
    if (goal) { aiming = true; return; }
    // (the wheel: by a finger on the right half where there is one - with the d-pad always on screen, touch_dpad, the left thumb
    // holds it open and the right one picked nothing - else by the finger that holds it)
    if (wheel >= 0) { wheel_steps(stick[1].on ? stick[1].kx : fingers[wheel].x, stick[1].on, wheel_start, now); aiming = true; return; }
    // Another finger on the right half (the camera's) while one holds a control: the game's pickers (weapon, shield)
    // take its drag as a held stick, from where it landed - the camera's speed-driven tilt picked nothing; with the
    // bow or a throw it keeps turning the camera (drag_frame)
    int ak = aim >= 0 ? fingers[aim].ctl - C_ICON : -1;
    bool picker = ak == I_WEAPON || ak == I_SHIELD || ak == I_ARROWS || ak == I_MLEFT || ak == I_MRIGHT;
    float ox = 0, oy = 0;  // (the drag that tilts it)
    if (aim >= 0 && stick[1].on && picker) ox = stick[1].kx - stick[1].cx, oy = stick[1].ky - stick[1].cy;
    else if (aim >= 0 && !stick[1].on && !picker && g_settings.motion) ox = fingers[aim].x - fingers[aim].ax, oy = fingers[aim].y - fingers[aim].ay;
    else if (aim >= 0 && !stick[1].on) ox = fingers[aim].x - fingers[aim].sx, oy = fingers[aim].y - fingers[aim].sy;
    else aim = -1;
    if (aim >= 0) {  // the drag from where the finger landed: full at 70% of a stick's radius, past a small dead zone
        // (with motion controls on, the bow's and a throw's speed: swipe_step)
        // (the bow and a throw: full at 1.3 stick radii, over touch_aim_sens - 0.7 turned the aim too fast; the pickers: 0.7)
        float sens = g_settings.touch_aim_sens > 0.1f ? g_settings.touch_aim_sens : 1.0f;
        float R = stick_radius() * (picker ? 0.7f : 1.3f / sens), dx = ox / R, dy = oy / R;
        float m = sqrtf(dx * dx + dy * dy), k = m < 0.1f ? 0 : fminf(1, (m - 0.1f) / 0.9f) / m;
        g_touch_rx = (int32_t)(dx * k * 32767), g_touch_ry = (int32_t)(-dy * k * 32767);
        aiming = true;
    } else if (aiming) {
        aiming = false;
        if (!stick[1].on) g_touch_rx = 0, g_touch_ry = 0;
    }
}

// (icon layout) a finger off an icon control: a tap shorter than PULSE_MS keeps its button that long; the power's
// tap is L, sent now (none when it was held into the rune wheel, nor when the touch was cancelled). While the game
// looks for an amiibo (the amiibo rune out, aimed), the tap that would put the rune away opens the menu on the amiibo
// picker instead (true: the caller opens it, after the lock)
static bool icon_release(int f, bool cancelled) {  // (t_lock held)
    int c = fingers[f].ctl;
    if (editing || c < C_ICON || c >= C_ICON + I_N) return false;
    int k = c - C_ICON;
    uint64_t now = SDL_GetTicks();
    if (k == I_POWER) {
        if (!fingers[f].wheel && !cancelled && nfp_reader_state() == 1) { fan_open = false; return true; }
        if (!fingers[f].wheel && !cancelled) pulse_until[TB_L] = now + PULSE_MS;
        if (fingers[f].wheel && fan_open && !cancelled && fan_sel >= 0 && fan_items[fan_sel] != rune_now) {  // (the fan's pick)
            rune_goal = fan_items[fan_sel], goal_start = now, goal_done = 0, flick_until = flick_gap_until = 0;
            goal_steps = wheel_place(rune_goal) - wheel_place(rune_now);
            fprintf(stderr, "[touch] rune fan: %d -> %d (%d steps)\n", rune_now, rune_goal, goal_steps);
        }
        fan_open = false;
    }
    else if (IC[k].bit >= 0 && IC[k].bit < 16 && now - fingers[f].t0 < PULSE_MS) pulse_until[IC[k].bit] = fingers[f].t0 + PULSE_MS;
    // (mode_check: the icon layout stays until the game is back in the world - at most 5 s - unless a real menu follows)
    if (k == I_WEAPON || k == I_SHIELD || k == I_ARROWS || dpad_picks(k) || (k == I_POWER && fingers[f].wheel)) keep_icons_until = now + 5000;
    if (k == I_INVENTORY || k == I_MAP) keep_icons_until = 0;
    if (k == I_BLOCK) block_up_ms = now;  // (a second touch soon: shield surfing)
    return false;
}

static void release_all(void) {
    pthread_mutex_lock(&t_lock);
    bool voice_held = false;
    for (int i = 0; i < nfingers; i++) voice_held |= fingers[i].ctl == C_VOICE;
    nfingers = 0;
    stick_release(0);
    stick_release(1);
    memset(pulse_until, 0, sizeof pulse_until), surf_a_at = 0;
    aiming = false, fan_open = false, rune_goal = -1, cam_busy = false;
    latched = 0, autorun = run_lock = false;
    touch_cam_reset();
    g_touch_buttons = 0;
    pthread_mutex_unlock(&t_lock);
    if (voice_held) coop_voice_touch_input(-1);
}

// The layout in use changes (into the world, into a menu): nothing held over from the other one. But the game's
// pickers held open from the icon layout (weapon, shield, the rune wheel) count as its menus: the icon layout stays
// while a finger is on one of its controls, and after a picker's is lifted until the game is back in the world (icon_release)
static void mode_check(void) {
    bool m = icons_wanted();
    if (icons_on && !m && !editing) {
        bool held = false;
        pthread_mutex_lock(&t_lock);
        for (int i = 0; i < nfingers; i++) held |= fingers[i].ctl >= C_ICON && fingers[i].ctl < C_ICON + I_N;
        pthread_mutex_unlock(&t_lock);
        if (held || rune_goal >= 0 || SDL_GetTicks() < keep_icons_until) return;  // (also the fan stepping the wheel)
    }
    if (m && rune_goal < 0) keep_icons_until = 0;  // (back in the world: the picker has closed)
    if (m != icons_on) release_all(), icons_on = m;
}

// The on-screen controls are up (no controller, the setting on): the game's minimap group goes up to the top right,
// out of the buttons' way (hle/widescreen.c widescreen_hud_top); with a controller it stays where the game puts it
extern "C" bool touch_hud_top(void) { return !hide_auto && g_settings.touch_controls && g_settings.touch_minimap_top; }

// ---- layout editing (the Controls tab)
extern "C" bool touch_edit_available(void) {  // the overlay is up (in game): there is something to drag
    return SDL_GetTicks() - last_draw_ms < 500 && g_settings.touch_controls;
}

// Editing a layout (the Controls tab): icons 1 the icon layout, 0 the classic one, -1 the one on the screen
extern "C" void touch_edit_begin_layout(int icons) {
    memcpy(edit_pos, g_settings.touch_pos, sizeof edit_pos);
    memcpy(edit_pos2, g_settings.touch_pos2, sizeof edit_pos2);
    memcpy(edit_size, g_settings.touch_size, sizeof edit_size);
    memcpy(edit_size2, g_settings.touch_size2, sizeof edit_size2);
    edit_icons = icons >= 0 ? icons == 1 : g_settings.touch_scheme == 1 && widescreen_world_play();
    edit_sel = -1;
    release_all();
    editing = true;
    icons_on = edit_icons;
    used = true;
    menu_request_close();
}
extern "C" void touch_edit_begin(void) { touch_edit_begin_layout(-1); }

static void edit_end(int how) {  // C_DONE / C_RESET / C_CANCEL; C_SMALLER / C_BIGGER: the selected control's size
    if (how == C_SMALLER || how == C_BIGGER) {
        if (edit_sel < 0) return;
        float *s = edit_icons ? &edit_size2[edit_sel] : &edit_size[edit_sel];
        float v = (*s > 0.1f ? *s : 1.0f) + (how == C_BIGGER ? 0.1f : -0.1f);
        *s = v < 0.5f ? 0.5f : v > 2.0f ? 2.0f : v;
        return;
    }
    if (how == C_RESET) {  // (positions and sizes of the layout being edited)
        if (edit_icons) for (int k = 0; k < I_N; k++) edit_pos2[k][0] = edit_pos2[k][1] = -1, edit_size2[k] = 0;
        else for (int k = 0; k < K_N; k++) edit_pos[k][0] = edit_pos[k][1] = -1, edit_size[k] = 0;
        return;  // (still editing: the defaults on the screen)
    }
    if (how == C_DONE) {
        if (edit_icons) memcpy(g_settings.touch_pos2, edit_pos2, sizeof edit_pos2), memcpy(g_settings.touch_size2, edit_size2, sizeof edit_size2);
        else memcpy(g_settings.touch_pos, edit_pos, sizeof edit_pos), memcpy(g_settings.touch_size, edit_size, sizeof edit_size);
        settings_save();
    }
    release_all();
    editing = false;
    edit_sel = -1;
}

extern "C" void touch_layout_reset(void) {
    for (int k = 0; k < K_N; k++) g_settings.touch_pos[k][0] = g_settings.touch_pos[k][1] = -1, g_settings.touch_size[k] = 0;
    for (int k = 0; k < I_N; k++) g_settings.touch_pos2[k][0] = g_settings.touch_pos2[k][1] = -1, g_settings.touch_size2[k] = 0;
    settings_save();
}

// The layout was replaced under the editor's feet (a settings import): drop what is being edited, so Done can't write
// the old one back, and the held buttons with their old places
extern "C" void touch_layout_replaced(void) {
    editing = false;
    edit_sel = -1;
    release_all();
}

extern "C" bool touch_controls_visible(void) {
    // a controller connected before the game started (its ADDED event went to the start screen): checked here too,
    // a few times a second
    static _Atomic uint64_t checked_ms;
    uint64_t now = SDL_GetTicks();
    if (now - checked_ms > 250) {
        checked_ms = now;
        bool pad = input_pad_present();
        if (pad && !hide_auto) release_all();
        hide_auto = pad;
    }
    return editing || (!hide_auto && !menu_input_captured() && g_settings.touch_controls);
}

// ---- the performance overlay (ui/perf_overlay.mm), dragged with a finger anywhere on the screen - with or without the
// on-screen controls (a controller connected) - and kept there (g_settings.overlay_pos); LASRecompAndroid's
extern float g_perf_rect[4];  // where it was last drawn (pixels)
static SDL_FingerID overlay_finger;
static bool overlay_dragging;
static float overlay_dx, overlay_dy;

// A double tap on it (two short touches that barely move, within 350 ms) switches compact / detailed (Swap2-Native's)
static float overlay_x0, overlay_y0;
static uint64_t overlay_down_ms, overlay_last_tap_ms;

static bool overlay_drag(const SDL_Event *e, float x, float y) {  // true: the finger is the overlay's
    if (e->type == SDL_EVENT_FINGER_DOWN) {
        const float *r = g_perf_rect;
        if (overlay_dragging || !g_settings.show_fps || r[2] <= 0 || x < r[0] || x > r[0] + r[2] || y < r[1] || y > r[1] + r[3])
            return false;
        overlay_dragging = true, overlay_finger = e->tfinger.fingerID, overlay_dx = r[0] - x, overlay_dy = r[1] - y;
        overlay_x0 = x, overlay_y0 = y, overlay_down_ms = SDL_GetTicks();
        return true;
    }
    if (!overlay_dragging || e->tfinger.fingerID != overlay_finger) return false;
    float nx = (x + overlay_dx) / disp_w, ny = (y + overlay_dy) / disp_h;  // (perf_overlay.mm keeps it on the screen)
    g_settings.overlay_pos[0] = nx < 0 ? 0 : nx > 1 ? 1 : nx;
    g_settings.overlay_pos[1] = ny < 0 ? 0 : ny > 1 ? 1 : ny;
    if (e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
        overlay_dragging = false;
        uint64_t now = SDL_GetTicks();
        float moved = fabsf(x - overlay_x0) + fabsf(y - overlay_y0), slop = (disp_w < disp_h ? disp_w : disp_h) * 0.03f;
        if (e->type == SDL_EVENT_FINGER_UP && moved < slop && now - overlay_down_ms < 300) {  // a tap
            if (overlay_last_tap_ms && now - overlay_last_tap_ms < 350) {
                g_settings.overlay_style = (g_settings.overlay_style + 1) % 3;  // (detailed > compact > the frame rate alone)
                overlay_last_tap_ms = 0;
            } else overlay_last_tap_ms = now;
        } else overlay_last_tap_ms = 0;
        settings_save();
    }
    return true;
}

// SDL events (the UI thread): true when the event was for the on-screen controls.
extern "C" bool touch_controls_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST: release_all(); return false;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (input_pad_usable(e->gdevice.which)) hide_auto = true, release_all();
        return false;
    case SDL_EVENT_GAMEPAD_REMOVED: hide_auto = input_pad_present(); return false;
    case SDL_EVENT_KEY_DOWN:
        if (e->key.scancode == SDL_SCANCODE_AC_BACK && !e->key.repeat) {
            if (editing) { edit_end(C_CANCEL); return true; }
            if (!menu_input_captured()) { menu_test_open(); return true; }
        }
        return false;
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED: break;
    default: return false;
    }
    if (e->type == SDL_EVENT_FINGER_DOWN) {  // LARECOMP_DEBUG_TAP=1 (diagnosis on a phone, no F9): a third finger down
        static int tap = -1;                  // dumps the next frame (as F9), also with the touch controls off or hidden
        if (tap < 0) tap = getenv("LARECOMP_DEBUG_TAP") != NULL;
        int n = 0;
        if (tap) SDL_free(SDL_GetTouchFingers(e->tfinger.touchID, &n));
        extern volatile int g_debug_frame_request;  // (hle/input.c)
        if (n == 3) g_debug_frame_request = 1, fprintf(stderr, "[touch] debug frame requested\n");
    }
    if (!editing && !menu_input_captured() && overlay_drag(e, e->tfinger.x * disp_w, e->tfinger.y * disp_h)) return true;
    if (!editing && (menu_input_captured() || !g_settings.touch_controls || hide_auto)) { release_all(); return false; }  // (the menu's clicks)
    used = true;
    if (e->type == SDL_EVENT_FINGER_DOWN && g_settings.touch_hide_events && !editing) {
        event_show_until = SDL_GetTicks() + EVENT_SHOW_MS;
        if (event_hidden) { event_hidden = false; return true; }  // (it only brings the controls back)
    }
    float x = e->tfinger.x * disp_w, y = e->tfinger.y * disp_h;
    mode_check();
    pthread_mutex_lock(&t_lock);
    int f = -1;
    for (int i = 0; i < nfingers; i++) if (fingers[i].id == e->tfinger.fingerID) f = i;
    int act = C_NONE;  // (after the lock: menu / the edit bar)
    int voice_action = 2;
    if (e->type == SDL_EVENT_FINGER_DOWN && f < 0 && nfingers < 10) {
        int k = -1, ctl;
        if (!editing && voice_button_hit(x, y) && (coop_voice_touch_state() & VOICE_TOUCH_VISIBLE)) {
            ctl = C_VOICE;
            for (int i = 0; i < nfingers; i++) if (fingers[i].ctl == C_VOICE) ctl = C_NONE;
            if (ctl == C_VOICE) voice_action = 1;
        } else {
            ctl = hit(x, y, &k);
        }
        int s = ctl == C_STICK ? 0 : ctl == C_RSTICK ? 1 : -1;
        if (s >= 0 && stick[s].on && !editing) ctl = C_NONE, s = -1;  // (one finger per stick)
        float cx, cy;
        if (k >= 0 && icons_on) pos_of2(k, &cx, &cy);
        else if (k >= 0) pos_of(k, &cx, &cy);
        else cx = x, cy = y;
        fingers[nfingers] = {e->tfinger.fingerID, ctl, x, y, cx - x, cy - y, x, y, SDL_GetTicks(), false, false, false, x, y, SDL_GetTicks(), 0};
        // (the camera by its travel: a drag on the right half, and the bow's and the throw's)
        if (!editing && touch_cam_live())
            fingers[nfingers].cam = (ctl == C_RSTICK && drag_camera()) || ctl == C_ICON + I_BOW || ctl == C_ICON + I_R;
        if (ctl == C_STICK && !editing) autorun = false;  // (the stick again)
        // (not with a tap keeping the shield up: two taps are on and off, and both thumbs are free to jump and press A)
        if (!editing && ctl == C_ICON + I_BLOCK && !g_settings.touch_lock_toggle && SDL_GetTicks() - block_up_ms < SURF_TAP_MS) {  // (shield surfing)
            uint64_t now = SDL_GetTicks();
            pulse_until[TB_X] = now + PULSE_MS, surf_a_at = now + SURF_A_MS;
        }
        if (editing && k >= 0 && ctl != C_NONE && !is_bar(ctl))  // (dragging layout entry k, now the one - / + resize)
            fingers[nfingers].ctl = (icons_on ? C_EDIT2 : 200) + k, edit_sel = k;
        nfingers++;
        if (!editing && s >= 0) {
            stick[s].on = true;
            stick[s].cx = stick[s].kx = x, stick[s].cy = stick[s].ky = y;
            if (s == 1 && drag_camera()) drag_dx = drag_dy = drag_vx = drag_vy = 0;
            else stick_update(s);
        }
        if (ctl == C_MENU && !editing) act = C_MENU;
        if (ctl == TB_L && !editing && nfp_reader_state() == 1)  // (the classic layout's L: the amiibo's, as the power's)
            fingers[nfingers - 1].ctl = C_NONE, act = C_MENU;
        if (is_bar(ctl)) act = ctl;
    } else if (e->type == SDL_EVENT_FINGER_MOTION && f >= 0) {
        float px = fingers[f].x, py = fingers[f].y;
        fingers[f].x = x, fingers[f].y = y;
        if (fingers[f].ctl == C_VOICE && !voice_button_hit(x, y)) {
            fingers[f].ctl = C_NONE;
            voice_action = -1;
        }
        if (fingers[f].ctl == C_ICON + I_BLOCK && !editing) {
            // Parry (the game's: A with the shield up): the finger slid some way, any way - the shield stays up; again
            // from where it got to, as it slides again - not sooner than PARRY_MS after the last: a parry each slide would
            // beat any timing
            static uint64_t parry_ms;
            uint64_t now = SDL_GetTicks();
            float dx = x - fingers[f].sx, dy = y - fingers[f].sy, r = radius2(I_BLOCK) * 0.6f;
            if (dx * dx + dy * dy > r * r) {
                if (now - parry_ms > PARRY_MS) pulse_until[TB_A] = now + PULSE_MS, parry_ms = now;
                fingers[f].sx = x, fingers[f].sy = y, fingers[f].slid = true;
            }
        }
        if (aim_holds(fingers[f].ctl) && g_settings.motion && !editing) swipe_step(f, px, py, SDL_GetTicks());
        if (fingers[f].cam && !editing && !cam_busy) {  // (its travel turns the camera: cam_drag)
            bool aims = fingers[f].ctl != C_RSTICK;
            // (motion controls on and the finger doesn't swipe, or a finger on the camera: those aim)
            if (!aims || ((!g_settings.motion || fingers[f].slid) && !stick[1].on)) cam_drag(x - px, y - py, aims);
        }
        if (fingers[f].ctl == C_RSTICK && drag_camera()) {  // (its travel: drag_frame turns it into the tilt)
            drag_dx += x - px, drag_dy += y - py;
            stick[1].kx = x, stick[1].ky = y;
        } else if (fingers[f].ctl >= C_EDIT2 || (fingers[f].ctl >= 200 && fingers[f].ctl < 200 + K_N)) {
            // (editing) the control follows the finger, kept on the screen
            bool two = fingers[f].ctl >= C_EDIT2;
            float *p = two ? edit_pos2[fingers[f].ctl - C_EDIT2] : edit_pos[fingers[f].ctl - 200];
            float nx = (x + fingers[f].dx) / disp_w, ny = (y + fingers[f].dy) / disp_h;
            p[0] = nx < 0.02f ? 0.02f : nx > 0.98f ? 0.98f : nx;
            p[1] = ny < 0.03f ? 0.03f : ny > 0.97f ? 0.97f : ny;
        } else if ((fingers[f].ctl == C_STICK || fingers[f].ctl == C_RSTICK) && !editing) {
            int s = fingers[f].ctl == C_RSTICK;
            stick[s].kx = x, stick[s].ky = y;
            stick_update(s);
        }
    } else if ((e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) && f >= 0) {
        hold_release(f, e->type == SDL_EVENT_FINGER_CANCELED);
        if ((fingers[f].ctl == C_STICK || fingers[f].ctl == C_RSTICK) && !editing) stick_release(fingers[f].ctl == C_RSTICK);
        if (fingers[f].ctl == C_VOICE)
            voice_action = e->type == SDL_EVENT_FINGER_UP && voice_button_hit(x, y) ? 0 : -1;
        if (icon_release(f, e->type == SDL_EVENT_FINGER_CANCELED)) act = C_MENU;
        fingers[f] = fingers[--nfingers];
    }
    recompute();
    pthread_mutex_unlock(&t_lock);
    if (voice_action != 2) coop_voice_touch_input(voice_action);
    if (act == C_MENU) { release_all(); menu_test_open(); }
    else if (act >= C_DONE) edit_end(act);
    return true;
}

// One persistent atlas in the menu's ImGui context (the context survives game reboots).
// Transparent frame holes let the existing fill and opacity settings show through.
static ImTextureID touch_skin;
static void load_touch_skin(void) {
    static bool attempted;
    if (attempted) return;
    attempted = true;
    char path[1100];
    if (!rt_resource("sheikah-touch-atlas.png", "assets/artwork/sheikah-touch-atlas-v1.png", path, sizeof path)) return;
    SDL_Surface *source = SDL_LoadPNG(path);
    SDL_Surface *rgba = source ? SDL_ConvertSurface(source, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (source) SDL_DestroySurface(source);
    if (!rgba) return;
    std::vector<uint8_t> pixels((size_t)rgba->w * rgba->h * 4);
    for (int y = 0; y < rgba->h; y++)
        memcpy(pixels.data() + (size_t)y * rgba->w * 4,
               (const uint8_t *)rgba->pixels + (size_t)y * rgba->pitch, (size_t)rgba->w * 4);
    touch_skin = (ImTextureID)vk_imgui_texture_rgba(pixels.data(), rgba->w, rgba->h);
    if (touch_skin) fprintf(stderr, "[touch] Sheikah skin loaded (%dx%d)\n", rgba->w, rgba->h);
    SDL_DestroySurface(rgba);
}

// ---- the icon layout's pictures. The actions' (jump, sprint, crouch, whistle, inventory): one strip of five 256-pixel
// squares (assets/artwork/touch-actions-v1.png, from design/touch-controls-concept's atlas)
enum { ACT_JUMP, ACT_SPRINT, ACT_CROUCH, ACT_WHISTLE, ACT_BAG, ACT_N };
static ImTextureID act_tex;
static ImTextureID texture_from_png(const char *name, const char *dev_rel) {
    char path[1100];
    if (!rt_resource(name, dev_rel, path, sizeof path)) return 0;
    SDL_Surface *source = SDL_LoadPNG(path);
    SDL_Surface *rgba = source ? SDL_ConvertSurface(source, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (source) SDL_DestroySurface(source);
    if (!rgba) return 0;
    std::vector<uint8_t> pixels((size_t)rgba->w * rgba->h * 4);
    for (int y = 0; y < rgba->h; y++)
        memcpy(pixels.data() + (size_t)y * rgba->w * 4, (const uint8_t *)rgba->pixels + (size_t)y * rgba->pitch, (size_t)rgba->w * 4);
    ImTextureID t = (ImTextureID)vk_imgui_texture_rgba(pixels.data(), rgba->w, rgba->h);
    SDL_DestroySurface(rgba);
    return t;
}

// The game's own item icons (UI/StockItem/<item>.sbitemico in its RomFS: a Yaz0-compressed BNTX of one RGBA8 texture,
// 144x144, in the GPU's block-linear layout), read from the player's game files - never shipped
enum { GI_SWORD, GI_BOW, GI_SHIELD, GI_SLATE, GI_BOMB, GI_N };
static const char *const gi_item[GI_N] = {"Weapon_Sword_070", "Weapon_Bow_036", "Weapon_Shield_030", "Obj_DRStone_Get",
                                          "Obj_RemoteBombBall"};
static ImTextureID gi_tex[GI_N];

static std::vector<uint8_t> yaz0(const uint8_t *s, size_t n) {
    std::vector<uint8_t> out;
    if (n < 16 || memcmp(s, "Yaz0", 4)) return out;
    size_t size = (size_t)s[4] << 24 | (size_t)s[5] << 16 | (size_t)s[6] << 8 | s[7], i = 16;
    if (size > (64u << 20)) return out;
    out.resize(size);
    size_t o = 0;
    while (o < size && i < n) {
        uint8_t code = s[i++];
        for (int b = 0; b < 8 && o < size && i < n; b++, code <<= 1) {
            if (code & 0x80) { out[o++] = s[i++]; continue; }
            if (i + 1 >= n) break;
            size_t b1 = s[i++], b2 = s[i++], dist = ((b1 & 0xF) << 8 | b2) + 1, len = b1 >> 4;
            if (!len) { if (i >= n) break; len = (size_t)s[i++] + 0x12; } else len += 2;
            if (dist > o) { out.clear(); return out; }
            for (; len-- && o < size; o++) out[o] = out[o - dist];
        }
    }
    if (o < size) out.clear();
    return out;
}

// A BNTX's first texture as RGBA (its RGBA8 formats only)
static bool bntx_rgba(const std::vector<uint8_t> &f, std::vector<uint8_t> &px, uint32_t *w, uint32_t *h) {
    size_t base = 0;
    while (base + 8 <= f.size() && memcmp(&f[base], "BNTX\0\0\0\0", 8)) base++;
    auto u32 = [&](size_t o) { uint32_t v = 0; if (base + o + 4 <= f.size()) memcpy(&v, &f[base + o], 4); return v; };
    auto u64 = [&](size_t o) { uint64_t v = 0; if (base + o + 8 <= f.size()) memcpy(&v, &f[base + o], 8); return v; };
    if (base + 0x30 > f.size()) return false;
    uint64_t ti = u64(u64(0x28));
    if (!ti || base + ti + 0x78 > f.size() || memcmp(&f[base + ti], "BRTI", 4)) return false;
    uint32_t fmt = u32(ti + 0x1C), bh = u32(ti + 0x34);
    *w = u32(ti + 0x24), *h = u32(ti + 0x28);
    uint64_t data = u64(u64(ti + 0x70));
    if ((fmt >> 8) != 0x0B || !*w || !*h || *w > 1024 || *h > 1024 || bh > 5) return false;  // (R8G8B8A8)
    uint32_t pitch = *w * 4, wg = (pitch + 63) / 64;
    px.assign((size_t)pitch * *h, 0);
    for (uint32_t y = 0; y < *h; y++)
        for (uint32_t x = 0; x < pitch; x++) {  // (x in bytes: the GOB layout, as tools/export_watch_map.py)
            uint32_t gy = y >> 3;
            uint64_t a = ((uint64_t)(gy >> bh) * wg + (x >> 6)) * (512u << bh) + (gy & ((1u << bh) - 1)) * 512 +
                         ((x & 63) >> 5) * 256 + ((y & 7) >> 1) * 64 + (((x & 63) >> 4) & 1) * 32 + (y & 1) * 16 + (x & 15);
            if (base + data + a >= f.size()) return false;
            px[(size_t)y * pitch + x] = f[base + data + a];
        }
    return true;
}

// An item's icon as RGBA (UI/StockItem/<item>.sbitemico): ICON_OK, ICON_ABSENT (not in the RomFS, or not an icon we
// read), ICON_RETRY (the RomFS not open yet, or a read that failed)
static int read_item_icon(const char *item, std::vector<uint8_t> &px, uint32_t *w, uint32_t *h) {
    char path[128];
    snprintf(path, sizeof path, "UI/StockItem/%s.sbitemico", item);
    size_t n = 0;
    int why = 0;
    uint8_t *raw = fs_romfs_read_ex(path, &n, &why);
    if (!raw) return why == FS_ROMFS_ABSENT ? ICON_ABSENT : ICON_RETRY;
    std::vector<uint8_t> f = yaz0(raw, n);
    free(raw);
    return bntx_rgba(f, px, w, h) ? ICON_OK : ICON_ABSENT;
}
static ImTextureID decode_item_icon(const char *item) {  // (a fixed icon, kept: 0 - not there, not decoded)
    std::vector<uint8_t> px;
    uint32_t w, h;
    return read_item_icon(item, px, &w, &h) == ICON_OK ? (ImTextureID)vk_imgui_texture_rgba(px.data(), (int)w, (int)h) : 0;
}

// The equipped weapon, bow, shield and rune (hle/pouch.c), by actor name: their icons through icon_cache.h - at most
// ICON_CACHE_MAX names and ICON_BYTES of images, the least recently drawn replaced first (a DLC item or one not read:
// the fixed icon stays). Tests: LARECOMP_ICON_CAP=<n> fewer entries, LARECOMP_ICON_STATS=1 the counts every 600 frames,
// LARECOMP_ICON_CYCLE=<frames>:<item>,<item>,... the weapon shown as each item in turn.
enum { ICON_BYTES = 8 << 20 };  // (144 pixels square: ~81 KB each)
extern "C" bool pouch_equipped(char out[4][64]);
static char equipped[4][64];
static IconCache icons;
static struct { uint64_t reads, decoded, uploads, upload_failed; } icon_io;
static IconLoad load_item_icon(void *, const char *item) {
    IconLoad r = {ICON_RETRY, 0, 0};
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    icon_io.reads++;
    r.result = read_item_icon(item, px, &w, &h);
    if (r.result != ICON_OK) return r;
    icon_io.decoded++;
    r.tex = vk_imgui_texture_rgba_dyn(px.data(), (int)w, (int)h);
    if (!r.tex) { icon_io.upload_failed++; r.result = ICON_RETRY; return r; }
    icon_io.uploads++;
    r.bytes = (uint64_t)w * h * 4;
    return r;
}
static void drop_item_icon(void *, uint64_t tex) { vk_imgui_texture_drop(tex); }
static ImTextureID item_icon(const char *item) {
    static bool init;
    if (!init) {
        init = true;
        const char *e = getenv("LARECOMP_ICON_CAP");
        icons.cap = e && atoi(e) > 0 ? atoi(e) : ICON_CACHE_MAX;
        icons.max_bytes = ICON_BYTES;
    }
    // (the RomFS generation read once a frame: a remount in the middle of one is seen at the next, so the images asked
    // for earlier in this frame - drawn by it and by its frame-generation repeats - are never the ones dropped)
    uint64_t frame = (uint64_t)ImGui::GetFrameCount();
    static uint64_t gen_frame = ~0ull;
    static uint32_t gen;
    if (frame != gen_frame) gen_frame = frame, gen = fs_romfs_generation();
    return (ImTextureID)icon_cache_get(&icons, item, frame, SDL_GetTicks(), gen, load_item_icon, drop_item_icon, NULL);
}
// (each frame, before the icons are asked for) dropped images whose frames are done; LARECOMP_ICON_STATS, LARECOMP_ICON_CYCLE
static void item_icons_frame(void) {
    vk_imgui_textures_collect();
    static int stats = -1, cycle_frames;
    static std::vector<std::string> cycle;
    if (stats < 0) {
        stats = getenv("LARECOMP_ICON_STATS") != NULL;
        const char *c = getenv("LARECOMP_ICON_CYCLE");
        if (c && atoi(c) > 0 && strchr(c, ':')) {
            cycle_frames = atoi(c);
            for (const char *p = strchr(c, ':') + 1; *p;) {
                const char *q = strchr(p, ',');
                size_t len = q ? (size_t)(q - p) : strlen(p);
                if (len && len < 64) cycle.emplace_back(p, len);
                p += len + (q ? 1 : 0);
            }
            fprintf(stderr, "[touch] icon test: the weapon cycles through %zu items, %d frames each\n", cycle.size(), cycle_frames);
        }
    }
    uint64_t f = (uint64_t)ImGui::GetFrameCount();
    if (!cycle.empty()) snprintf(equipped[0], sizeof equipped[0], "%s", cycle[(f / cycle_frames) % cycle.size()].c_str());
    if (stats && f % 600 == 0) {
        uint32_t live, dying;
        uint64_t live_b, dying_b;
        vk_imgui_textures_stats(&live, &live_b, &dying, &dying_b);
        const IconStats &s = icons.st;
        fprintf(stderr, "[touch] icons f%llu: entries %d/%d (%llu KB) asks %llu hits %llu misses %llu loads %llu (ok %llu absent "
                "%llu retry %llu) evicted %llu no_slot %llu invalidated %llu | reads %llu decoded %llu uploads %llu failed %llu "
                "| images live %u (%llu KB) dropped-pending %u (%llu KB)\n",
                (unsigned long long)f, icons.n, icons.cap, (unsigned long long)(icons.bytes >> 10),
                (unsigned long long)s.asks, (unsigned long long)s.hits, (unsigned long long)s.misses,
                (unsigned long long)s.loads, (unsigned long long)s.ok, (unsigned long long)s.absent,
                (unsigned long long)s.retry, (unsigned long long)s.evicted, (unsigned long long)s.no_slot,
                (unsigned long long)s.invalidated, (unsigned long long)icon_io.reads, (unsigned long long)icon_io.decoded,
                (unsigned long long)icon_io.uploads, (unsigned long long)icon_io.upload_failed, live,
                (unsigned long long)(live_b >> 10), dying, (unsigned long long)(dying_b >> 10));
    }
}
static void poll_equipped(void) {  // twice a second
    static uint64_t last;
    uint64_t now = SDL_GetTicks();
    if (now - last < 500) return;
    last = now;
    char e[4][64] = {};
    if (!pouch_equipped(e) || !memcmp(e, equipped, sizeof e)) return;
    memcpy(equipped, e, sizeof equipped);
    fprintf(stderr, "[touch] equipped: %s, %s, %s, %s\n", e[0][0] ? e[0] : "-", e[1][0] ? e[1] : "-", e[2][0] ? e[2] : "-",
            e[3][0] ? e[3] : "-");
}

static void load_icon_art(void) {
    static bool act_tried;
    if (!act_tried) {
        act_tried = true;
        act_tex = texture_from_png("touch-actions.png", "assets/artwork/touch-actions-v1.png");
    }
    // (the game's: once its RomFS is open - a few tries, a second apart)
    static int tries;
    static uint64_t last_ms;
    uint64_t now = SDL_GetTicks();
    if (tries >= 5 || now - last_ms < 1000) return;
    bool missing = false;
    for (int i = 0; i < GI_N; i++) missing |= !gi_tex[i];
    if (!missing) return;
    last_ms = now;
    if (!fs_romfs_generation()) return;  // (not open yet: not a try)
    tries++;
    for (int i = 0; i < GI_N; i++) {
        if (gi_tex[i]) continue;
        gi_tex[i] = decode_item_icon(gi_item[i]);
        fprintf(stderr, "[touch] icon %s: %s\n", gi_item[i], gi_tex[i] ? "loaded" : "not there yet");
    }
}

enum { SKIN_BUTTON, SKIN_SHOULDER, SKIN_STICK, SKIN_KNOB };
static bool skin_image(ImDrawList *dl, int sprite, ImVec2 a, ImVec2 b, ImU32 tint) {
    if (!touch_skin) return false;
    // Pixel bounds of the four independent drawings in the original 1254-square atlas.
    static const float bounds[4][4] = {{24, 26, 602, 562}, {633, 185, 1247, 412},
                                      {22, 617, 606, 1187}, {706, 677, 1175, 1138}};
    const float *uv = bounds[sprite];
    dl->AddImage(touch_skin, a, b, ImVec2(uv[0] / 1254, uv[1] / 1254),
                 ImVec2(uv[2] / 1254, uv[3] / 1254), tint);
    return true;
}

static void sheikah_eye(ImDrawList *dl, ImVec2 p, float r, ImU32 color) {
    float w = r * 0.55f, h = r * 0.22f, stroke = fmaxf(1, r * 0.06f);
    dl->PathLineTo(ImVec2(p.x - w, p.y));
    dl->PathBezierCubicCurveTo(ImVec2(p.x - w * 0.35f, p.y - h * 1.8f),
                              ImVec2(p.x + w * 0.35f, p.y - h * 1.8f), ImVec2(p.x + w, p.y));
    dl->PathBezierCubicCurveTo(ImVec2(p.x + w * 0.35f, p.y + h * 1.8f),
                              ImVec2(p.x - w * 0.35f, p.y + h * 1.8f), ImVec2(p.x - w, p.y));
    dl->PathStroke(color, ImDrawFlags_Closed, stroke);
    dl->AddCircle(p, r * 0.15f, color, 16, stroke);
    for (int i = -1; i <= 1; i++) {
        float x = p.x + i * r * 0.28f, y = p.y - r * 0.38f;
        dl->AddTriangleFilled(ImVec2(x - r * 0.08f, y), ImVec2(x + r * 0.08f, y),
                              ImVec2(x, y - r * 0.18f), color);
    }
    dl->AddTriangleFilled(ImVec2(p.x - r * 0.09f, p.y + h), ImVec2(p.x + r * 0.09f, p.y + h),
                          ImVec2(p.x, p.y + r * 0.66f), color);
}

// Two curved arrows around a control (the weapon and shield pickers): a swap
static void swap_arrows(ImDrawList *dl, ImVec2 p, float r, ImU32 col) {
    float t = fmaxf(1.5f, r * 0.09f), rr = r * 0.86f;
    for (int i = 0; i < 2; i++) {
        float a0 = i ? 0.35f : 3.49f, a1 = a0 + 1.6f;  // (radians: one upper right, one lower left)
        dl->PathArcTo(p, rr, a0, a1, 16);
        dl->PathStroke(col, 0, t);
        float ex = p.x + cosf(a1) * rr, ey = p.y + sinf(a1) * rr, tx = -sinf(a1), ty = cosf(a1), h = r * 0.2f;
        dl->AddTriangleFilled(ImVec2(ex + tx * h, ey + ty * h), ImVec2(ex + cosf(a1) * h * 0.6f, ey + sinf(a1) * h * 0.6f),
                              ImVec2(ex - cosf(a1) * h * 0.6f, ey - sinf(a1) * h * 0.6f), col);
    }
}

// The scope (R3): a spyglass
static void spyglass(ImDrawList *dl, ImVec2 p, float r, ImU32 col) {
    float t = fmaxf(1.5f, r * 0.1f);
    dl->AddCircle(ImVec2(p.x - r * 0.12f, p.y - r * 0.12f), r * 0.32f, col, 24, t);
    dl->AddLine(ImVec2(p.x + r * 0.12f, p.y + r * 0.12f), ImVec2(p.x + r * 0.45f, p.y + r * 0.45f), col, t * 1.6f);
}

// The map: a sheet folded in three
static void folded_map(ImDrawList *dl, ImVec2 p, float r, ImU32 col) {
    float t = fmaxf(1.5f, r * 0.08f), w = r * 0.17f, h = r * 0.34f, f = r * 0.11f;
    ImVec2 top[4], bottom[4];
    for (int i = 0; i < 4; i++) {
        float x = p.x + (2 * i - 3) * w, d = i & 1 ? f : -f;
        top[i] = ImVec2(x, p.y - h + d), bottom[i] = ImVec2(x, p.y + h + d);
        dl->AddLine(top[i], bottom[i], col, t);
        if (i) dl->AddLine(top[i - 1], top[i], col, t), dl->AddLine(bottom[i - 1], bottom[i], col, t);
    }
}

// (icon layout) its controls and the left stick; the right one only while a finger holds it
static void draw_icons(ImDrawList *dl, ImFont *font, float alpha, float op, ImU32 fill, ImU32 fill_on, ImU32 line, ImU32 text) {
    load_icon_art();
    poll_equipped();
    item_icons_frame();
    uint32_t pressed = 0;  // (the controls a finger is on)
    pthread_mutex_lock(&t_lock);
    for (int i = 0; i < nfingers; i++)
        if (fingers[i].ctl >= C_ICON && fingers[i].ctl < C_ICON + I_N) pressed |= 1u << (fingers[i].ctl - C_ICON);
    if (latched >> TB_ZL & 1) pressed |= 1u << I_BLOCK;  // (kept held by a tap)
    if (latched >> TB_B & 1) pressed |= 1u << I_SPRINT;
    pthread_mutex_unlock(&t_lock);
    bool riding = place2(I_A) != I_A;
    ImU32 img = IM_COL32(255, 255, 255, (int)(235 * alpha)), cyan = IM_COL32(66, 215, 245, (int)(220 * alpha));
    for (int k = 0; k < I_N; k++) {
        if (k == I_MOVE || !shown2(k)) continue;
        float x, y, r = radius2(k);
        pos_of2(k, &x, &y);
        ImVec2 c(x, y), a(x - r, y - r), b(x + r, y + r);
        dl->AddCircleFilled(c, r, pressed >> k & 1 ? fill_on : fill, 40);
        if (!skin_image(dl, SKIN_BUTTON, a, b, line)) dl->AddCircle(c, r, line, 40, fmaxf(1, r * 0.04f));
        if (k == I_MENU) { sheikah_eye(dl, c, r, IM_COL32(66, 215, 245, (int)(200 * alpha))); continue; }
        if (k == I_CANCEL) {  // (a cross)
            float t = r * 0.38f, w = fmaxf(2.0f, r * 0.12f);
            ImU32 red = IM_COL32(240, 90, 80, (int)(235 * alpha));
            dl->AddLine(ImVec2(x - t, y - t), ImVec2(x + t, y + t), red, w);
            dl->AddLine(ImVec2(x - t, y + t), ImVec2(x + t, y - t), red, w);
            continue;
        }
        if (k >= I_PUSH && k <= I_MRIGHT) {  // (Magnesis's d-pad: an arrow its way, the magnet's cyan)
            static const float dir[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};  // (I_PUSH, I_PULL, I_MLEFT, I_MRIGHT)
            float dx = dir[k - I_PUSH][0], dy = dir[k - I_PUSH][1], t = r * 0.45f;
            dl->AddTriangleFilled(ImVec2(x + dx * t, y + dy * t), ImVec2(x - dx * t * 0.6f - dy * t, y - dy * t * 0.6f + dx * t),
                                  ImVec2(x - dx * t * 0.6f + dy * t, y - dy * t * 0.6f - dx * t), cyan);
            continue;
        }
        int act = (k == I_SPRINT && talk_on()) || (riding && (k == I_SPRINT || k == I_JUMP)) ? -1 : k == I_JUMP ? ACT_JUMP : k == I_SPRINT ? ACT_SPRINT : k == I_CROUCH ? ACT_CROUCH : k == I_WHISTLE ? ACT_WHISTLE
                : k == I_INVENTORY ? ACT_BAG : -1;
        int gi = k == I_ATTACK || k == I_WEAPON ? GI_SWORD : k == I_BOW ? GI_BOW : k == I_BLOCK || k == I_SHIELD ? GI_SHIELD
               : k == I_SLATE ? GI_SLATE : k == I_POWER ? GI_BOMB : -1;
        float box = r * (k == I_BOW ? 0.5f : k == I_WEAPON || k == I_SHIELD || k == I_ARROWS ? 0.52f : 0.66f);  // (half the picture's side)
        ImVec2 ia(x - box, y - box), ib(x + box, y + box);
        // (the equipped item's icon where there is one: the weapon picker shows the bow while it's drawn)
        int eq = k == I_ATTACK || k == I_WEAPON ? (k == I_WEAPON && (pressed >> I_BOW & 1) ? 1 : 0) : k == I_BOW ? 1
               : k == I_BLOCK || k == I_SHIELD ? 2 : k == I_ARROWS ? 3 : -1;
        ImTextureID it = eq >= 0 ? item_icon(equipped[eq]) : 0;
        if (k == I_POWER && rune_now >= 0) it = item_icon(rune_item[rune_now]);  // (the selected rune)
        if (act >= 0 && act_tex) dl->AddImage(act_tex, ia, ib, ImVec2(act / (float)ACT_N, 0), ImVec2((act + 1) / (float)ACT_N, 1), img);
        else if (it) dl->AddImage(it, ia, ib, ImVec2(0, 0), ImVec2(1, 1), img);
        else if (gi >= 0 && gi_tex[gi]) dl->AddImage(gi_tex[gi], ia, ib, ImVec2(0, 0), ImVec2(1, 1), img);
        else if (k == I_SCOPE) spyglass(dl, c, r, text);
        else if (k == I_MAP) folded_map(dl, c, r, text);
        else {  // (no picture: interact and throw, or the game's icons not read yet)
            static const char *const label[I_N] = {"", "L3", ">", "<", "v", "R3", "", "+", "Y", "L", "ZL", "ZR", "X", "B", "A", "R", "", "^", "v", "<", ">", "B", "<", "-", "-"};
            float fs = r * 0.9f;
            ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, label[k]);
            dl->AddText(font, fs, ImVec2(x - ts.x / 2, y - ts.y / 2), text, label[k]);
        }
        if (k == I_WEAPON || k == I_SHIELD || k == I_ARROWS) swap_arrows(dl, c, r, cyan);
    }
    // the rune fan, while the power is held
    pthread_mutex_lock(&t_lock);
    bool fo = fan_open;
    int n = fan_n, sel = fan_sel, items[8];
    memcpy(items, fan_items, sizeof items);
    pthread_mutex_unlock(&t_lock);
    if (fo && n > 0) {  // a half ring of slices, each a rune's icon at its middle
        float cx, cy, ri, ro;
        fan_ring(&cx, &cy, &ri, &ro);
        float span = FAN_PI / n, gap = 0.03f;
        ImU32 rim = IM_COL32(255, 255, 255, (int)(150 * alpha)), shade = IM_COL32(20, 30, 33, (int)(170 * alpha));
        for (int i = 0; i < n; i++) {
            float a0 = -FAN_PI + i * span + gap, a1 = -FAN_PI + (i + 1) * span - gap;
            ImU32 col = i == sel ? fill_on : shade;
            const int seg = 12;
            for (int s = 0; s < seg; s++) {  // (quads: an annular sector isn't convex)
                float b0 = a0 + (a1 - a0) * s / seg, b1 = a0 + (a1 - a0) * (s + 1) / seg;
                dl->AddQuadFilled(ImVec2(cx + cosf(b0) * ri, cy + sinf(b0) * ri), ImVec2(cx + cosf(b0) * ro, cy + sinf(b0) * ro),
                                  ImVec2(cx + cosf(b1) * ro, cy + sinf(b1) * ro), ImVec2(cx + cosf(b1) * ri, cy + sinf(b1) * ri), col);
            }
            dl->PathArcTo(ImVec2(cx, cy), ro, a0, a1, seg);
            dl->PathArcTo(ImVec2(cx, cy), ri, a1, a0, seg);
            dl->PathStroke(items[i] == rune_now ? cyan : rim, ImDrawFlags_Closed, fmaxf(1.5f, ri * (items[i] == rune_now ? 0.05f : 0.025f)));
            float am = (a0 + a1) * 0.5f, rm = (ri + ro) * 0.5f, x = cx + cosf(am) * rm, y = cy + sinf(am) * rm;
            float b = fminf((ro - ri) * 0.36f, rm * span * 0.42f) * (i == sel ? 1.15f : 1.0f);
            if (ImTextureID it = item_icon(rune_item[items[i]]))
                dl->AddImage(it, ImVec2(x - b, y - b), ImVec2(x + b, y + b), ImVec2(0, 0), ImVec2(1, 1), img);
        }
    }
    (void)op;
}

// Drawn with the in-game overlay (ui/menu.mm menu_render), between ImGui's NewFrame and Render.
extern "C" void touch_controls_draw(ImVec2 display, ImFont *font) {
    bool resized = disp_w != display.x || disp_h != display.y;
    disp_w = display.x, disp_h = display.y;
    if (resized) release_all();  // (a fold / rotation must not leave a floating stick or a button held at its old place)
    last_draw_ms = SDL_GetTicks();
    mode_check();
    event_frame();
    pthread_mutex_lock(&t_lock);
    drag_frame();
    recompute();  // (the power held into the rune wheel, the taps' pulses ending)
    map_button_frame();
    pthread_mutex_unlock(&t_lock);
    if (!touch_controls_visible() || event_hidden) return;
    load_touch_skin();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    Ctl c[32];
    int n = icons_on ? (editing ? edit_bar(c) : 0) : layout(c);  // (the icon layout's controls: draw_icons)
    uint64_t held = g_touch_buttons;
    float u = touch_layout_span(disp_w, disp_h, g_settings.portrait) / 100.0f;
    float op = g_settings.touch_opacity > 0.05f ? g_settings.touch_opacity : 1.0f;
    float alpha = (used || editing ? 1.0f : 0.6f) * op;
    // Alpha values and idle fading are unchanged from the original touch controls.
    ImU32 fill = IM_COL32(20, 30, 33, (int)(40 * alpha)), fill_on = IM_COL32(45, 205, 235, (int)(120 * op));
    ImU32 line = IM_COL32(255, 255, 255, (int)(110 * alpha)), text = IM_COL32(240, 235, 219, (int)(200 * alpha));
    if (editing) {
        dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, 90));
        const char *tip = tr("Drag the controls to move them");
        float fs = 4.5f * u;
        ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, tip);
        dl->AddText(font, fs, ImVec2(disp_w / 2 - ts.x / 2, 20 * u), IM_COL32(255, 255, 255, 230), tip);
    }
    if (icons_on) draw_icons(dl, font, alpha, op, fill, fill_on, line, text);
    for (int i = 0; i < n; i++) {
        bool bar = is_bar(c[i].bit);
        bool on = c[i].bit >= 0 && c[i].bit < 16 && (held >> c[i].bit & 1);
        float fs = (c[i].rect ? c[i].h * (bar ? 0.45f : 0.48f) : c[i].r * 0.9f);
        ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, c[i].label);
        ImU32 f = bar ? IM_COL32(60, 90, 70, 230) : on ? fill_on : fill, l = bar ? IM_COL32(236, 194, 84, 255) : line;
        ImU32 tx = bar ? IM_COL32(255, 255, 255, 255) : text;
        if (c[i].rect) {
            ImVec2 a(c[i].x - c[i].w / 2, c[i].y - c[i].h / 2), b(c[i].x + c[i].w / 2, c[i].y + c[i].h / 2);
            dl->AddRectFilled(a, b, f, 1.5f * u);
            if (bar || !skin_image(dl, SKIN_SHOULDER, a, b, l))
                dl->AddRect(a, b, l, 1.5f * u, 0, 0.3f * u);
        } else {
            dl->AddCircleFilled(ImVec2(c[i].x, c[i].y), c[i].r, f, 32);
            ImVec2 a(c[i].x - c[i].r, c[i].y - c[i].r), b(c[i].x + c[i].r, c[i].y + c[i].r);
            if (!skin_image(dl, SKIN_BUTTON, a, b, l))
                dl->AddCircle(ImVec2(c[i].x, c[i].y), c[i].r, l, 32, 0.3f * u);
        }
        if (c[i].bit == C_MENU) {
            sheikah_eye(dl, ImVec2(c[i].x, c[i].y), c[i].r, IM_COL32(66, 215, 245, (int)(200 * alpha)));
        } else if (c[i].bit >= TB_LEFT && c[i].bit <= TB_DOWN) {  // d-pad: a triangle pointing its way
            static const float dir[4][2] = {{-1, 0}, {0, -1}, {1, 0}, {0, 1}};  // LEFT, UP, RIGHT, DOWN
            const float *d = dir[c[i].bit - TB_LEFT];
            float r = c[i].r * 0.5f, px = -d[1], py = d[0];
            ImVec2 tip(c[i].x + d[0] * r, c[i].y + d[1] * r);
            ImVec2 b1(c[i].x - d[0] * r * 0.6f + px * r * 0.8f, c[i].y - d[1] * r * 0.6f + py * r * 0.8f);
            ImVec2 b2(c[i].x - d[0] * r * 0.6f - px * r * 0.8f, c[i].y - d[1] * r * 0.6f - py * r * 0.8f);
            dl->AddTriangleFilled(tip, b1, b2, tx);
        } else {
            dl->AddText(font, fs, ImVec2(c[i].x - ts.x / 2, c[i].y - ts.y / 2), tx, c[i].label);
        }
    }
    // the sticks: where each started (or its resting place) and the knob - none for the drag camera, and only while a
    // finger holds them with "only while touched" (but always while editing the layout: they're dragged into place)
    for (int s = 0; s < 2; s++) {
        if (s == 1 && drag_camera()) continue;
        pthread_mutex_lock(&t_lock);
        bool on = stick[s].on, running = s == 0 && autorun, lock = s == 0 && run_lock;
        if (g_settings.touch_sticks_hidden && !on && !editing && !running) { pthread_mutex_unlock(&t_lock); continue; }
        if (icons_on && s == 1 && !on) { pthread_mutex_unlock(&t_lock); continue; }  // (the icon layout's: only while held)
        float R = stick_r(s);
        float rx, ry;
        if (icons_on) pos_of2(I_MOVE, &rx, &ry);
        else pos_of(s ? K_RSTICK : K_STICK, &rx, &ry);
        float cx = on ? stick[s].cx : rx, cy = on ? stick[s].cy : ry, kx = on ? stick[s].kx : cx, ky = on ? stick[s].ky : cy;
        pthread_mutex_unlock(&t_lock);
        if (running && !on) ky = cy - R;
        if (s == 0 && g_settings.touch_auto_run && !editing && (on || running)) {  // (where letting go keeps Link running)
            float y = cy - R * (RUN_EDGE + 0.1f), t = R * 0.2f;
            ImU32 col = running || lock ? IM_COL32(66, 215, 245, (int)(235 * op)) : IM_COL32(255, 255, 255, (int)(90 * alpha));
            for (int i = 0; i < 2; i++)
                dl->AddLine(ImVec2(cx - t, y + t * (i + 0.6f)), ImVec2(cx, y + t * (i - 0.1f)), col, fmaxf(2, t * 0.2f)),
                dl->AddLine(ImVec2(cx, y + t * (i - 0.1f)), ImVec2(cx + t, y + t * (i + 0.6f)), col, fmaxf(2, t * 0.2f));
        }
        dl->AddCircleFilled(ImVec2(cx, cy), R, fill, 48);
        if (!skin_image(dl, SKIN_STICK, ImVec2(cx - R, cy - R), ImVec2(cx + R, cy + R), line))
            dl->AddCircle(ImVec2(cx, cy), R, line, 48, 0.3f * u);
        float kr = R * 0.45f;
        ImU32 knob = IM_COL32(255, 255, 255, (int)(on ? 120 * op : 70 * alpha));
        if (!skin_image(dl, SKIN_KNOB, ImVec2(kx - kr, ky - kr), ImVec2(kx + kr, ky + kr), knob))
            dl->AddCircleFilled(ImVec2(kx, ky), kr, on ? fill_on : IM_COL32(20, 30, 33, (int)(70 * alpha)), 32);
    }
    int voice = editing ? 0 : coop_voice_touch_state();
    if (voice & VOICE_TOUCH_VISIBLE) {
        bool live = (voice & VOICE_TOUCH_LIVE) != 0;
        bool crossed = (voice & VOICE_TOUCH_OPEN) && !(voice & VOICE_TOUCH_ARMED);
        ImVec2 c = voice_button_center();
        float r = voice_button_radius();
        dl->AddCircleFilled(c, r, live ? fill_on : fill, 32);
        if (!skin_image(dl, SKIN_BUTTON, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), line))
            dl->AddCircle(c, r, line, 32, 0.3f * u);
        ImU32 mic_color = live ? IM_COL32(140, 242, 255, (int)(255 * op)) : text;
        coop_voice_mic_icon(dl, c, r / 17, mic_color, crossed);
    }
    if (editing && edit_sel >= 0) {  // the control the bar's - / + resize: a gold ring
        ImU32 gold = IM_COL32(236, 194, 84, 255);
        float x, y, r = 0;
        if (icons_on) {
            pos_of2(edit_sel, &x, &y);
            r = edit_sel == I_MOVE ? stick_r(0) : radius2(edit_sel);
        } else if (edit_sel == K_STICK || edit_sel == K_RSTICK) {
            pos_of(edit_sel, &x, &y);
            r = stick_r(edit_sel == K_RSTICK);
        } else {
            for (int i = 0; i < n; i++)
                if (c[i].k == edit_sel) x = c[i].x, y = c[i].y, r = c[i].rect ? fmaxf(c[i].w, c[i].h) * 0.6f : c[i].r;
        }
        if (r > 0) dl->AddCircle(ImVec2(x, y), r * 1.12f, gold, 48, fmaxf(2, 0.5f * u));
    }
}
#endif
