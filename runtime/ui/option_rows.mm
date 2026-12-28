// Settings pages in the BOTW Mobile UI v2.1 look (option_rows.h; design/mobile-menu-v2): rows in panels, the
// description under each name, the control on the right.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#include "imgui.h"
#include "imgui_internal.h"  // (SetKeyOwner, NavCursorVisible, ImDrawListSplitter)

#include "i18n.h"
#include "option_rows.h"
#include "osk.h"
#include "ui_theme.h"

using namespace ui;

static bool g_next_disabled;
void opt_disable_next(void) { g_next_disabled = true; }
static bool g_focus_req, g_take_first;  // (opt_focus_first: requested / this page's first row takes it)
void opt_focus_first(bool on) { g_focus_req = on; }
static bool g_held;          // the focused row's left / right has been held a while (steppers go faster)
static ImGuiID g_drag_id;    // a slider being dragged along its track (a finger or the mouse)
static bool g_page_has_title;
static bool g_first_section;

// ------------------------------------------------------------------ panels (groups) and sub-groups
// A group's rows are drawn on channel 1 of a splitter; its panel (fill, border, radius 16) goes on channel 0 when the
// group ends and its height is known.
static struct {
    bool open;
    ImDrawListSplitter split;
    ImDrawList *dl;
    float x0, x1, y0;
    int rows;
} g_group;
static struct {
    float y0;
    int rows;
} g_sub[4];
static int g_depth;  // sub-group depth (opt_indent)

static bool narrow(void) { return ImGui::GetIO().DisplaySize.x / k < 700; }  // (style.css @media max-width 700)

static void group_open(void) {
    if (g_group.open) return;
    ImVec2 p = ImGui::GetCursorScreenPos();
    g_group.open = true;
    g_group.dl = ImGui::GetWindowDrawList();
    g_group.x0 = p.x, g_group.x1 = p.x + ImGui::GetContentRegionAvail().x, g_group.y0 = p.y, g_group.rows = 0;
    g_group.split.Split(g_group.dl, 2);
    g_group.split.SetCurrentChannel(g_group.dl, 1);
}

static void sub_close(void);
void opt_group_end(void) {
    while (g_depth > 0) sub_close();
    if (!g_group.open) return;
    g_group.open = false;
    float y1 = ImGui::GetCursorScreenPos().y;
    g_group.split.SetCurrentChannel(g_group.dl, 0);
    if (g_group.rows > 0 || y1 > g_group.y0 + 1) {
        ImVec2 a(g_group.x0, g_group.y0), b(g_group.x1, y1);
        g_group.dl->AddRectFilled(a, b, col::panel_fill, 16 * k);
        g_group.dl->AddRect(a, b, col::panel_border, 16 * k, 0, fmaxf(1, k));
    }
    g_group.split.Merge(g_group.dl);
}

// the row area's left / right edges (the panel's, or inside a sub-group: margin 18, its 2-wide line, padding 15)
static void row_edges(float *x0, float *x1) {
    if (!g_group.open) group_open();
    *x0 = g_group.x0 + g_depth * (18 + 2 + 15) * k;
    *x1 = g_group.x1 - (g_depth ? 18 * k * g_depth : 0);
}

static int *level_rows(void) { return g_depth ? &g_sub[g_depth - 1].rows : &g_group.rows; }

void opt_indent(int step) {
    if (step > 0 && g_depth < 4) {  // (.subgroup: margin 10 18 18)
        if (!g_group.open) group_open();
        ImGui::Dummy(ImVec2(0, 10 * k));
        g_sub[g_depth].y0 = ImGui::GetCursorScreenPos().y, g_sub[g_depth].rows = 0;
        g_depth++;
    } else if (step < 0 && g_depth > 0) sub_close();
}
static void sub_close(void) {
    g_depth--;
    float y1 = ImGui::GetCursorScreenPos().y;
    float x = g_group.x0 + (g_depth * (18 + 2 + 15) + 18 + 1) * k;
    g_group.dl->AddLine(ImVec2(x, g_sub[g_depth].y0), ImVec2(x, y1), col::subgroup_line, 2 * k);
    ImGui::Dummy(ImVec2(0, 18 * k));
}

