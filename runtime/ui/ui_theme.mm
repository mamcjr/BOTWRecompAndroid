// BOTW Mobile UI v2.1: tokens, fonts, icons, background and shared controls (ui_theme.h).
#include "ui_theme.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "imgui_internal.h"

#include "i18n.h"
#include "../paths.h"

#ifdef __ANDROID__
#include <jni.h>
#endif

extern "C" uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);  // nvn/vulkan/imgui_glue.cpp
extern float g_screen_dp;   // ui/menu.mm: the screen's px a dp (0: not known yet)
extern int g_screen_h_px;   // and its height in pixels

namespace ui {

float k = 1;

// Karla's ascent + descent is 1.169 em: ImGui's font size is that height, CSS's is the em - so a CSS size s is an
// ImGui size s * EM, and the letters come out as large as the reference's
static const float EM = 1.169f;

// ------------------------------------------------------------------ fonts
// The roles' CSS size and the face they are baked in (one baked size per face and size band: drawn smaller from it)
enum Face { REG_S, REG_L, TEXT, SEMI_S, SEMI_L, BOLD_S, BOLD_L, HERO, NFACE };
static const struct { float css; Face face; } k_role[F_COUNT] = {
    {12, REG_S}, {28, SEMI_L}, {25, SEMI_L}, {17, SEMI_S}, {12, BOLD_S}, {19, TEXT},   {14, REG_S},
    {17, REG_L}, {16, SEMI_S}, {15, REG_L},  {11, SEMI_S}, {24, BOLD_L}, {19, REG_L}, {13, REG_S},
    {65, HERO},  {21, BOLD_L}, {22, BOLD_L}, {18, SEMI_S}, {23, SEMI_L},
};
// (the hero face: the game's name, in English everywhere - its few letters only, the atlas stays small at 65)
static const ImWchar k_hero_ranges[] = {' ', ' ', 'B', 'B', 'W', 'W', 'a', 'a', 'd', 'f', 'h', 'i', 'l', 'l', 'o', 'o',
                                        'r', 't', 0};
static const struct { const char *file; float css; const ImWchar *ranges; } k_face[NFACE] = {
    {"Karla-Regular.ttf", 14}, {"Karla-Regular.ttf", 19}, {"Karla-Text.ttf", 19}, {"Karla-SemiBold.ttf", 17},
    {"Karla-SemiBold.ttf", 28}, {"Karla-Bold.ttf", 12}, {"Karla-Bold.ttf", 24}, {"Karla-Medium.ttf", 65, k_hero_ranges},
};
static float g_size_ov;  // (SizeOverride: a CSS size for the role drawn now; 0 none)
SizeOverride::SizeOverride(float css) : prev(g_size_ov) { g_size_ov = css; }
SizeOverride::~SizeOverride() { g_size_ov = prev; }

struct Ctx {
    ImGuiContext *ctx;
    ImFont *face[NFACE];
    float baked_k;
    ImTextureID icons, bg, sicons;
    int bg_w, bg_h;
    bool icons_tried, bg_tried, sicons_tried;
};
static Ctx g_ctxs[4];

static Ctx *cur(bool add = false) {
    ImGuiContext *c = ImGui::GetCurrentContext();
    for (Ctx &x : g_ctxs) if (x.ctx == c) return &x;
    if (!add) return NULL;
    for (Ctx &x : g_ctxs) if (!x.ctx) { memset(&x, 0, sizeof x); x.ctx = c; return &x; }
    return NULL;
}

float font_scale(void) {
    static float fs = -1;
    if (fs > 0) return fs;
    fs = 1;
#ifdef __ANDROID__
    // Android's font size setting (Settings > Display > Font size): Configuration.fontScale
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (env && act) {
        jclass ac = env->GetObjectClass(act);
        jmethodID gr = env->GetMethodID(ac, "getResources", "()Landroid/content/res/Resources;");
        jobject res = gr ? env->CallObjectMethod(act, gr) : NULL;
        jclass rc = res ? env->GetObjectClass(res) : NULL;
        jmethodID gc = rc ? env->GetMethodID(rc, "getConfiguration", "()Landroid/content/res/Configuration;") : NULL;
        jobject conf = gc ? env->CallObjectMethod(res, gc) : NULL;
        jclass cc = conf ? env->GetObjectClass(conf) : NULL;
        jfieldID f = cc ? env->GetFieldID(cc, "fontScale", "F") : NULL;
        if (f) fs = env->GetFloatField(conf, f);
        if (env->ExceptionCheck()) env->ExceptionClear(), fs = 1;
        for (jobject o : {(jobject)cc, conf, (jobject)rc, res, (jobject)ac, act})
            if (o) env->DeleteLocalRef(o);
    }
#endif
    // (bigger letters are wanted, but past 1.3 a landscape phone shows about one row: the rows scroll, the menu stays usable)
    fs = fs < 0.85f ? 0.85f : fs > 1.3f ? 1.3f : fs;
    if (getenv("LARECOMP_UI_FONT_SCALE")) fs = (float)atof(getenv("LARECOMP_UI_FONT_SCALE"));  // (test)
    return fs;
}

float px_per_dp(float target_h) {
    float density = g_screen_dp, screen_h = (float)g_screen_h_px;
    if (!(density > 0) || !(screen_h > 0)) {  // (the start screen may draw before the menu saw the window)
        SDL_DisplayID d = SDL_GetPrimaryDisplay();
        density = d ? SDL_GetDisplayContentScale(d) : 0;
        const SDL_DisplayMode *m = d ? SDL_GetCurrentDisplayMode(d) : NULL;
        if (m) screen_h = (float)(m->w < m->h ? m->w : m->h);  // (the menus are landscape)
    }
#ifndef __ANDROID__
    if (!(density > 0)) density = 1;
#endif
    if (!(density > 0)) density = 2.75f;
    if (!(screen_h > 0) || !(target_h > 0)) screen_h = target_h = 1;
    // (0.85: the user's call on the POCO, 2026-11-28 - the package's units at the phone's density came out 15% too big;
    // 0.78: "a bit smaller" again, 2026-12-01)
    float v = density * target_h / screen_h * font_scale() * 0.78f;
    if (getenv("LARECOMP_UI_DP")) v = (float)atof(getenv("LARECOMP_UI_DP"));  // (test)
    return v > 0.5f ? v : 0.5f;
}

bool add_fonts(ImFontAtlas *atlas, float pd, bool again) {
    Ctx *c = cur(true);
    if (!c) return false;
    // (a new context: the start screen makes one each time it shows, maybe where the last one was - nothing of the
    // old one's, its textures went with its backend; again: the same one, only its faces new)
    if (!again) {
        ImGuiContext *keep = c->ctx;
        memset(c, 0, sizeof *c);
        c->ctx = keep;
    }
    c->baked_k = pd;
    // Latin with its accents, Latin Extended-A, dashes and quotes, the ellipsis, arrows, the check mark
    static const ImWchar ranges[] = {0x20, 0xFF, 0x100, 0x17F, 0x2010, 0x2027, 0x2030, 0x203A, 0x2190, 0x2193, 0x2713, 0x2713, 0};
    bool ok = true;
    for (int f = 0; f < NFACE; f++) {
        char path[1100], dev[160];
        snprintf(dev, sizeof dev, "third_party/fonts/Karla/%s", k_face[f].file);
        c->face[f] = NULL;
        if (!rt_resource(k_face[f].file, dev, path, sizeof path)) { ok = false; continue; }
        if (FILE *fp = fopen(path, "rb")) fclose(fp);  // (a missing file is an assertion in ImGui)
        else { ok = false; continue; }
        ImFontConfig cfg;
        cfg.OversampleH = 1, cfg.OversampleV = 1, cfg.PixelSnapH = true;
        float px = roundf(k_face[f].css * EM * pd);
        c->face[f] = atlas->AddFontFromFileTTF(path, px, &cfg, k_face[f].ranges ? k_face[f].ranges : ranges);
        if (c->face[f] && !k_face[f].ranges) i18n_merge_fonts(atlas, px);  // (the menu language's other letters: ui/i18n.mm)
        else ok = false;
    }
    if (i18n_is_rtl()) {
        // ImGui's built-in text-bearing controls align Arabic labels from the right.
        ImGuiStyle &style = ImGui::GetStyle();
        style.ButtonTextAlign = ImVec2(1.0f, 0.5f);
        style.SelectableTextAlign = ImVec2(1.0f, 0.5f);
        style.WindowTitleAlign = ImVec2(1.0f, 0.5f);
    }
    return ok;
}

ImFont *font(Font f) {
    Ctx *c = cur();
    ImFont *ft = c ? c->face[k_role[f].face] : NULL;
    return ft ? ft : ImGui::GetFont();
}
float size(Font f) { return (g_size_ov > 0 ? g_size_ov : k_role[f].css) * EM * k; }

void frame_begin(float target_h) { k = px_per_dp(target_h); }

static volatile float g_insets[4];  // (fractions of the window; the main thread writes, render threads read)
void set_insets(float l, float t, float r, float b) { g_insets[0] = l, g_insets[1] = t, g_insets[2] = r, g_insets[3] = b; }
ImVec4 insets(void) {
    // (the sides only: the app is immersive full screen, landscape - no status or navigation bar over it - and the
    // top inset Android still reports, the status bar's, left a band empty over the menus: the user, 2026-11-28. The
    // camera cutout is on a side in landscape)
    ImVec2 d = ImGui::GetIO().DisplaySize;
    return ImVec4(g_insets[0] * d.x, 0, g_insets[2] * d.x, 0);
}

ImU32 alpha(ImU32 c, float a) {
    float na = (float)((c >> IM_COL32_A_SHIFT) & 0xFF) * (a < 0 ? 0 : a > 1 ? 1 : a);
    return (c & ~IM_COL32_A_MASK) | ((ImU32)(na + 0.5f) << IM_COL32_A_SHIFT);
}

// ------------------------------------------------------------------ text
static const char *next_utf8(const char *s, const char *end) {
    const char *n = s + 1;
    while (n < end && ((unsigned char)*n & 0xC0) == 0x80) n++;
    return n;
}

// One line with tracking (letter by letter) or without
static float line_width(ImFont *ft, float sz, const char *s, const char *e, float tr) {
    if (tr == 0) return ft->CalcTextSizeA(sz, FLT_MAX, 0, s, e).x;
    float w = 0;
    int n = 0;
    for (const char *c = s; c < e; c = next_utf8(c, e), n++) w += ft->CalcTextSizeA(sz, FLT_MAX, 0, c, next_utf8(c, e)).x + tr;
    return n ? w - tr : 0;
}
static void line_draw(ImDrawList *dl, ImFont *ft, float sz, ImVec2 p, ImU32 c, const char *s, const char *e, float tr) {
    if (tr == 0) { dl->AddText(ft, sz, p, c, s, e); return; }
    for (const char *ch = s; ch < e; ch = next_utf8(ch, e)) {
        const char *n = next_utf8(ch, e);
        dl->AddText(ft, sz, p, c, ch, n);
        p.x += ft->CalcTextSizeA(sz, FLT_MAX, 0, ch, n).x + tr;
    }
}

// Lays the text out (paragraphs at '\n', words wrapped at `wrap`), calling fn(line start, end, x offset 0, y) per line
template <class F>
static ImVec2 layout(Font f, const char *s, const char *end, float wrap, float lh, float tracking, F fn) {
    ImFont *ft = font(f);
    float sz = size(f), tr = tracking * k;
    // (CSS: each line `lh` x the size tall, the font's ascent + descent centred in it - a line height under the font's
    // own, as the hero's 0.98, overlaps the boxes a little, as a browser does)
    float css = (g_size_ov > 0 ? g_size_ov : k_role[f].css) * k, adv = lh > 0 ? lh * css : sz;
    float lead = (adv - sz) * 0.5f;
    if (!end) end = s + strlen(s);
    float y = 0, w = 0;
    const char *p = s;
    while (true) {
        const char *pe = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (!pe) pe = end;
        const char *l = p;
        do {
            const char *le = pe;
            if (wrap > 0 && tr == 0) {
                le = ft->CalcWordWrapPositionA(sz / ft->FontSize, l, pe, wrap);
                if (le <= l) le = next_utf8(l, pe);
            }
            const char *te = le;
            while (te > l && (te[-1] == ' ' || te[-1] == '\t')) te--;
            float lw = line_width(ft, sz, l, te, tr);
            w = fmaxf(w, lw);
            fn(l, te, y + lead);
            y += adv;
            l = le;
            while (l < pe && (*l == ' ' || *l == '\t')) l++;
        } while (l < pe);
        if (pe >= end) break;
        p = pe + 1;
    }
    return ImVec2(w, y);
}

ImVec2 text_size(Font f, const char *s, float wrap, float lh, float tracking, const char *end) {
    if (!s) return ImVec2(0, 0);
    return layout(f, s, end, wrap, lh, tracking, [](const char *, const char *, float) {});
}

float text(ImDrawList *dl, Font f, ImVec2 p, ImU32 c, const char *s, float wrap, float lh, float tracking, const char *end) {
    if (!s) return 0;
    ImFont *ft = font(f);
    float sz = size(f), tr = tracking * k;
    return layout(f, s, end, wrap, lh, tracking, [&](const char *l, const char *e, float y) {
               line_draw(dl, ft, sz, ImVec2(roundf(p.x), roundf(p.y + y)), c, l, e, tr);
           }).y;
}

// ------------------------------------------------------------------ textures
static ImTextureID load_png(const char *asset, const char *dev, int *w, int *h) {
    char path[1100];
    if (!rt_resource(asset, dev, path, sizeof path)) return 0;
    SDL_Surface *src = SDL_LoadPNG(path);
    SDL_Surface *rgba = src ? SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (src) SDL_DestroySurface(src);
    if (!rgba) return 0;
    std::vector<uint8_t> px((size_t)rgba->w * rgba->h * 4);
    for (int y = 0; y < rgba->h; y++)
        memcpy(px.data() + (size_t)y * rgba->w * 4, (const uint8_t *)rgba->pixels + (size_t)y * rgba->pitch, (size_t)rgba->w * 4);
    ImTextureID t = (ImTextureID)vk_imgui_texture_rgba(px.data(), rgba->w, rgba->h);
    if (w) *w = rgba->w;
    if (h) *h = rgba->h;
    SDL_DestroySurface(rgba);
    return t;
}

// ------------------------------------------------------------------ icons: a 6 x 3 grid of 72 px cells (80 apart, 4 in)
// in a 512 x 256 atlas (assets/atlas/icons.json)
static const unsigned char k_icon_cell[I_NONE][2] = {
    {0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0},  // crest, chevron-down, arrow-left, arrow-right, arrow-out, copy
    {2, 1}, {3, 1}, {0, 1}, {1, 1},                  // check, close, home, lock
    {0, 2}, {5, 1}, {1, 2}, {4, 1},                  // network, player, plus, warning
};

void icon(ImDrawList *dl, Icon i, ImVec2 c, float sz, ImU32 tint) {
    if (i < 0 || i >= I_NONE) return;
    Ctx *x = cur(true);
    if (!x) return;
    if (!x->icons && !x->icons_tried) {
        x->icons_tried = true;
        x->icons = load_png("ui-icons@3x.png", "assets/artwork/ui-icons-v2@3x.png", NULL, NULL);
    }
    if (!x->icons) return;
    float u0 = (4 + 80 * k_icon_cell[i][0]) / 512.0f, v0 = (4 + 80 * k_icon_cell[i][1]) / 256.0f;
    float h = sz * k * 0.5f;
    dl->AddImage(x->icons, ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), ImVec2(u0, v0),
                 ImVec2(u0 + 72 / 512.0f, v0 + 72 / 256.0f), tint);
}

