// Control remapping editor (runtime/input_bind.h), shared by the in-game menu's Controls tab (menu.mm) and the start
// screen's Controls page (launcher.mm): a table of Switch inputs with the controller button and the key bound to
// each. Select a binding, then press the new button / key (Esc or 5 s without a press cancels; a button already in
// use swaps over). Drawn in whichever ImGui context is current.
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>

#include "i18n.h"
#include "imgui.h"
#include "option_rows.h"
#include "ui_theme.h"

extern "C" {
#include "../input_bind.h"
#include "../settings.h"
#include "../touch_cam.h"
}

static void cell(int dev, int slot, int fam, int cap_dev, int cap_slot, int ms_left) {
    char lbl[96];
    bool waiting = cap_dev == dev && cap_slot == slot;
    if (waiting) snprintf(lbl, sizeof lbl, tr("Press %s...  %d##%d_%d"), tr(dev == BIND_DEV_PAD ? "a button" : "a key"),
                          (ms_left + 999) / 1000, dev, slot);
    else snprintf(lbl, sizeof lbl, "%s##%d_%d", dev == BIND_DEV_PAD ? bind_pad_label(g_bind_pad[slot], fam) :
                                                 bind_key_label(g_bind_key[slot]), dev, slot);
    // changed from the default: gold text; the same button / key on two inputs (a hand-edited larecomp.ini): red
    const int16_t *t = dev == BIND_DEV_PAD ? g_bind_pad : g_bind_key;
    int n = dev == BIND_DEV_PAD ? BIND_PAD_COUNT : BIND_KEY_COUNT, pushed = 0;
    bool dup = false;
    for (int i = 0; i < n; i++) dup |= i != slot && t[i] == t[slot] && t[slot] > (dev == BIND_DEV_PAD ? -1 : 0);
    if (waiting) { ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.42f, 0.12f, 1)); pushed++; }
    else if (dup) { ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.16f, 0.12f, 1)); pushed++; }
    if (!bind_is_default_slot(dev, slot)) { ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.82f, 0.38f, 1)); pushed++; }
    if (ImGui::Button(lbl, ImVec2(-FLT_MIN, 0))) {
        if (waiting) bind_capture_cancel();
        else bind_capture_begin(dev, slot);
    }
    ImGui::PopStyleColor(pushed);
    if (waiting && !ImGui::IsItemVisible()) ImGui::SetScrollHereY(0.5f);  // (a capture started by a test hook)
}

#ifdef __ANDROID__
extern "C" bool touch_edit_available(void);  // ui/touch_controls.mm
extern "C" void touch_edit_begin_layout(int icons);  // (1 the action layout, 0 the classic one)
extern "C" void touch_layout_reset(void);

// A percentage setting (stored as a share: 1 = 100%) as a slider row in steps of 5
static bool pct_row(const char *label, float *v, int lo, int hi, const char *desc) {
    int p = (int)roundf(*v * 100);
    if (!opt_int(label, &p, lo, hi, 5, 100, "%d%%", desc)) return false;
    *v = p / 100.0f;
    return true;  // (saved when the menu closes: not on every step of a drag)
}

extern "C" void settings_io_touch_row(void);  // ui/launcher.mm
extern "C" void controller_search(void);  // ui/launcher.mm (#642)
extern "C" int controller_search_state(const char **android, const char **game);
extern "C" void controller_open_bluetooth_settings(void);

// Search for controller: what Android lists as a gamepad against what the game reads, at the top of the page whether or
// not a controller is connected (the row's id is its label: the result text under it changes)
static void controller_search_draw(void) {
    opt_section("Controller search");
    const char *an = "", *gm = "";
    int st = controller_search_state(&an, &gm);
    char msg[700];
    if (st == 0) snprintf(msg, sizeof msg, "%s", tr("Looks for controllers: what Android sees and what the game can use."));
    else if (st == 1) snprintf(msg, sizeof msg, "%s", tr("Android doesn't see a controller. Pair it in Android's Bluetooth settings (or plug it in), switch it to another mode if it has one, then search again."));
    else if (st == 2) {
        if (*gm) snprintf(msg, sizeof msg, tr("Android sees: %s. The game sees it but has no button layout for it (%s). Try another mode on the controller."), an, gm);
        else snprintf(msg, sizeof msg, tr("Android sees: %s. The game doesn't: turn the controller off and on again, then search again."), an);
    } else if (st == 3) snprintf(msg, sizeof msg, tr("Android sees: %s. The game uses: %s."), an, gm);
    else snprintf(msg, sizeof msg, "%s", tr("Android's list of devices couldn't be read."));
    if (opt_button("Search for controller", msg, "Search")) controller_search();
    if (st == 1 && opt_button("Bluetooth settings", "Opens Android's Bluetooth settings.", "Open")) controller_open_bluetooth_settings();
    opt_group_end();
}