// ------------------------------------------------------------------ touch scrolling
// A finger dragged up / down scrolls the window it started in (pages, a choice's list), and a flick keeps it going,
// slowing down, as phone lists do. A new touch stops the glide; a drag never activates what it started on.
void ui_touch_scroll() {
#ifdef __ANDROID__
    ImGuiIO &io = ImGui::GetIO();
    static ImGuiContext *context;
    static ImGuiID owner;
    static ImVec2 origin;
    static float start_scroll, velocity;  // velocity: px a second, upward finger motion positive
    static bool dragging;
    static ImGuiID glide;
    static float glide_v;
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    float dt = io.DeltaTime > 0 && io.DeltaTime < 0.1f ? io.DeltaTime : 1.0f / 60;
    if (glide == window->ID && !io.MouseDown[0]) {
        float y = window->Scroll.y + glide_v * dt;
        glide_v *= expf(-dt * 3.5f);
        if (y <= 0 || y >= window->ScrollMax.y || fabsf(glide_v) < 30) glide = 0;
        ImGui::SetScrollY(fminf(fmaxf(y, 0), window->ScrollMax.y));
    }
    if (io.MouseSource != ImGuiMouseSource_TouchScreen) return;
    if (ImGui::IsMouseClicked(0)) glide = 0;
    if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) || (window->Flags & ImGuiWindowFlags_Popup))) {
        context = ImGui::GetCurrentContext(); owner = window->ID;
        origin = io.MousePos; start_scroll = window->Scroll.y; dragging = false; velocity = 0;
    }
    if (context != ImGui::GetCurrentContext() || owner != window->ID) return;
    float dx = io.MousePos.x - origin.x, dy = io.MousePos.y - origin.y;
    if (io.MouseDown[0] && fabsf(dy) > 8 * k && fabsf(dy) > fabsf(dx) * 1.3f && window->ScrollMax.y > 0 && !g_drag_id)
        dragging = true;
    if (dragging && io.MouseDown[0]) {
        ImGui::ClearActiveID();  // a swipe must not activate the row when the finger lifts
        ImGui::SetScrollY(start_scroll - dy);
        velocity = velocity * 0.6f + (-io.MouseDelta.y / dt) * 0.4f;
    }
    if (!io.MouseDown[0]) {
        if (dragging && fabsf(velocity) > 200) glide = window->ID, glide_v = velocity;
        owner = 0; dragging = false;
    }
#endif
}

// ------------------------------------------------------------------ page
void opt_begin(const char *id, float scale) {
    (void)id, (void)scale;
    g_take_first = g_focus_req;
    g_focus_req = false;
    if (g_take_first) ImGui::NavMoveRequestCancel();  // (this frame's Down goes to the first row instead)
    g_depth = 0, g_page_has_title = false, g_first_section = true;
    g_next_disabled = false;
}

void opt_page(const char *title, const char *subtitle, const char *tag) {
    opt_group_end();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 bs = tag ? badge(dl, p, tag, false) : ImVec2(0, 0);
    float tw = w - (tag ? bs.x + 10 * k : 0);
    float h = text(dl, F_TITLE, p, col::text_primary, tr(title), tw, 0, -0.4f);
    if (subtitle && *subtitle) h += 5 * k + text(dl, F_HELP, ImVec2(p.x, p.y + h + 5 * k), col::page_sub, tr(subtitle), tw);
    if (tag) badge(dl, ImVec2(p.x + w - bs.x, p.y + (h - bs.y) * 0.5f), tag);
    ImGui::Dummy(ImVec2(w, h + 20 * k));
    g_page_has_title = true;
}

void opt_section(const char *title) {
    opt_group_end();
    if (!g_first_section) ImGui::Dummy(ImVec2(0, 25 * k));
    g_first_section = false;
    std::string up = ui_upper(tr(title));
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = text(ImGui::GetWindowDrawList(), F_SECTION, p, col::gold_text, up.c_str(), ImGui::GetContentRegionAvail().x, 0, 2);
    ImGui::Dummy(ImVec2(0, h + 10 * k));
    group_open();
}

void ui_sheikah_heading(const char *title, float scale) {
    (void)scale;
    opt_group_end();
    if (ImGui::GetCursorPosY() > ImGui::GetStyle().WindowPadding.y + 1) ImGui::Dummy(ImVec2(0, 25 * k));
    std::string up = ui_upper(tr(title));
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = text(ImGui::GetWindowDrawList(), F_SECTION, p, col::gold_text, up.c_str(), ImGui::GetContentRegionAvail().x, 0, 2);
    ImGui::Dummy(ImVec2(0, h + 10 * k));
}

void opt_end(void) {
    opt_group_end();
    if (const char *t = getenv("LARECOMP_OPT_SCROLL")) ImGui::SetScrollY(ImGui::GetScrollMaxY() * (float)atof(t));  // (test)
}

// ------------------------------------------------------------------ rows
// A row's geometry: the copy (name, description) on the left, the control (cw x ch) on the right - or under the copy
// on a narrow screen when it doesn't fit beside it (full: it takes the whole width there, as fields and sliders)
struct Row {
    ImVec2 a, b;        // the whole row (its tap area)
    ImVec2 copy;        // where the name starts
    float copy_w;
    ImVec2 ctl;         // the control's top left
    float ctl_w, ctl_h;
    bool off;           // dimmed
    ImGuiID id;
    const char *name, *desc;
};