// ------------------------------------------------------------------ the approved Sheikah icons: 4 x 3 cells of 120 px,
// 8 px gutters, 4 px around, in a 512 x 384 atlas (assets/icons-approved-v3/atlas.json)
void sicon(ImDrawList *dl, SheikahIcon i, ImVec2 c, float sz, float al) {
    if (i < 0 || i >= S_NONE) return;
    Ctx *x = cur(true);
    if (!x) return;
    if (!x->sicons && !x->sicons_tried) {
        x->sicons_tried = true;
        x->sicons = load_png("ui-icons-sheikah@3x.png", "assets/artwork/ui-icons-sheikah-v3@3x.png", NULL, NULL);
    }
    if (!x->sicons) return;
    int col = i % 4, row = i / 4;
    float u0 = (4 + 128 * col) / 512.0f, v0 = (4 + 128 * row) / 384.0f;
    float h = sz * k * 0.5f;
    dl->AddImage(x->sicons, ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), ImVec2(u0, v0),
                 ImVec2(u0 + 120 / 512.0f, v0 + 120 / 384.0f), alpha(IM_COL32_WHITE, al));
}

// ------------------------------------------------------------------ background
void background_art(ImDrawList *dl, ImVec2 a, ImVec2 b, float focus_x) {
    Ctx *x = cur(true);
    if (x && !x->bg && !x->bg_tried) {
        x->bg_tried = true;
        x->bg = load_png("launcher-background.png", "assets/artwork/great-plateau-background-v2.png", &x->bg_w, &x->bg_h);
    }
    float W = b.x - a.x, H = b.y - a.y;
    dl->AddRectFilled(a, b, IM_COL32(0x10, 0x21, 0x26, 0xFF));
    if (x && x->bg && x->bg_w > 0 && x->bg_h > 0) {  // (cover; the spare width cut around focus_x)
        float s = fmaxf(W / x->bg_w, H / x->bg_h), iw = x->bg_w * s, ih = x->bg_h * s;
        ImVec2 p(a.x + (W - iw) * focus_x, a.y + (H - ih) * 0.5f);
        dl->AddImage(x->bg, p, ImVec2(p.x + iw, p.y + ih));
    }
}