// No controller: the on-screen controls' layout instead of the controller's bindings (the keyboard's: key_rows_draw)
static void touch_layout_draw(void) {
    opt_section("Touch layout");
    bool can = touch_edit_available();
    const char *why = can ? "While editing, touch a button to select it, then - and + change its own size."
                    : g_settings.touch_controls ? "Get into the game to edit the layout."
                                                : "Turn on Touch controls (Video tab) to edit the layout.";
    if (g_settings.touch_scheme == 1) {  // (two layouts: the icons' in the world, the classic one in the game's menus)
        if (!can) opt_disable_next();
        if (opt_button("Edit the action layout", why, "Edit")) touch_edit_begin_layout(1);
        if (!can) opt_disable_next();
        if (opt_button("Edit the classic layout", "Used in the game's menus.", "Edit")) touch_edit_begin_layout(0);
    } else {
        if (!can) opt_disable_next();
        if (opt_button("Edit touch layout", why, "Edit")) touch_edit_begin_layout(0);
    }
    bool def = true;
    for (int i = 0; i < TOUCH_NCTL; i++) def &= g_settings.touch_pos[i][0] < 0;
    for (int i = 0; i < TOUCH_NCTL2; i++) def &= g_settings.touch_pos2[i][0] < 0;
    if (def) opt_disable_next();
    if (opt_button("Reset layout to defaults", "Puts the buttons and the stick back where they started.", "Reset"))
        ImGui::OpenPopup("##touch_reset");
    if (ui::confirm("##touch_reset", "Reset the layout?", "Only the touch controls' positions and sizes go back to the "
                    "defaults.", "Reset") == 1)
        touch_layout_reset();
    settings_io_touch_row();
    pct_row("Button size", &g_settings.touch_scale, 60, 160, NULL);
    pct_row("Opacity", &g_settings.touch_opacity, 20, 100, NULL);
    // FPS-style play (ui/touch_controls.mm drag_frame): the camera by dragging, the sticks hidden, larger areas
    bool icons = g_settings.touch_scheme == 1;
    if (opt_toggle("Action icons in the world", &icons, false,
                   "While playing in the world, buttons drawn as what they do (attack, jump, the bow...) instead of A, B, "
                   "ZR. The game's menus keep the classic buttons. Edit the layout while playing to move them.")) {
        g_settings.touch_scheme = icons ? 1 : 0;
        settings_save();
    }
    if (icons) {  // (the bow and throw buttons' drag: ui/touch_controls.mm recompute)
        float *aim = touch_cam_supported() && g_settings.touch_cam_direct ? &g_settings.touch_cam_aim : &g_settings.touch_aim_sens;
        if (!(*aim > 0.1f)) *aim = 1.0f;
        pct_row("Aim sensitivity (bow, throw)", aim, 25, 200, NULL);
        if (opt_toggle("Simple controls in talks", &g_settings.touch_talk, false,
                       "In a conversation only the stick, A and B stay on the screen. Off: all the buttons stay."))
            settings_save();
    }
    if (opt_toggle("Tap to keep the shield up", &g_settings.touch_lock_toggle, false,
                   "A tap on the shield / lock-on button (ZL) keeps it held until the next tap, leaving a thumb free to attack and "
                   "dodge. Held longer, it lets go with the finger as before. A talk, a cutscene or a menu ends it."))
        settings_save();
    if (opt_toggle("Tap to keep sprinting", &g_settings.touch_run_toggle, false,
                   "While moving, a tap on the sprint button (B) keeps Link sprinting until the next tap or until the stick is let "
                   "go. Held longer, it works as before."))
        settings_save();
    if (opt_toggle("Run with the stick", &g_settings.touch_auto_run, false,
                   "Push the left stick well past its edge to sprint. Let go there while pushing up, on the arrows, and Link keeps "
                   "running forward on his own: touch the stick to stop."))
        settings_save();
    if (icons && opt_toggle("Always show the D-pad", &g_settings.touch_dpad, false,
                            "The action layout's D-pad stays on the screen, not only with Magnesis: hold up for the runes, left for "
                            "the shields (the arrows with the bow drawn) or right for the weapons, and slide to choose."))
        settings_save();
    if (icons && opt_toggle("Riding layout", &g_settings.touch_ride, false,
                            "On a horse or the Master Cycle, A (spur, throttle) takes the attack button's large place and the attack "
                            "takes A's. Needs game version 1.9.0."))
        settings_save();
    if (opt_toggle("Hide in cutscenes", &g_settings.touch_hide_events, false,
                   "The touch controls leave the screen while a cutscene plays. Touch the screen to bring them back for a few "
                   "seconds, to skip it for example. Needs game version 1.8.2 or 1.9.0."))
        settings_save();
    if (opt_toggle("Minimap at the top", &g_settings.touch_minimap_top, false,  // (hle/widescreen.c, #254)
                   "While the touch controls are on the screen, the minimap and its gauges move to the top right, away from "
                   "the buttons. Off: they stay in their usual place, under the buttons."))
        settings_save();
    if (opt_toggle("Camera by dragging", &g_settings.touch_drag_camera, false,
                   "The camera turns while a finger moves on the right half of the screen and stops when it stops, as in "
                   "phone shooters, instead of a stick held to one side."))
        settings_save();
    bool drags = g_settings.touch_drag_camera || g_settings.touch_scheme == 1;  // (the action layout's camera drags too: #199)
    bool direct = touch_cam_supported();
    if (drags && direct) {  // (hle/touch_cam.c)
        if (opt_toggle("Direct camera", &g_settings.touch_cam_direct, false,
                       "The camera follows the finger: how far it moves is how far the camera turns, with no acceleration or "
                       "top speed. Off: the drag moves the right stick."))
            settings_save();
        direct = g_settings.touch_cam_direct;
        if (direct) {
            pct_row("Camera sensitivity", &g_settings.touch_cam_sens, 25, 400, NULL);
            pct_row("Vertical sensitivity", &g_settings.touch_cam_sens_y, 25, 200, NULL);
        }
    }
    if (drags && !direct) pct_row("Drag sensitivity", &g_settings.touch_drag_sens, 25, 400, NULL);
    if (opt_toggle("Sticks only while touched", &g_settings.touch_sticks_hidden, false,
                   "The sticks are drawn only while a finger holds them, for a cleaner screen."))
        settings_save();
    if (opt_toggle("Larger stick areas", &g_settings.touch_half_areas, false,
                   "Each stick starts anywhere on its half of the screen, not only in the lower part. The buttons stay in "
                   "front."))
        settings_save();
    opt_group_end();
}
#endif