// lead: room kept before the name (opt_toggle_ordered's place in the order)
static Row row_layout(const char *label, const char *desc, float cw, float ch, bool full_narrow, float lead = 0) {
    Row r = {};
    r.name = tr(label);
    r.desc = desc && *desc ? tr(desc) : NULL;
    r.off = g_next_disabled;
    g_next_disabled = false;
    float x0, x1;
    row_edges(&x0, &x1);
    bool nar = narrow(), sub = g_depth > 0;
    float py = (sub ? 13 : nar ? 16 : 17) * k, px = (sub ? 0 : nar ? 16 : 20) * k, gap = (nar ? 12 : 24) * k;
    float ix0 = x0 + px, ix1 = x1 - px, iw = ix1 - ix0;
    bool below = cw > 0 && nar && (full_narrow || iw - cw - gap < iw * 0.55f);
    if (below && full_narrow) cw = iw;
    float tw = (below || cw <= 0 ? iw : iw - cw - gap) - lead;
    float nh = text_size(F_OPTION, r.name, tw, 1.35f).y;
    float dh = r.desc ? 5 * k + text_size(F_HELP, r.desc, fminf(tw, 690 * k), 1.5f).y : 0;
    float copy_h = nh + dh;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h;
    if (below) {
        h = py * 2 + copy_h + gap + ch;
        r.copy = ImVec2(ix0 + lead, p.y + py);
        r.ctl = ImVec2(ix0, p.y + py + copy_h + gap);
    } else {
        h = fmaxf(83 * k, py * 2 + fmaxf(copy_h, ch));
        r.copy = ImVec2(ix0 + lead, p.y + (h - copy_h) * 0.5f);
        r.ctl = ImVec2(ix1 - cw, p.y + (h - ch) * 0.5f);
    }
    r.copy_w = tw, r.ctl_w = cw, r.ctl_h = ch;
    r.a = ImVec2(x0, p.y), r.b = ImVec2(x1, p.y + h);
    int *rows = level_rows();
    if (*rows > 0)  // (a divider between rows)
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x0, p.y), ImVec2(x1, p.y), col::row_divider, fmaxf(1, k));
    (*rows)++;
    return r;
}

static void row_copy(const Row &r) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float al = r.off ? 0.4f : 1;
    float nh = text(dl, F_OPTION, r.copy, alpha(col::text_primary, al), r.name, r.copy_w, 1.35f);
    if (r.desc) text(dl, F_HELP, ImVec2(r.copy.x, r.copy.y + nh + 5 * k), alpha(col::text_secondary, al), r.desc,
                     fminf(r.copy_w, 690 * k), 1.5f);
}

// The row's tap / controller item over the whole row. Returns true when activated (released on it, A).
static bool row_item(Row &r, bool *hovered = NULL, bool *focused = NULL) {
    ImGui::SetCursorScreenPos(r.a);
    ImGui::BeginDisabled(r.off);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);  // (our own ring)
    bool clicked = ImGui::InvisibleButton("##row", ImVec2(r.b.x - r.a.x, r.b.y - r.a.y), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    r.id = ImGui::GetItemID();
    bool foc = nav_focused(), hov = ImGui::IsItemHovered() && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse;
    bool held = ImGui::IsItemActive() && g_drag_id != r.id;
    ImGui::EndDisabled();
    if (g_take_first && !r.off) {  // (opt_focus_first)
        g_take_first = false;
        ImGui::SetFocusID(r.id, ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
        ImGui::SetScrollHereY(0.2f);
    }
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (held || hov) dl->AddRectFilled(r.a, r.b, held ? IM_COL32(216, 224, 201, 14) : col::room_hover);
    if (foc) {
        float in = 6 * k;
        focus_ring(dl, ImVec2(r.a.x + in + 4.5f * k, r.a.y + in + 4.5f * k), ImVec2(r.b.x - in - 4.5f * k, r.b.y - in - 4.5f * k), 10 * k);
        // (Left / Right belong to the row: navigation would try to move sideways)
        for (ImGuiKey key : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            ImGui::SetKeyOwner(key, r.id);
    }
    if (hovered) *hovered = hov;
    if (focused) *focused = foc;
    return clicked && !r.off;
}

// Left / right on the focused row: -1 / +1 (0: none)
static int row_step(bool foc, const Row &r) {
    g_held = false;
    if (!foc || r.off) return 0;
    int s = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft) ||
        ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
        s = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight) ||
        ImGui::IsKeyPressed(ImGuiKey_RightArrow))
        s = 1;
    for (ImGuiKey key : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft,
                         ImGuiKey_GamepadLStickRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
        if (ImGui::GetKeyData(key)->DownDuration > 1.0f) g_held = true;
    return s;
}

static void row_end(const Row &r) {
    ImGui::SetCursorScreenPos(ImVec2(r.a.x, r.b.y));
    ImGui::Dummy(ImVec2(0, 0));
}

// ------------------------------------------------------------------ controls
// The switch: 54 x 44 target, a 48 x 28 track, a 20 thumb sliding in 150 ms
static void draw_switch(ImDrawList *dl, ImVec2 p, bool on, float al, ImGuiID id) {
    ImGuiStorage *st = ImGui::GetStateStorage();
    float t = st->GetFloat(id, on ? 1.0f : 0.0f), target = on ? 1.0f : 0.0f;
    float dt = ImGui::GetIO().DeltaTime / 0.15f;
    t = t < target ? fminf(target, t + dt) : fmaxf(target, t - dt);
    st->SetFloat(id, t);
    ImVec2 ta(p.x + 3 * k, p.y + 8 * k), tb(ta.x + 48 * k, ta.y + 28 * k);
    ImVec4 off = ImGui::ColorConvertU32ToFloat4(col::switch_off_track), onc = ImGui::ColorConvertU32ToFloat4(col::switch_on_track);
    ImVec4 tc(off.x + (onc.x - off.x) * t, off.y + (onc.y - off.y) * t, off.z + (onc.z - off.z) * t, 1);
    dl->AddRectFilled(ta, tb, alpha(ImGui::ColorConvertFloat4ToU32(tc), al), 14 * k);
    ImVec4 fo = ImGui::ColorConvertU32ToFloat4(col::switch_off_thumb), fn = ImGui::ColorConvertU32ToFloat4(col::switch_on_thumb);
    ImVec4 fc(fo.x + (fn.x - fo.x) * t, fo.y + (fn.y - fo.y) * t, fo.z + (fn.z - fo.z) * t, 1);
    dl->AddCircleFilled(ImVec2(p.x + (7 + 10 + 20 * t) * k, p.y + 22 * k), 10 * k, alpha(ImGui::ColorConvertFloat4ToU32(fc), al), 24);
}