void background(ImDrawList *dl, ImVec2 a, ImVec2 b) {
    float W = b.x - a.x, H = b.y - a.y;
    background_art(dl, a, b);
    // linear-gradient(115deg, start, end): along (sin 115°, -cos 115°) in screen space; the gradient line is
    // |W sin| + |H cos| long, through the centre. Linear across the rectangle: its corners' colours are exact.
    float ang = 115 * 3.14159265f / 180, dx = sinf(ang), dy = -cosf(ang), len = fabsf(W * dx) + fabsf(H * dy);
    auto at = [&](float px, float py) {
        float t = ((px - (a.x + W * 0.5f)) * dx + (py - (a.y + H * 0.5f)) * dy) / len + 0.5f;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        ImVec4 s = ImGui::ColorConvertU32ToFloat4(col::background_start), e = ImGui::ColorConvertU32ToFloat4(col::background_end);
        return ImGui::ColorConvertFloat4ToU32(ImVec4(s.x + (e.x - s.x) * t, s.y + (e.y - s.y) * t, s.z + (e.z - s.z) * t,
                                                     s.w + (e.w - s.w) * t));
    };
    dl->AddRectFilledMultiColor(a, b, at(a.x, a.y), at(b.x, a.y), at(b.x, b.y), at(a.x, b.y));
}

