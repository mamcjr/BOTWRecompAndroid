// Co-op overlay drawing: the other players' names above their heads and their arrows on the map.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/ui/menu.mm coop_tags_draw / coop_arrows_draw.
//
// The game thread (runtime/coop_looks.inc, coop_map.inc) publishes snapshots (a sequence counter around each write);
// this reads them on the render thread through coop_name_tags / coop_map_arrows and draws with ImGui's background draw
// list, so the menus and the touch controls stay on top. Everything is in fractions of the window or of the game's
// 1280x720 UI layout, so it fits any window size and aspect.
#include <float.h>
#include <math.h>

#include "imgui.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

#include "i18n.h"
#include "ui_theme.h"

extern "C" {
#include "../coop_net.h"
#include "../coop_session.h"
}

// The tag colours (a light version of the player's colour, readable on the sky and the grass) and the arrow fills
static const ImU32 k_tag_rgb[COOP_TINT_COUNT] = {
    IM_COL32(255, 255, 255, 255), IM_COL32(255, 120, 110, 255), IM_COL32(130, 170, 255, 255),
    IM_COL32(130, 240, 140, 255), IM_COL32(255, 230, 100, 255), IM_COL32(205, 150, 255, 255),
    IM_COL32(190, 190, 190, 255), IM_COL32(255, 255, 255, 255)};
static const ImU32 k_arrow_rgb[COOP_TINT_COUNT] = {
    IM_COL32(110, 215, 255, 255), IM_COL32(235, 55, 45, 255), IM_COL32(45, 105, 255, 255),
    IM_COL32(55, 200, 75, 255), IM_COL32(255, 215, 40, 255), IM_COL32(170, 75, 235, 255),
    IM_COL32(25, 25, 25, 255), IM_COL32(250, 250, 250, 255)};

static ImU32 with_alpha(ImU32 c, int a) { return (c & ~IM_COL32_A_MASK) | ((ImU32)a << IM_COL32_A_SHIFT); }

// Names: x, y are 0..1 of the game image (which has the aspect the game rendered with, fitted into the window and
// centred); a dark outline around each name.
static void tags_draw(ImDrawList *dl, float W, float H) {
    CoopNameTag t[COOP_MAX_PLAYERS];
    int n = coop_name_tags(t, COOP_MAX_PLAYERS);
    ImFont *font = ImGui::GetFont();
    if (n <= 0 || !font) return;
    for (int i = 0; i < n; i++) {
        const CoopNameTag &g = t[i];
        int a = (int)(255 * fminf(fmaxf(g.alpha, 0), 1));
        if (a <= 2 || !g.name[0]) continue;
        float aspect = g.aspect > 0.1f ? g.aspect : W / H;
        float iw = W, ih = H;  // (the game image in the window)
        if (W / H > aspect) iw = H * aspect;
        else ih = W / aspect;
        float x = (W - iw) * 0.5f + g.x * iw, y = (H - ih) * 0.5f + g.y * ih;
        float fs = fmaxf(H * 0.026f * g.size, 12.0f);  // (small: 28 px on a 1080 p window)
        char name[COOP_NAME_LEN];
        memcpy(name, g.name, sizeof name);
        name[sizeof name - 1] = 0;
        ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, name);
        ImVec2 p(x - ts.x * 0.5f, y - ts.y);
        ImU32 col = with_alpha(k_tag_rgb[g.tint >= 0 && g.tint < COOP_TINT_COUNT ? g.tint : 0], a);
        ImU32 out = IM_COL32(0, 0, 0, a * 3 / 4);
        float o = fmaxf(1.0f, fs / 16);
        static const float d[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
        for (int k = 0; k < 8; k++) dl->AddText(font, fs, ImVec2(p.x + d[k][0] * o, p.y + d[k][1] * o), out, name);
        dl->AddText(font, fs, p, col, name);
    }
}

// Arrows: x, y in the game's UI layout (1280x720, centre origin, y up), angle in radians counter-clockwise from "up",
// size in layout pixels. The layout is fitted into the window with its aspect kept, centred.
static void arrows_draw(ImDrawList *dl, float W, float H) {
    CoopMapArrow t[COOP_MAX_PLAYERS + 1];
    int n = coop_map_arrows(t, COOP_MAX_PLAYERS + 1);
    if (n <= 0) return;
    float s = fminf(W / 1280.f, H / 720.f);
    for (int i = 0; i < n; i++) {
        const CoopMapArrow &g = t[i];
        int a = (int)(255 * fminf(fmaxf(g.alpha, 0), 1));
        if (a <= 2 || !(g.size > 0)) continue;
        int tint = g.tint >= 0 && g.tint < COOP_TINT_COUNT ? g.tint : 0;
        ImU32 fill = with_alpha(k_arrow_rgb[tint], a);
        ImU32 edge = tint == COOP_TINT_BLACK ? IM_COL32(255, 255, 255, a) : IM_COL32(15, 15, 15, a);
        float cx = W * 0.5f + g.x * s, cy = H * 0.5f - g.y * s, r = g.size * 0.5f * s;
        float fx = -sinf(g.angle), fy = -cosf(g.angle), rx = -fy, ry = fx;  // (forward on the screen, y down; right)
        auto P = [&](float f, float sd) { return ImVec2(cx + (fx * f + rx * sd) * r, cy + (fy * f + ry * sd) * r); };
        ImVec2 tip = P(1.0f, 0), lb = P(-0.8f, -0.75f), notch = P(-0.35f, 0), rb = P(-0.8f, 0.75f);
        dl->AddTriangleFilled(tip, lb, notch, fill);
        dl->AddTriangleFilled(tip, notch, rb, fill);
        ImVec2 poly[4] = {tip, rb, notch, lb};
        dl->AddPolyline(poly, 4, edge, ImDrawFlags_Closed, fmaxf(1.5f, r * 0.14f));
        ImFont *font = ImGui::GetFont();
        if (g.rim && g.dist >= 0 && font) {  // (minimap rim pin: how far, just inside the pin, like "300m"; SavageWind-Coop 0.3.x)
            char lab[24];
            int m = (int)(g.dist + 0.5f);
            if (m >= 1000) snprintf(lab, sizeof lab, "%.1fkm", m / 1000.f); else snprintf(lab, sizeof lab, "%dm", m);
            float fs = fmaxf(11.f, 15.f * s);
            ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, lab);
            ImVec2 p(W * 0.5f + g.lx * s - ts.x * 0.5f, H * 0.5f - g.ly * s - ts.y * 0.5f);
            static const float d8[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
            for (int k = 0; k < 8; k++)
                dl->AddText(font, fs, ImVec2(p.x + d8[k][0] * 1.2f, p.y + d8[k][1] * 1.2f), IM_COL32(0, 0, 0, a * 3 / 4), lab);
            dl->AddText(font, fs, p, IM_COL32(255, 255, 255, a), lab);
        }
    }
}