bool opt_toggle(const char *label, bool *v, bool def, const char *desc) {
    (void)def;
    ImGui::PushID(label);
    Row r = row_layout(label, desc, 54 * k, 44 * k, false);
    bool hit = row_item(r);
    bool foc = nav_focused();
    (void)foc;
    if (hit) *v = !*v;
    row_copy(r);
    draw_switch(ImGui::GetWindowDrawList(), r.ctl, *v, r.off ? 0.4f : 1, r.id);
    row_end(r);
    ImGui::PopID();
    return hit;
}

// An ordered switch row: its place in a box before the name; ▲ / ▼ (44 x 44 each, 8 apart) and 16 before the switch.
// The arrows are their own tap targets, submitted before the row's so a tap on one never flips the switch (a dimmed
// one still takes its tap). Not controller targets: Left / Right on the focused row move it instead.
static void draw_arrow(ImDrawList *dl, ImVec2 a, float s, bool up, float al) {
    ImVec2 b(a.x + s, a.y + s), c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    dl->AddRectFilled(a, b, alpha(col::secondary_fill, al), 10 * k);
    dl->AddRect(a, b, alpha(col::secondary_border, al), 10 * k, 0, fmaxf(1, k));
    float hw = 8 * k, hh = 5.5f * k, d = up ? -1 : 1;
    dl->AddTriangleFilled(ImVec2(c.x, c.y + d * hh), ImVec2(c.x - hw, c.y - d * hh), ImVec2(c.x + hw, c.y - d * hh),
                          alpha(col::secondary_text, al));
}

bool opt_toggle_ordered(const char *label, bool *v, const char *desc, int pos, int count, int *move) {
    *move = 0;
    if (count < 2) return opt_toggle(label, v, false, desc);
    char num[16];
    snprintf(num, sizeof num, "%d", pos);
    float box = fmaxf(30 * k, text_size(F_BUTTON, num).x + 14 * k), lead = box + 12 * k;
    float as = 44 * k, cw = as + 8 * k + as + 16 * k + 54 * k;
    ImGui::PushID(label);
    Row r = row_layout(label, desc, cw, 44 * k, false, lead);
    bool ok[2] = {pos > 1 && !r.off, pos < count && !r.off};
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    for (int i = 0; i < 2; i++) {  // (before the row's item: the first item under a finger takes it)
        ImGui::SetCursorScreenPos(ImVec2(r.ctl.x + i * (as + 8 * k), r.ctl.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##move", ImVec2(as, as)) && ok[i]) *move = i ? 1 : -1;
        ImGui::PopID();
    }
    ImGui::PopItemFlag();
    bool foc;
    bool hit = row_item(r, NULL, &foc);
    int s = row_step(foc, r);
    if (s < 0 && ok[0]) *move = -1;
    if (s > 0 && ok[1]) *move = 1;
    if (hit) *v = !*v;
    row_copy(r);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float al = r.off ? 0.4f : 1;
    {   // its place: a small box, centred on the name's first line
        float lh = size(F_OPTION) * 1.35f;
        ImVec2 a(r.copy.x - lead, r.copy.y + (lh - 30 * k) * 0.5f), b(a.x + box, a.y + 30 * k);
        dl->AddRectFilled(a, b, alpha(col::avatar_fill, al), 8 * k);
        dl->AddRect(a, b, alpha(col::avatar_border, al), 8 * k, 0, fmaxf(1, k));
        ImVec2 ts = text_size(F_BUTTON, num);
        text(dl, F_BUTTON, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y) * 0.5f - size(F_BUTTON) * 0.5f),
             alpha(col::gold_text, al), num);
    }
    for (int i = 0; i < 2; i++)
        draw_arrow(dl, ImVec2(r.ctl.x + i * (as + 8 * k), r.ctl.y), as, i == 0, ok[i] ? 1 : 0.4f);
    draw_switch(dl, ImVec2(r.ctl.x + cw - 54 * k, r.ctl.y), *v, al, r.id);
    row_end(r);
    ImGui::PopID();
    return hit;
}