// ------------------------------------------------------------------ focus
bool nav_focused(void) { return ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible; }

void focus_ring(ImDrawList *dl, ImVec2 a, ImVec2 b, float r) {
    float o = 3 * k + 1.5f * k;  // (3 out, the 3-wide line centred on its middle)
    dl->AddRect(ImVec2(a.x - o, a.y - o), ImVec2(b.x + o, b.y + o), col::focus, r + o, 0, 3 * k);
}

// ------------------------------------------------------------------ the Discord pill
// The logo (Discord's mark, its 127 x 96 outline with the arcs as curves), w pixels wide, centred on c; eyes in `eyes`
static void discord_logo(ImDrawList *dl, ImVec2 c, float w, ImU32 body, ImU32 eyes) {
    float s = w / 127.14f;
    ImVec2 o(c.x - 63.57f * s, c.y - 48.18f * s);
    auto P = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
    dl->PathLineTo(P(107.7f, 8.07f));
    dl->PathBezierQuadraticCurveTo(P(95, 3), P(81.47f, 0));
    dl->PathLineTo(P(78.11f, 6.83f));
    dl->PathBezierQuadraticCurveTo(P(63.57f, 4.65f), P(49, 6.83f));
    dl->PathLineTo(P(45.64f, 0));
    dl->PathBezierQuadraticCurveTo(P(32.2f, 3), P(19.39f, 8.09f));
    dl->PathBezierCubicCurveTo(P(2.79f, 32.65f), P(-1.71f, 56.6f), P(0.54f, 80.21f));
    dl->PathBezierQuadraticCurveTo(P(14.5f, 91), P(32.71f, 96.36f));
    dl->PathLineTo(P(39.6f, 85.25f));
    dl->PathLineTo(P(28.75f, 80.07f));
    dl->PathLineTo(P(31.41f, 78.07f));
    dl->PathBezierQuadraticCurveTo(P(63.57f, 92.4f), P(95.73f, 78.07f));
    dl->PathLineTo(P(98.39f, 80.07f));
    dl->PathLineTo(P(87.52f, 85.26f));
    dl->PathLineTo(P(94.41f, 96.36f));
    dl->PathBezierQuadraticCurveTo(P(112.6f, 91), P(126.6f, 80.22f));
    dl->PathBezierCubicCurveTo(P(129.24f, 52.84f), P(122.09f, 29.11f), P(107.7f, 8.07f));
    dl->_Path.pop_back();  // (back at the start: the outline closes itself)
    // (traced anticlockwise on screen; ImGui's anti-aliased fill wants clockwise, or the edge comes out hard)
    for (int i = 0, j = dl->_Path.Size - 1; i < j; i++, j--) ImSwap(dl->_Path[i], dl->_Path[j]);
    dl->PathFillConcave(body);
    dl->AddEllipseFilled(P(42.45f, 53), ImVec2(11.4f * s, 12.7f * s), eyes);
    dl->AddEllipseFilled(P(84.69f, 53), ImVec2(11.4f * s, 12.7f * s), eyes);
}