// The last capture's outcome, once it's done (and larecomp.ini kept current): "" when there's nothing to say
static const char *capture_message(int fam) {
    static int seen_serial = -1;
    static char msg[200];
    int rdev, rslot, rother, serial;
    int kind = bind_last_result(&rdev, &rslot, &rother, &serial);
    if (seen_serial < 0) seen_serial = serial;
    if (serial != seen_serial) {
        seen_serial = serial;
        const char *now = rslot < 0 ? "" : rdev == BIND_DEV_PAD ? bind_pad_label(g_bind_pad[rslot], fam) : bind_key_label(g_bind_key[rslot]);
        if (kind == 5) snprintf(msg, sizeof msg, tr("%s bindings reset to the defaults."), tr(rdev == BIND_DEV_PAD ? "Controller" : "Keyboard"));
        else if (kind == 1) snprintf(msg, sizeof msg, tr("%s is now %s."), bind_input_name(rslot), now);
        else if (kind == 2)
            snprintf(msg, sizeof msg, tr("%s is now %s; %s moved to %s (swapped)."), bind_input_name(rslot), now,
                     bind_input_name(rother), rdev == BIND_DEV_PAD ? bind_pad_label(g_bind_pad[rother], fam) : bind_key_label(g_bind_key[rother]));
        else if (kind == 3) snprintf(msg, sizeof msg, tr("Cancelled: %s unchanged."), bind_input_name(rslot));
        else if (kind == 4) snprintf(msg, sizeof msg, tr("Nothing pressed: %s unchanged."), bind_input_name(rslot));
        if (kind == 1 || kind == 2 || kind == 5) settings_save();
    }
    return msg;
}