// The choice button: the value right-aligned, a chevron after it (min 170 x 49, padding 11 16, radius 10)
static float choice_width(const char *value) {
    return fmaxf((narrow() ? 140 : 170) * k, text_size(F_VALUE, value).x + (16 + 18 + 18 + 16) * k);
}
static void draw_choice(ImDrawList *dl, ImVec2 p, float w, const char *value, float al) {
    ImVec2 b(p.x + w, p.y + 49 * k);
    dl->AddRectFilled(p, b, alpha(col::choice_fill, al), 10 * k);
    dl->AddRect(p, b, alpha(col::choice_border, al), 10 * k, 0, fmaxf(1, k));
    float cy = p.y + 24.5f * k, vw = text_size(F_VALUE, value).x;
    float vx = b.x - 16 * k - 18 * k - 18 * k - vw;
    text(dl, F_VALUE, ImVec2(vx, cy - size(F_VALUE) * 0.5f), alpha(col::choice_text, al), value);
    icon(dl, I_CHEVRON_DOWN, ImVec2(b.x - 16 * k - 9 * k, cy), 18, alpha(IM_COL32_WHITE, al));
}

static bool g_modal_open;
bool opt_modal_open(void) { return g_modal_open || ImGui::IsPopupOpen("##list", ImGuiPopupFlags_AnyPopupId); }

// The list of a choice's values: one big option each (the current one checked), Cancel under them. Returns the picked
// index, -1 none.
static int choice_list(const char *title, const char *const *names, int n, int cur) {
    int picked = -1;
    if (!modal_begin("##list")) return -1;
    g_modal_open = true;
    modal_title(title);
    ImGuiIO &io = ImGui::GetIO();
    float opt_h = fmaxf(54 * k, size(F_MODAL_OPTION) + 34 * k), list_h = n * (opt_h + 8 * k);
    float max_h = io.DisplaySize.y * 0.85f - 26 * k * 2 - size(F_MODAL_TITLE) - 12 * k - 66 * k;
    ImGui::BeginChild("##opts", ImVec2(0, fminf(list_h, fmaxf(max_h, opt_h * 2))), ImGuiChildFlags_None, ImGuiWindowFlags_NavFlattened);
    ui_touch_scroll();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float w = ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < n; i++) {
        ImGui::PushID(i);
        ImGui::Dummy(ImVec2(0, 4 * k));
        ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + opt_h);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
        if (ImGui::InvisibleButton("##o", ImVec2(w, opt_h), ImGuiButtonFlags_EnableNav)) picked = i;
        ImGui::PopStyleColor();
        if (i == cur && ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus(), ImGui::SetScrollHereY(0.5f);
        bool foc = nav_focused(), sel = i == cur, held = ImGui::IsItemActive();
        bool hov = ImGui::IsItemHovered() && io.MouseSource == ImGuiMouseSource_Mouse;
        if (sel || hov || held) dl->AddRectFilled(a, b, held ? IM_COL32(168, 188, 124, 0x30) : col::option_selected, 9 * k);
        const char *t = tr(names[i]);
        text(dl, F_MODAL_OPTION, ImVec2(a.x + 16 * k, a.y + (opt_h - size(F_MODAL_OPTION)) * 0.5f),
             sel || hov ? col::option_selected_text : col::modal_text, t, w - 60 * k);
        if (sel) icon(dl, I_CHECK, ImVec2(b.x - 16 * k - 11 * k, (a.y + b.y) * 0.5f), 22);
        if (foc) focus_ring(dl, ImVec2(a.x + 5 * k, a.y + 5 * k), ImVec2(b.x - 5 * k, b.y - 5 * k), 9 * k);
        ImGui::Dummy(ImVec2(0, 4 * k));
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::Dummy(ImVec2(0, 15 * k));
    bool cancel = button("Cancel", B_SECONDARY) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (picked >= 0 || cancel) ImGui::CloseCurrentPopup(), g_modal_open = false;
    modal_end();
    return picked;
}

bool opt_choice(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap) {
    (void)def;
    int cur = *v >= 0 && *v < n ? *v : 0;
    const char *value = tr(names[cur]);
    ImGui::PushID(label);
    Row r = row_layout(label, desc, choice_width(value), 49 * k, false);
    bool foc;
    bool hit = row_item(r, NULL, &foc);
    int step = row_step(foc, r);
    row_copy(r);
    draw_choice(ImGui::GetWindowDrawList(), r.ctl, r.ctl_w, value, r.off ? 0.4f : 1);
    if (hit) ImGui::OpenPopup("##list");
    int nv = cur;
    int picked = choice_list(tr(label), names, n, cur);
    if (picked >= 0) nv = picked;
    if (step) {
        nv = cur + step;
        nv = wrap ? (nv + n) % n : nv < 0 ? 0 : nv >= n ? n - 1 : nv;
    }
    row_end(r);
    ImGui::PopID();
    if (nv == cur) return false;
    *v = nv;
    return true;
}