static const ImU32 k_blurple = UI_RGBA(0x58, 0x65, 0xF2, 0xFF), k_blurple_hover = UI_RGBA(0x6D, 0x78, 0xF5, 0xFF);

ImVec2 discord_size(float h) {
    SizeOverride so(15);
    return ImVec2(h * 0.4f + h * 0.62f + 8 * k + text_size(F_BUTTON, "Discord").x + h * 0.4f, h);
}

bool discord_button(ImVec2 p, float h) {
    ImVec2 sz = discord_size(h), b(p.x + sz.x, p.y + h);
    // (the touch area at least 48 tall, the pill centred in it)
    float th = fmaxf(h, 48 * k);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y - (th - h) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    bool hit = ImGui::InvisibleButton("##discord", ImVec2(sz.x, th), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool foc = nav_focused(), hov = ImGui::IsItemHovered() || ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImU32 fill = hov ? k_blurple_hover : k_blurple;
    dl->AddRectFilled(p, b, fill, h * 0.5f);
    float lw = h * 0.62f, cy = p.y + h * 0.5f;
    discord_logo(dl, ImVec2(p.x + h * 0.4f + lw * 0.5f, cy), lw, IM_COL32_WHITE, fill);
    SizeOverride so(15);
    text(dl, F_BUTTON, ImVec2(p.x + h * 0.4f + lw + 8 * k, cy - size(F_BUTTON) * 0.5f), IM_COL32_WHITE, "Discord");
    if (foc) focus_ring(dl, p, b, h * 0.5f);
    return hit;
}

// ------------------------------------------------------------------ buttons
static const float k_btn_h = 50, k_footer_h = 48;

ImVec2 button_size(const char *label, ButtonKind kind, Icon ic) {
    const char *t = tr(label);
    bool foot = kind == B_BACK || kind == B_SUBTLE;
    float padx = foot ? 16 : 21, w = text_size(F_BUTTON, t).x + 2 * padx * k;
    if (ic != I_NONE) w += (20 + 9) * k;
    return ImVec2(ceilf(w), (foot ? k_footer_h : k_btn_h) * k);
}

bool button(const char *label, ButtonKind kind, Icon ic, bool icon_after, bool disabled, float min_w) {
    const char *t = tr(label);
    ImVec2 sz = button_size(label, kind, ic);
    if (min_w > sz.x) sz.x = min_w;
    ImGui::PushID(label);
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(disabled);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    bool clicked = ImGui::InvisibleButton("##b", sz, ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool foc = nav_focused(), held = ImGui::IsItemActive();
    bool hov = ImGui::IsItemHovered() && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse;
    ImGui::EndDisabled();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + sz.x, a.y + sz.y);
    float r = 10 * k, al = disabled ? 0.4f : 1;
    ImU32 fill = 0, border = 0, text_c = col::text_primary;
    switch (kind) {
    case B_PRIMARY: fill = col::primary_fill, text_c = col::primary_text; break;
    case B_SECONDARY: fill = col::secondary_fill, border = col::secondary_border, text_c = col::secondary_text; break;
    case B_DANGER: fill = col::danger_fill, border = col::danger_border, text_c = col::danger_text; break;
    case B_BACK: fill = col::footer_back_fill, text_c = col::footer_back_text; break;
    case B_SUBTLE: text_c = col::footer_subtle; break;
    }
    if (fill) dl->AddRectFilled(a, b, alpha(fill, al), r);
    if (held || hov) dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, held ? 22 : 12), r);  // (pressed: at once, no resize)
    if (border) dl->AddRect(a, b, alpha(border, al), r, 0, fmaxf(1, k));
    float tw = text_size(F_BUTTON, t).x, iw = ic != I_NONE ? (20 + 9) * k : 0;
    float x = a.x + (sz.x - tw - iw) * 0.5f, cy = a.y + sz.y * 0.5f;
    if (ic != I_NONE && !icon_after) icon(dl, ic, ImVec2(x + 10 * k, cy), 20, alpha(kind == B_PRIMARY ? IM_COL32(40, 60, 50, 255) : IM_COL32_WHITE, al)), x += iw;
    text(dl, F_BUTTON, ImVec2(x, cy - size(F_BUTTON) * 0.5f), alpha(text_c, al), t);
    if (ic != I_NONE && icon_after)
        icon(dl, ic, ImVec2(x + tw + 9 * k + 10 * k, cy), 20, alpha(kind == B_PRIMARY ? IM_COL32(40, 60, 50, 255) : IM_COL32_WHITE, al));
    if (foc) focus_ring(dl, a, b, r);
    ImGui::PopID();
    return clicked && !disabled;
}