// A guest on its title screen while the host isn't in its world (coop_session_hold)
extern "C" bool framepace_on_title(void);
static bool hold_now(void) { return coop_session_hold() && framepace_on_title(); }
// A co-op session's news (runtime/coop_session.c), over the game for 8 s from the moment it can be seen
static const double NOTICE_S = 8;
static unsigned notice_seq;
static double notice_at;
static bool notice_now(CoopSessionNotice *n) {
    coop_session_notice(n);
    if (!n->kind) return false;
    double now = SDL_GetTicks() / 1000.0;
    if (n->seq != notice_seq) notice_seq = n->seq, notice_at = now;
    return now - notice_at < NOTICE_S;
}
static void toast_draw(const char *line, float a, ImVec2 d);
static void hold_draw(ImVec2 d) {
    CoopSessionStatus st;
    coop_session_status(&st);
    char line[400];
    snprintf(line, sizeof line, tr("Waiting for %s to enter the world..."), st.host[0] ? st.host : tr("the host"));
    toast_draw(line, 1, d);
}
static void notice_draw(const CoopSessionNotice &n, ImVec2 d) {
    static const char *const texts[COOP_SES_N_COUNT] = {
        "",
        "You are in %s's world. Choose Continue on the title screen.",
        "You are back in your own world, with what your Link earned in %s's world.",
        "You are back in your own world. Nothing changed in %s's world.",
        "The game closed while you were in %s's world. Your Link is back in your own save.",
        "What your Link earned in %s's world could not be put in your save. It is kept, and tried again at the next start.",
        "The connection to %s was lost. You can wait, or leave from the Multiplayer page.",
    };
    char line[400];
    snprintf(line, sizeof line, tr(texts[n.kind]), n.host[0] ? n.host : tr("the host"));
    toast_draw(line, (float)fmin(1.0, (NOTICE_S - (SDL_GetTicks() / 1000.0 - notice_at)) / 0.4), d);
}
static void toast_draw(const char *line, float a, ImVec2 d) {
    ui::frame_begin(d.y);
    float k = ui::k;
    if (a <= 0) return;
    ImVec2 ts = ui::text_size(ui::F_VALUE, line, fminf(620 * k, d.x * 0.8f)), sz(ts.x + 48 * k, ts.y + 30 * k);
    ImVec4 in = ui::insets();
    ImVec2 p((d.x - sz.x) * 0.5f, in.y + 24 * k);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), ui::alpha(ui::col::toast_fill, a), 12 * k);
    ui::text(dl, ui::F_VALUE, ImVec2(p.x + 24 * k, p.y + 15 * k), ui::alpha(ui::col::toast_text, a), line, ts.x + 1);
}

// Something to draw now? (menu_render skips the ImGui frame when nothing wants one)
extern "C" bool coop_draw_pending(void) {
    CoopSessionNotice n;
    return coop_name_tags(NULL, 0) > 0 || coop_map_arrows(NULL, 0) > 0 || hold_now() || notice_now(&n);
}

// Inside an ImGui frame (between NewFrame and Render); the game thread's snapshots drawn on the background list.
extern "C" void coop_draw_overlay(void) {
    static int tag_log = -1;  // (LARECOMP_COOP_TAGLOG=1: how many overlay frames had names, every 300)
    static unsigned drawn, with;
    if (tag_log < 0) tag_log = getenv("LARECOMP_COOP_TAGLOG") && atoi(getenv("LARECOMP_COOP_TAGLOG")) != 0;
    if (tag_log) {
        drawn++, with += coop_name_tags(NULL, 0) > 0;
        if (drawn >= 300) {
            SDL_Log("[coop] tags drawn: %u of %u overlay frames had names", with, drawn);
            drawn = with = 0;
        }
    }
    if (!coop_draw_pending()) return;
    ImVec2 d = ImGui::GetIO().DisplaySize;
    if (!(d.x > 8) || !(d.y > 8)) return;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    tags_draw(dl, d.x, d.y);
    arrows_draw(dl, d.x, d.y);
    CoopSessionNotice n;
    if (hold_now()) hold_draw(d);
    else if (notice_now(&n)) notice_draw(n, d);
}