// The slider: a 165 track (4 tall, a 20 thumb) in a 44+ tall target, the value after it (17, min 45), 230 in all;
// a finger or the mouse drags along the track, left / right step it. Returns the new position 0..1 while dragged
// (-1 otherwise) and the step (-1 / +1 / 0).
static float slider_row(const char *label, const char *desc, const char *value, float frac, int *step) {
    bool nar = narrow();
    Row r = row_layout(label, desc, 230 * k, 48 * k, nar);
    bool foc;
    row_item(r, NULL, &foc);
    *step = row_step(foc, r);
    row_copy(r);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float al = r.off ? 0.4f : 1;
    float vw = fmaxf(45 * k, text_size(F_VALUE, value).x);
    float tx0 = r.ctl.x + 10 * k, tx1 = r.ctl.x + r.ctl_w - 16 * k - vw - 10 * k, cy = r.ctl.y + r.ctl_h * 0.5f;
    if (!nar) tx1 = r.ctl.x + 165 * k - 10 * k;
    dl->AddRectFilled(ImVec2(tx0, cy - 2 * k), ImVec2(tx1, cy + 2 * k), alpha(col::slider_track, al), 2 * k);
    ImGuiIO &io = ImGui::GetIO();
    float drag = -1;
    // (the finger went down on the track - its 48-tall target - and the row is the active item: dragged)
    if (!r.off && ImGui::IsItemActivated() && io.MousePos.x >= r.ctl.x && io.MousePos.x <= tx1 + 10 * k &&
        fabsf(io.MousePos.y - cy) <= 24 * k)
        g_drag_id = r.id;
    if (g_drag_id == r.id) {
        if (io.MouseDown[0] && ImGui::IsItemActive()) drag = fminf(1, fmaxf(0, (io.MousePos.x - tx0) / (tx1 - tx0)));
        else g_drag_id = 0;
    }
    float f = drag >= 0 ? drag : frac;
    dl->AddCircleFilled(ImVec2(tx0 + (tx1 - tx0) * f, cy), 10 * k, alpha(col::slider_thumb, al), 24);
    text(dl, F_VALUE, ImVec2(tx1 + 10 * k + 16 * k, cy - size(F_VALUE) * 0.5f), alpha(col::range_value, al), value);
    row_end(r);
    return drag;
}

bool opt_slider(const char *label, float *v, float lo, float hi, float step, float def, const char *fmt, const char *desc) {
    (void)def;
    char buf[32];
    snprintf(buf, sizeof buf, fmt, *v);
    float frac = hi > lo ? (*v - lo) / (hi - lo) : 0;
    ImGui::PushID(label);
    int s;
    float drag = slider_row(label, desc, buf, frac, &s);
    ImGui::PopID();
    float n = *v;
    if (drag >= 0) n = lo + roundf(drag * (hi - lo) / step) * step;
    else if (s) n = roundf(*v / step) * step + s * step;
    n = n < lo ? lo : n > hi ? hi : n;
    if (n == *v) return false;
    *v = n;
    return true;
}

bool opt_int(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc,
             const char *lo_name) {
    (void)def;
    char buf[48];
    if (lo_name && *v == lo) snprintf(buf, sizeof buf, "%s", tr(lo_name));
    else snprintf(buf, sizeof buf, fmt, *v);
    float frac = hi > lo ? (float)(*v - lo) / (float)(hi - lo) : 0;
    ImGui::PushID(label);
    int s;
    float drag = slider_row(label, desc, buf, frac, &s);
    ImGui::PopID();
    int n = *v;
    if (drag >= 0) n = lo + (int)roundf(drag * (float)(hi - lo) / step) * step;
    else if (s) n = *v + s * step * (g_held && hi - lo > 40 * step ? 10 : 1);
    n = n < lo ? lo : n > hi ? hi : n;
    if (n == *v) return false;
    *v = n;
    return true;
}

bool opt_button(const char *label, const char *desc, const char *btn, int sheikah) {
    const char *bl = btn ? btn : "Open";
    ImGui::PushID(label);
    ImVec2 bs = button_size(bl, B_SECONDARY, I_ARROW_OUT);
    if (sheikah >= 0) bs.x += 4 * k;  // (a 24 icon before the label instead of the 20 arrow after it)
    Row r = row_layout(label, desc, bs.x, bs.y, false);
    bool hov, foc;
    bool hit = row_item(r, &hov, &foc);
    row_copy(r);
    {   // the button's look (the row is the target)
        ImDrawList *dl = ImGui::GetWindowDrawList();
        float al = r.off ? 0.4f : 1;
        ImVec2 a = r.ctl, b(a.x + bs.x, a.y + bs.y);
        dl->AddRectFilled(a, b, alpha(col::secondary_fill, al), 10 * k);
        dl->AddRect(a, b, alpha(col::secondary_border, al), 10 * k, 0, fmaxf(1, k));
        const char *t = tr(bl);
        float tw = text_size(F_BUTTON, t).x, cy = (a.y + b.y) * 0.5f;
        if (sheikah >= 0) {
            float x = a.x + (bs.x - tw - 33 * k) * 0.5f;
            sicon(dl, (SheikahIcon)sheikah, ImVec2(x + 12 * k, cy), 24, al);
            text(dl, F_BUTTON, ImVec2(x + 33 * k, cy - size(F_BUTTON) * 0.5f), alpha(col::secondary_text, al), t);
        } else {
            float x = a.x + (bs.x - tw - 29 * k) * 0.5f;
            text(dl, F_BUTTON, ImVec2(x, cy - size(F_BUTTON) * 0.5f), alpha(col::secondary_text, al), t);
            icon(dl, I_ARROW_OUT, ImVec2(x + tw + 9 * k + 10 * k, cy), 20, alpha(IM_COL32_WHITE, al));
        }
    }
    row_end(r);
    ImGui::PopID();
    return hit;
}