// in the order a player thinks of them: face buttons, shoulders, Plus / Minus, d-pad, sticks
static const int order[] = {BIND_A, BIND_B, BIND_X, BIND_Y, BIND_L, BIND_R, BIND_ZL, BIND_ZR, BIND_PLUS,
                            BIND_MINUS, BIND_UP, BIND_DOWN, BIND_LEFT, BIND_RIGHT, BIND_LSTICK, BIND_RSTICK,
                            BIND_LS_UP, BIND_LS_DOWN, BIND_LS_LEFT, BIND_LS_RIGHT, BIND_RS_UP, BIND_RS_DOWN,
                            BIND_RS_LEFT, BIND_RS_RIGHT};

#ifdef __ANDROID__
// No gamepad (#675, from angel1205200422-collab's patch): a controller paired in keyboard mode shows up as a keyboard
// ("GamepadPlus V3 Keyboard"), not a gamepad - its buttons send keys, which the game reads through the keyboard's
// bindings. Hidden until asked for: most players here have only the touch controls.
static void key_rows_draw(void) {
    int fam = bind_label_family();
    int cd, cs, ms;
    bool capturing = bind_capture_active(&cd, &cs, &ms);
    const char *msg = capture_message(fam);
    static bool open;
    opt_section("Keyboard bindings (for controllers in keyboard mode)");
    if (opt_action("Keyboard", tr(open ? "Hide" : "Show"),
                   "Some controllers pair with the phone as a keyboard (Search for controller then names a keyboard): "
                   "their buttons send keys. Bind those keys to the game's buttons and stick directions here.", false)) {
        open = !open;
        if (capturing) bind_capture_cancel();
    }
    if (open) {
        if (msg[0]) ui::notice(msg);
        for (int slot : order) {
            char val[96];
            bool waiting = cd == BIND_DEV_KEY && cs == slot;
            if (waiting) snprintf(val, sizeof val, tr("Press %s...  %d"), tr("a key"), (ms + 999) / 1000);
            else snprintf(val, sizeof val, "%s%s", bind_key_label(g_bind_key[slot]), bind_is_default_slot(BIND_DEV_KEY, slot) ? "" : " *");
            if (opt_action(bind_input_name(slot), val, NULL, false)) {
                if (waiting) bind_capture_cancel();
                else bind_capture_begin(BIND_DEV_KEY, slot);
            }
        }
        if (bind_is_default(BIND_DEV_KEY)) opt_disable_next();
        if (opt_button("Reset keyboard to defaults", NULL, "Reset")) {
            bind_capture_cancel();
            bind_reset(BIND_DEV_KEY);
        }
    }
    opt_group_end();
}
#endif