// (.actions: flex, gap 12, wrapping, margin-top 15)
static float g_ax0, g_ax, g_ay, g_aright, g_arow;
void actions_begin(void) {
    ImGui::Dummy(ImVec2(0, 15 * k));
    ImVec2 p = ImGui::GetCursorScreenPos();
    g_ax0 = g_ax = p.x, g_ay = p.y, g_aright = p.x + ImGui::GetContentRegionAvail().x, g_arow = 0;
}
void actions_next(const char *label, ButtonKind kind, Icon ic) {
    ImVec2 sz = button_size(label, kind, ic);
    if (g_ax > g_ax0 && g_ax + sz.x > g_aright) g_ax = g_ax0, g_ay += g_arow + 12 * k, g_arow = 0;
    ImGui::SetCursorScreenPos(ImVec2(g_ax, g_ay));
    g_ax += sz.x + 12 * k, g_arow = fmaxf(g_arow, sz.y);
}
void actions_end(void) {
    ImGui::SetCursorScreenPos(ImVec2(g_ax0, g_ay + g_arow));
    ImGui::Dummy(ImVec2(0, 0));
}

// ------------------------------------------------------------------ notices, badges
void notice(const char *t, bool error) {
    t = tr(t);
    float w = ImGui::GetContentRegionAvail().x, px = 18 * k, py = 16 * k;
    ImVec2 a = ImGui::GetCursorScreenPos();
    float th = text_size(F_NOTICE, t, w - 2 * px, 1.55f).y;
    ImVec2 b(a.x + w, a.y + th + 2 * py);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, error ? col::error_fill : col::notice_fill, 12 * k);
    dl->AddRect(a, b, error ? col::error_border : col::notice_border, 12 * k, 0, fmaxf(1, k));
    text(dl, F_NOTICE, ImVec2(a.x + px, a.y + py), error ? col::error_text : col::notice_text, t, w - 2 * px, 1.55f);
    ImGui::Dummy(ImVec2(w, b.y - a.y));
    ImGui::Dummy(ImVec2(0, 18 * k - ImGui::GetStyle().ItemSpacing.y));  // (margin-bottom 18)
}