bool opt_radio(const char *label, bool selected, const char *desc, bool focus) {
    ImGui::PushID(label);
    Row r = row_layout(label, desc, 24 * k, 24 * k, false);
    bool hit = row_item(r);
    // row_end submits a Dummy with ID zero. Focus the button while it is still the last item.
    if (focus && !r.off && r.id) ImGui::SetFocusID(r.id, ImGui::GetCurrentWindow());
    row_copy(r);
    if (selected) icon(ImGui::GetWindowDrawList(), I_CHECK, ImVec2(r.ctl.x + 12 * k, r.ctl.y + 12 * k), 24,
                       alpha(IM_COL32_WHITE, r.off ? 0.4f : 1));
    row_end(r);
    ImGui::PopID();
    return hit && !selected;
}

bool opt_action(const char *label, const char *value, const char *desc, bool upper) {
    (void)upper;
    const char *v = value && *value ? value : NULL;  // (not translated: a key's name can be a menu word too, see option_rows.h)
    float vw = v ? text_size(F_VALUE, v).x + 12 * k : 0;
    ImGui::PushID(label);
    Row r = row_layout(label, desc, vw + 20 * k, 30 * k, false);
    bool hit = row_item(r);
    row_copy(r);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float al = r.off ? 0.4f : 1, cy = r.ctl.y + r.ctl_h * 0.5f;
    if (v) text(dl, F_VALUE, ImVec2(r.ctl.x, cy - size(F_VALUE) * 0.5f), alpha(col::choice_text, al), v);
    icon(dl, I_ARROW_RIGHT, ImVec2(r.ctl.x + r.ctl_w - 10 * k, cy), 20, alpha(IM_COL32_WHITE, al));
    row_end(r);
    ImGui::PopID();
    return hit;
}

void opt_info(const char *label, const char *value, const char *desc) {
    const char *v = value && *value ? tr(value) : NULL;
    float vw = v ? text_size(F_VALUE, v).x : 0;
    ImGui::PushID(label);
    Row r = row_layout(label, desc, vw, size(F_VALUE), false);
    ImGui::SetCursorScreenPos(r.a);
    ImGui::Dummy(ImVec2(r.b.x - r.a.x, r.b.y - r.a.y));
    row_copy(r);
    if (v) text(ImGui::GetWindowDrawList(), F_VALUE, r.ctl, alpha(col::choice_text, r.off ? 0.4f : 1), v);
    row_end(r);
    ImGui::PopID();
}