extern "C" void controls_bindings_draw(float scale) {
    (void)scale;
#ifdef __ANDROID__
    controller_search_draw();
    if (!input_pad_present()) {
        touch_layout_draw();
        key_rows_draw();
        return;
    }
    const bool keys = false;  // (bindings: the controller's only)
#else
    const bool keys = true;
#endif
    int fam = bind_label_family();
    static const char *const fam_name[] = {"Nintendo", "Xbox", "PlayStation"};
    SDL_JoystickID first = input_pad_first();
    int n = first ? 1 : 0;
    const char *pad_name = first ? SDL_GetGamepadNameForID(first) : NULL;
    char line[200];
    if (n > 0) snprintf(line, sizeof line, tr("Controller: %s  (%s button names)"), pad_name ? pad_name : tr("connected"), fam_name[fam % 3]);
    else snprintf(line, sizeof line, tr("No controller connected  (%s button names shown)"), fam_name[fam % 3]);
    opt_section("Controller buttons");
    opt_info(line, "", keys ? "Select a binding, then press the new button or key. Esc (or 5 seconds) cancels. A button "
                              "that's already in use swaps with the old one."
                            : "Select a binding, then press the new button. 5 seconds without a press cancel. A button "
                              "that's already in use swaps with the old one.");

    int cd, cs, ms;
    bind_capture_active(&cd, &cs, &ms);
    const char *msg = capture_message(fam);
    {   // the sticks' dead zone (hle/input.c): for worn sticks that drift
        int dz = (int)roundf(g_settings.stick_deadzone * 100);
        if (opt_int("Stick dead zone", &dz, 0, 40, 1, 0, "%d%%",
                    "A stick held this close to the centre counts as centred, for worn sticks that move Link or the camera "
                    "on their own (drift). Off: only the game's own.", "Off"))
            g_settings.stick_deadzone = dz / 100.0f;
    }
    {   // (hle/input.c: the physical controllers' sticks; the touch stick keeps its own)
        int adz = (int)roundf(g_settings.stick_anti_deadzone * 100);
        if (opt_int("Stick anti dead zone", &adz, 0, 30, 1, 0, "%d%%",
                    "For games that ignore small stick movements: a controller's stick that moves past its dead zone starts "
                    "at this much of its travel instead of at nothing. Off: the stick reads as it is. Not used by the touch stick.", "Off"))
            g_settings.stick_anti_deadzone = adz / 100.0f;
    }
    if (!keys) {  // (a row each: the Switch input, the button bound to it; a tap waits for the new button)
        opt_group_end();
        if (msg[0]) ui::notice(msg);
        opt_section("Bindings");
        for (int slot : order) {
            if (slot >= BIND_PAD_COUNT) continue;  // (stick directions: keyboard only)
            char val[96];
            bool waiting = cd == BIND_DEV_PAD && cs == slot;
            if (waiting) snprintf(val, sizeof val, tr("Press %s...  %d"), tr("a button"), (ms + 999) / 1000);
            else snprintf(val, sizeof val, "%s%s", bind_pad_label(g_bind_pad[slot], fam), bind_is_default_slot(BIND_DEV_PAD, slot) ? "" : " *");
            if (opt_action(bind_input_name(slot), val, NULL, false)) {
                if (waiting) bind_capture_cancel();
                else bind_capture_begin(BIND_DEV_PAD, slot);
            }
        }
        if (bind_is_default(BIND_DEV_PAD)) opt_disable_next();
        if (opt_button("Reset controller to defaults", "Bindings apply to the game only. Menus keep the fixed layout (right "
                       "face button select, bottom face button back), and the in-game menu always opens with the back "
                       "button or the menu button on the screen, or the controller's Back + Start held together, or its "
                       "Home / Guide button - so this page can't be locked out. The game's button icons follow the "
                       "controller bindings.", "Reset")) {
            bind_capture_cancel();
            bind_reset(BIND_DEV_PAD);
        }
        opt_group_end();
        return;
    }
    opt_group_end();
    if (msg[0]) ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "%s", msg);
    if (ImGui::BeginTable("##binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Switch", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(tr("Controller"), ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("Keyboard", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableHeadersRow();
        for (int slot : order) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(bind_input_name(slot));
            ImGui::TableNextColumn();
            if (slot < BIND_PAD_COUNT) cell(BIND_DEV_PAD, slot, fam, cd, cs, ms);
            else ImGui::TextDisabled("%s", tr(slot < BIND_RS_UP ? "Left stick" : "Right stick"));
            ImGui::TableNextColumn();
            cell(BIND_DEV_KEY, slot, fam, cd, cs, ms);
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(bind_is_default(BIND_DEV_PAD));
    if (ImGui::Button(tr("Reset controller to defaults"))) { bind_capture_cancel(); bind_reset(BIND_DEV_PAD); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(bind_is_default(BIND_DEV_KEY));
    if (ImGui::Button(tr("Reset keyboard to defaults"))) { bind_capture_cancel(); bind_reset(BIND_DEV_KEY); }
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Bindings apply to the game only. Menus keep the fixed layout (right face button / Enter "
                        "select, bottom face button / Esc back), and the in-game menu always opens with F1 or Esc, or "
                        "the controller's Back + Start held together, or its Home / Guide button - so this page can't be "
                        "locked out. The game's button icons follow the controller bindings.");
    ImGui::PopTextWrapPos();
}