ImVec2 badge(ImDrawList *dl, ImVec2 p, const char *t, bool draw) {
    std::string up = ui_upper(tr(t));
    ImVec2 ts = text_size(F_BADGE, up.c_str(), 0, 0, 1);
    ImVec2 sz(ts.x + 20 * k, ts.y + 14 * k);
    if (draw) {
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), col::tag_fill, 6 * k);
        dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), col::tag_border, 6 * k, 0, fmaxf(1, k));
        text(dl, F_BADGE, ImVec2(p.x + 10 * k, p.y + 7 * k), col::tag_text, up.c_str(), 0, 0, 1);
    }
    return sz;
}

// ------------------------------------------------------------------ modals
static int g_modal_depth;
bool modal_begin(const char *id) {
    ImGuiIO &io = ImGui::GetIO();
    ImVec4 in = insets();
    float avail_w = io.DisplaySize.x - in.x - in.z, avail_h = io.DisplaySize.y - in.y - in.w;
    float w = fminf(500 * k, avail_w - 24 * k);
    ImGui::SetNextWindowPos(ImVec2(in.x + avail_w * 0.5f, in.y + avail_h * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, avail_h * 0.85f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, col::modal_fill);
    ImGui::PushStyleColor(ImGuiCol_Border, col::modal_border);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, col::modal_backdrop);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 22 * k);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26 * k, 26 * k));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, fmaxf(1, k));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12 * k, 0));
    bool open = ImGui::BeginPopupModal(id, NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                                    ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(3);
    if (open) g_modal_depth++;
    return open;
}
void modal_end(void) {
    g_modal_depth--;
    ImGui::EndPopup();
}
void modal_title(const char *t) {
    t = tr(t);
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = text(ImGui::GetWindowDrawList(), F_MODAL_TITLE, p, col::modal_text, t, w);
    ImGui::Dummy(ImVec2(w, h + 12 * k));
}
void modal_body(const char *t) {
    t = tr(t);
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    // (dialog p: 16 px at line height 1.6, margin 1em above and below)
    float h = text(ImGui::GetWindowDrawList(), F_VALUE, p, col::modal_body, t, w, 1.6f * 16 / 17);
    ImGui::Dummy(ImVec2(w, h + 16 * k));
}