// ------------------------------------------------------------------ room cards, empty lists
bool opt_card(const char *name, const char *detail, int ic, const char *count, const char *action) {
    bool off = g_next_disabled;
    g_next_disabled = false;
    float x0, x1;
    row_edges(&x0, &x1);
    bool nar = narrow();
    float px = (nar ? 12 : 20) * k, py = (nar ? 16 : 18) * k, gap = (nar ? 10 : 16) * k, av = 44 * k;
    const char *act = action ? tr(action) : "", *cnt = count && !nar ? count : "";
    float aw = text_size(F_HELP, act).x + 6 * k + 20 * k, cw = *cnt ? text_size(F_HELP, cnt).x + (nar ? 7 : 17) * k : 0;
    float tw = (x1 - x0) - 2 * px - av - gap - gap - aw - cw;
    const char *n = name ? name : "", *d = detail && *detail ? tr(detail) : NULL;
    float nh = text_size(F_OPTION, n, tw, 1.35f).y, dh = d ? 5 * k + text_size(F_HELP, d, tw, 1.5f).y : 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = fmaxf(90 * k, 2 * py + fmaxf(av, nh + dh));
    int *rows = level_rows();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (*rows > 0) dl->AddLine(ImVec2(x0, p.y), ImVec2(x1, p.y), col::row_divider, fmaxf(1, k));
    (*rows)++;
    ImGui::PushID(n);
    ImGui::PushID(detail ? detail : "");
    ImGui::BeginDisabled(off);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    bool hit = ImGui::InvisibleButton("##card", ImVec2(x1 - x0, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool foc = nav_focused(), hov = ImGui::IsItemHovered() && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse;
    bool held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    if (g_take_first && !off) {
        g_take_first = false;
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
    }
    ImGui::PopID();
    ImGui::PopID();
    ImVec2 a(x0, p.y), b(x1, p.y + h);
    float al = off ? 0.4f : 1, cy = p.y + h * 0.5f;
    if (held || hov) dl->AddRectFilled(a, b, held ? IM_COL32(216, 224, 201, 14) : col::room_hover);
    ImVec2 ava(x0 + px, cy - av * 0.5f);
    if (ic >= 100) sicon(dl, (SheikahIcon)(ic - 100), ImVec2(ava.x + av * 0.5f, cy), 28, al);  // (its own gold frame)
    else {
        dl->AddRectFilled(ava, ImVec2(ava.x + av, ava.y + av), alpha(col::avatar_fill, al), 13 * k);
        dl->AddRect(ava, ImVec2(ava.x + av, ava.y + av), alpha(col::avatar_border, al), 13 * k, 0, fmaxf(1, k));
        icon(dl, (Icon)ic, ImVec2(ava.x + av * 0.5f, cy), 24, alpha(IM_COL32_WHITE, al));
    }
    float tx = ava.x + av + gap, ty = cy - (nh + dh) * 0.5f;
    text(dl, F_OPTION, ImVec2(tx, ty), alpha(col::text_primary, al), n, tw, 1.35f);
    if (d) text(dl, F_HELP, ImVec2(tx, ty + nh + 5 * k), alpha(col::text_secondary, al), d, tw, 1.5f);
    float rx = x1 - px - 20 * k;
    icon(dl, I_ARROW_RIGHT, ImVec2(rx + 10 * k, cy), 20, alpha(IM_COL32_WHITE, al));
    float axt = rx - 6 * k - text_size(F_HELP, act).x;
    text(dl, F_HELP, ImVec2(axt, cy - size(F_HELP) * 0.5f), alpha(col::room_right, al), act);
    if (*cnt) text(dl, F_HELP, ImVec2(axt - cw, cy - size(F_HELP) * 0.5f), alpha(col::room_right, al), cnt);
    if (foc) focus_ring(dl, ImVec2(a.x + 10.5f * k, a.y + 10.5f * k), ImVec2(b.x - 10.5f * k, b.y - 10.5f * k), 10 * k);
    ImGui::SetCursorScreenPos(ImVec2(x0, b.y));
    ImGui::Dummy(ImVec2(0, 0));
    return hit && !off;
}

void opt_empty(const char *line, const char *small_line) {
    float x0, x1;
    row_edges(&x0, &x1);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = (x1 - x0) - 40 * k, y = p.y + 30 * k;
    const char *t = tr(line);
    ImVec2 s = text_size(F_VALUE, t, w, 1.7f * 16 / 17);
    text(dl, F_VALUE, ImVec2(x0 + ((x1 - x0) - s.x) * 0.5f, y), col::empty_text, t, w, 1.7f * 16 / 17);
    y += s.y;
    if (small_line) {
        const char *u = tr(small_line);
        ImVec2 s2 = text_size(F_HELP, u, w, 1.7f * 16 / 14);
        text(dl, F_HELP, ImVec2(x0 + ((x1 - x0) - s2.x) * 0.5f, y), col::empty_text, u, w, 1.7f * 16 / 14);
        y += s2.y;
    }
    ImGui::SetCursorScreenPos(ImVec2(x0, y + 30 * k));
    ImGui::Dummy(ImVec2(0, 0));
    (*level_rows())++;
}

// ------------------------------------------------------------------ text fields
static ImGuiID g_text_editing;  // the text row whose field is active (one at a time)
bool opt_text_editing(const char *label) { return g_text_editing && g_text_editing == ImGui::GetID(label); }

bool opt_text(const char *label, char *buf, size_t cap, const char *hint, const char *desc, int flags) {
    ImGuiID tid = ImGui::GetID(label);
    ImGui::PushID(label);
    Row r = row_layout(label, desc, 280 * k, 50 * k, true);
    ImGui::SetCursorScreenPos(r.a);
    ImGui::Dummy(ImVec2(r.b.x - r.a.x, r.b.y - r.a.y));  // (the row's space; the field is the item)
    row_copy(r);
    ImGui::SetCursorScreenPos(r.ctl);
    ImFont *ft = font(F_VALUE);
    ImGui::PushFont(ft);
    // (the size the field's text is drawn at, whatever global scale the context has: the start screen sets one)
    ImGui::SetWindowFontScale(size(F_VALUE) / (ft->FontSize * ImGui::GetIO().FontGlobalScale));
    float fs = ImGui::GetFontSize();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14 * k, fmaxf(0, (50 * k - fs) * 0.5f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10 * k);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, fmaxf(1, k));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, col::field_fill);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, col::field_fill);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, col::field_fill);
    ImGui::PushStyleColor(ImGuiCol_Border, col::field_border);
    ImGui::PushStyleColor(ImGuiCol_Text, col::field_text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, col::field_placeholder);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    ImGui::SetNextItemWidth(r.ctl_w);
    ImGui::BeginDisabled(r.off);
    ImGuiInputTextFlags f = ImGuiInputTextFlags_EnterReturnsTrue;
    if (flags & OPT_TEXT_PASSWORD) f |= ImGuiInputTextFlags_Password;
    if (flags & OPT_TEXT_NUMBER) f |= ImGuiInputTextFlags_CharsDecimal;
    if (g_take_first && !r.off) ImGui::SetKeyboardFocusHere(), g_take_first = false;
    bool entered = ui_input_text("##text", buf, cap, f, hint ? tr(hint) : NULL, label);
    bool foc = nav_focused();
    if (ImGui::IsItemActive()) g_text_editing = tid;
    else if (g_text_editing == tid) g_text_editing = 0;
    ImGui::EndDisabled();
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(3);
    ImGui::SetWindowFontScale(1);
    ImGui::PopFont();
    if (foc) focus_ring(ImGui::GetWindowDrawList(), r.ctl, ImVec2(r.ctl.x + r.ctl_w, r.ctl.y + r.ctl_h), 10 * k);
    row_end(r);
    ImGui::PopID();
    return entered;
}