int confirm(const char *id, const char *title, const char *body, const char *yes, bool danger) {
    int r = 0;
    if (!modal_begin(id)) return 0;
    modal_title(title);
    modal_body(body);
    ImGui::Dummy(ImVec2(0, 4 * k));
    if (button("Cancel", B_SECONDARY)) r = -1;
    ImGui::SameLine(0, 12 * k);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (button(yes, danger ? B_DANGER : B_PRIMARY)) r = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) r = -1;
    if (r) ImGui::CloseCurrentPopup();
    modal_end();
    return r;
}

// ------------------------------------------------------------------ toast
static std::string g_toast;
static double g_toast_at;
void toast(const char *t) { g_toast = tr(t), g_toast_at = ImGui::GetTime(); }
void toast_draw(void) {
    if (g_toast.empty()) return;
    double age = ImGui::GetTime() - g_toast_at;
    if (age > 3.2 + 0.2) { g_toast.clear(); return; }
    float a = age < 0.2 ? (float)(age / 0.2) : age > 3.2 ? (float)(1 - (age - 3.2) / 0.2) : 1;
    ImGuiIO &io = ImGui::GetIO();
    ImVec4 in = insets();
    ImVec2 ts = text_size(F_VALUE, g_toast.c_str(), fminf(600 * k, io.DisplaySize.x * 0.8f));
    ImVec2 sz(ts.x + 48 * k, ts.y + 30 * k);
    ImVec2 p((io.DisplaySize.x - sz.x) * 0.5f, io.DisplaySize.y - in.w - 32 * k - sz.y);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), alpha(col::toast_fill, a), 12 * k);
    text(dl, F_VALUE, ImVec2(p.x + 24 * k, p.y + 15 * k), alpha(col::toast_text, a), g_toast.c_str(), ts.x + 1);
}

}  // namespace ui
