// Settings > Video > Benchmark (runtime/benchmark.h): its rows on the Video page, the strip over the game while it runs
// (where it is, and Stop) and the report's page, which takes the Video page's place until "Back to Video".
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <string>
#include <utility>
#include <vector>

#include "../benchmark.h"
#include "../platform.h"
extern "C" {
#include "../settings.h"
}
#include "benchmark_ui.h"
#include "i18n.h"
#include "imgui.h"
#include "option_rows.h"
#include "ui_theme.h"

using namespace ui;

extern "C" void rt_request_reboot(int kind);  // runtime/main.c (1: the game again)
extern "C" void menu_request_close(void);
extern "C" bool launcher_files_ready(void);   // ui/launcher.mm
extern "C" const char *launcher_app_version(void);
extern "C" const char *vk_gpu_desc(void), *vk_driver_desc(void);
extern "C" void renderer_get_scene_scale(float *sx, float *sy);

static bool g_open;     // the report's page
static int g_open_at;   // the frame it was last drawn, -1: not yet (left and come back to: the Video page again)
static std::vector<std::pair<std::string, std::string>> g_used;  // the settings the run started with (English, for tr())
static std::vector<const char *> g_off;  // ... and the game's effects that were off

// ------------------------------------------------------------------ the settings in use, by the Video page's names
static void take_settings(void) {
    char v[96];
    g_used.clear(), g_off.clear();
    static const char *const rates[] = {"Auto (30 / 60)", "30 fps", "60 fps", "20 fps", "40 / 45 fps", "120 fps"};
    g_used.push_back({"Frame rate", rates[g_settings.fps_mode >= 0 && g_settings.fps_mode < 6 ? g_settings.fps_mode : 0]});
    int m = g_settings.res_mode;
    if (m >= 1 && m <= 8) snprintf(v, sizeof v, "%dx", m);
    else snprintf(v, sizeof v, "%s", m == RES_DYNAMIC ? "Dynamic" : m == RES_Q75 ? "75%" : m == RES_Q50 ? "50%" : m == RES_Q25 ? "25%" : "Match display");
    g_used.push_back({"Internal resolution", v});
    int u = g_settings.upscaler;
    if (m != RES_MATCH)
        g_used.push_back({"Upscaler", u == UPSCALE_FSR1 ? "AMD FSR 1" : u == UPSCALE_SGSR1 ? "Snapdragon GSR 1" : u == UPSCALE_BICUBIC ? "Bicubic"
                                      : u == UPSCALE_BICUBIC_SHARP ? "Bicubic, sharpened" : u == UPSCALE_S2NSR ? "S2NSR" : "Bilinear"});
    if (g_settings.out_lines > 0) snprintf(v, sizeof v, "%dp", g_settings.out_lines);
    else snprintf(v, sizeof v, "%s", g_settings.out_lines == OUT_AUTO ? "Auto" : "Screen");
    g_used.push_back({"Output resolution", v});
    g_used.push_back({"Anti-aliasing", g_settings.antialias == AA_SMAA ? "SMAA" : g_settings.antialias == AA_FXAA ? "FXAA" : "Off"});
    if (g_settings.lsfg) {
        if (g_settings.fg_engine == FG_S2NFG) snprintf(v, sizeof v, "S2NFG");
        else snprintf(v, sizeof v, "LSFG %dx", g_settings.lsfg_mult);
    } else snprintf(v, sizeof v, "Off");
    g_used.push_back({"Frame generation", v});
    const std::pair<const char *, bool> fx[] = {{"Shadows", g_settings.shadows}, {"Bloom", g_settings.bloom}, {"Depth of field", g_settings.depth_of_field},
        {"Ambient occlusion", g_settings.ambient_occlusion}, {"Lamp and torch light", g_settings.local_lights}, {"Light shafts", g_settings.light_shafts}, {"Grass", g_settings.grass}};
    for (const auto &f : fx) if (!f.second) g_off.push_back(f.first);
    g_used.push_back({"Game code", g_settings.native_code ? "Native (experimental)" : "Recompiled"});
}

// ------------------------------------------------------------------ the rows on the Video page
void benchmark_rows(bool in_game) {
    const char *no = benchmark_unavailable();
    if (!no && !in_game && !launcher_files_ready()) no = "Set up the game files first.";
    if (no) opt_disable_next();
    if (opt_button("Benchmark", no ? no :
                   "Measures how the game runs on this device with your settings as they are now: three places of Hyrule, "
                   "about 5 minutes, your controls off meanwhile. A report follows, with the frame rate, the 1% low, the frame "
                   "times and the temperatures. It plays a save made for it: yours isn't touched.", "Start") && !no)
        ImGui::OpenPopup("##bench_start");
    if (ui::confirm("##bench_start", "Start the benchmark?",
                    in_game ? "The game restarts for it: progress since your last save is lost. For results you can compare, start with a "
                              "cool phone, off the charger, and leave it alone until the report."
                            : "For results you can compare, start with a cool phone, off the charger, and leave it alone until the report.",
                    "Start", in_game) == 1) {
        settings_save();
        take_settings();
        benchmark_start();  // (on the start screen: it plays, ui/launcher.mm)
        if (in_game) rt_request_reboot(1), menu_request_close();
    }
    const BenchReport *r = benchmark_report();
    if (r->status == BENCH_NONE || !r->ok) return;
    char d[160];
    snprintf(d, sizeof d, tr("%.1f fps on average, %.1f the 1%% low."), r->all.fps, r->all.low1);
    if (opt_button("Last benchmark", d, "Show")) benchmark_page_open();
}

// ------------------------------------------------------------------ the report
void benchmark_page_open(void) { g_open = true, g_open_at = -1; }
bool benchmark_page_shown(void) { return g_open; }

static std::string num(double v, const char *fmt, bool known = true) {
    char s[32];
    if (!known || !isfinite(v)) return "--";
    snprintf(s, sizeof s, fmt, v);
    return s;
}
static std::string from_to(float a, float b) {
    return a > 0 && b > 0 ? num(a, "%.0f") + " \xe2\x80\x93 " + num(b, "%.0f") + " \xc2\xb0" "C" : "--";
}

struct Metric { const char *label; std::string (*value)(const BenchPlace &p); };
static const Metric RATE[] = {
    {"Average", [](const BenchPlace &p) { return num(p.fps, "%.1f"); }},
    {"Highest second", [](const BenchPlace &p) { return num(p.fps_max, "%.1f"); }},
    {"Lowest second", [](const BenchPlace &p) { return num(p.fps_min, "%.1f"); }},
    {"1% Low", [](const BenchPlace &p) { return num(p.low1, "%.1f"); }},
    {"0.1% Low", [](const BenchPlace &p) { return num(p.low01, "%.1f"); }},
};
static const Metric SHOWN = {"On the screen, with generated frames", [](const BenchPlace &p) { return num(p.shown, "%.1f", p.shown > 0); }};
static const Metric TIME[] = {
    {"Half of the frames under", [](const BenchPlace &p) { return num(p.p50, "%.1f ms"); }},
    {"95% of the frames under", [](const BenchPlace &p) { return num(p.p95, "%.1f ms"); }},
    {"99% of the frames under", [](const BenchPlace &p) { return num(p.p99, "%.1f ms"); }},
    {"GPU work a frame", [](const BenchPlace &p) { return num(p.gpu, "%.1f ms", p.gpu >= 0); }},
    {"CPU work a frame", [](const BenchPlace &p) { return num(p.cpu, "%.1f ms", p.cpu >= 0); }},
    {"Stutters (twice the usual frame time)", [](const BenchPlace &p) { return num(p.stutters, "%.0f"); }},
    {"Shaders prepared meanwhile", [](const BenchPlace &p) { return num(p.compiles, "%.0f"); }},
};
static const Metric HEAT[] = {
    {"Processor, start and highest", [](const BenchPlace &p) { return from_to(p.soc_start, p.soc_max); }},
    {"Battery, start and highest", [](const BenchPlace &p) { return from_to(p.batt_start, p.batt_max); }},
    {"Android's thermal state (0 to 6)", [](const BenchPlace &p) { return num(p.thermal_max, "%.0f", p.thermal_max >= 0); }},
    {"Power, screen included", [](const BenchPlace &p) { return num(p.watts, "%.1f W", p.watts >= 0); }},
};

// A panel with the metrics down and the places across, the whole run first
static void table(const char *title, const BenchReport &r, const std::vector<Metric> &rows) {
    opt_section(title);
    opt_group_end();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, px = 18 * k, py = 11 * k, gap = 10 * k;
    int ncol = 1 + r.n;
    float label = fminf((w - 2 * px) * 0.36f, 300 * k), cw = (w - 2 * px - label) / ncol, y = a.y;
    auto cell = [&](int c, float top, Font f, ImU32 color, const char *t) {  // (right-aligned; a long title wraps)
        float x1 = a.x + px + label + cw * (c + 1), tw = text_size(f, t).x;
        if (tw <= cw - gap) return text(dl, f, ImVec2(x1 - tw, top), color, t);
        return text(dl, f, ImVec2(x1 - cw + gap, top), color, t, cw - gap);
    };
    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);
    float h = cell(0, y + py, F_HELP, col::gold_text, tr("Whole run"));
    for (int i = 0; i < r.n; i++) h = fmaxf(h, cell(1 + i, y + py, F_HELP, col::text_secondary, tr(r.place[i].title)));
    y += h + 2 * py;
    for (const Metric &m : rows) {
        dl->AddLine(ImVec2(a.x + px, y), ImVec2(a.x + w - px, y), col::row_divider, fmaxf(1, k));
        h = text(dl, F_VALUE, ImVec2(a.x + px, y + py), col::text_primary, tr(m.label), label - gap);
        h = fmaxf(h, cell(0, y + py, F_VALUE, col::gold_text, m.value(r.all).c_str()));
        for (int i = 0; i < r.n; i++)
            h = fmaxf(h, cell(1 + i, y + py, F_VALUE, col::choice_text, r.place[i].ok ? m.value(r.place[i]).c_str() : "--"));
        y += h + 2 * py;
    }
    dl->ChannelsSetCurrent(0);
    dl->AddRectFilled(a, ImVec2(a.x + w, y), col::panel_fill, 16 * k);
    dl->AddRect(a, ImVec2(a.x + w, y), col::panel_border, 16 * k, 0, fmaxf(1, k));
    dl->ChannelsMerge();
    ImGui::Dummy(ImVec2(w, y - a.y));
}

// The run in four numbers
static void tiles(const BenchPlace &p) {
    const std::pair<const char *, std::string> t[] = {{"Average", num(p.fps, "%.1f") + " fps"}, {"1% Low", num(p.low1, "%.1f") + " fps"},
        {"Lowest second", num(p.fps_min, "%.1f") + " fps"}, {"Battery, highest", num(p.batt_max, "%.0f \xc2\xb0" "C", p.batt_max > 0)}};
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, gap = 12 * k, tw = (w - 3 * gap) / 4, pad = 14 * k;
    float h = 2 * pad + size(F_HELP) + 6 * k + size(F_TITLE);
    for (int i = 0; i < 4; i++) {
        ImVec2 p0(a.x + i * (tw + gap), a.y), p1(p0.x + tw, a.y + h);
        dl->AddRectFilled(p0, p1, i ? col::panel_fill : col::notice_fill, 14 * k);
        dl->AddRect(p0, p1, i ? col::panel_border : col::notice_border, 14 * k, 0, fmaxf(1, k));
        dl->PushClipRect(p0, p1, true);
        text(dl, F_HELP, ImVec2(p0.x + pad, p0.y + pad), col::text_secondary, tr(t[i].first));
        text(dl, F_TITLE, ImVec2(p0.x + pad, p0.y + pad + size(F_HELP) + 6 * k), i ? col::text_primary : col::gold_text, t[i].second.c_str());
        dl->PopClipRect();
    }
    ImGui::Dummy(ImVec2(w, h + 14 * k));
}

// For a message or an issue: plain text, in English
static std::string as_text(const BenchReport &r) {
    char s[512], model[PROP_VALUE_MAX] = "", os[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.build.version.release", os);
    std::string o = "BOTWRecompAndroid " + std::string(launcher_app_version()) + " benchmark, game 1.9.0\n";
    o += std::string(model) + ", Android " + os + ", " + vk_gpu_desc() + ", " + vk_driver_desc() + "\n";
    for (size_t i = 0; i < g_used.size(); i++) o += (i ? ", " : "") + g_used[i].first + ": " + g_used[i].second;
    for (size_t i = 0; i < g_off.size(); i++) o += (i ? ", " : ", Effects turned off: ") + std::string(g_off[i]);
    if (!g_used.empty()) o += "\n";
    if (r.ok < r.of) snprintf(s, sizeof s, "%d of %d places measured\n", r.ok, r.of), o += s;
    for (int i = -1; i < r.n; i++) {
        const BenchPlace &p = i < 0 ? r.all : r.place[i];
        const char *name = i < 0 ? "Whole run" : p.title;
        if (!p.ok) { o += std::string(name) + ": not measured (" + p.why + ")\n"; continue; }
        snprintf(s, sizeof s, "%s: %.1f fps, 1%% low %.1f, 0.1%% low %.1f, second by second %.1f to %.1f, frame p50/p95/p99 %.1f/%.1f/%.1f ms, "
                 "GPU %s, CPU %s, %d stutters (over twice p50), %d shaders, SoC %s, battery %s, thermal %d%s%s\n", name, p.fps, p.low1, p.low01, p.fps_min, p.fps_max,
                 p.p50, p.p95, p.p99, num(p.gpu, "%.1f ms", p.gpu >= 0).c_str(), num(p.cpu, "%.1f ms", p.cpu >= 0).c_str(), p.stutters, p.compiles,
                 from_to(p.soc_start, p.soc_max).c_str(), from_to(p.batt_start, p.batt_max).c_str(), p.thermal_max,
                 p.watts >= 0 ? (", " + num(p.watts, "%.1f W")).c_str() : "", p.shown > 0 ? (", " + num(p.shown, "%.1f") + " fps shown").c_str() : "");
        o += s;
    }
    return o;
}

bool benchmark_page(float scale, bool in_game) {
    int now = ImGui::GetFrameCount();  // (the start screen and the game count their own)
    if (g_open_at >= 0 && now != g_open_at && now != g_open_at + 1) g_open = false;
    if (!g_open) return false;
    g_open_at = now;
    const BenchReport &r = *benchmark_report();
    char sub[200], line[600];
    if (r.ok < r.of) snprintf(sub, sizeof sub, tr(r.status == BENCH_STOPPED ? "Stopped: %d of %d places measured." : "%d of %d places measured."), r.ok, r.of);
    else snprintf(sub, sizeof sub, tr("%d places measured in %d min %02d s."), r.ok, (int)r.took_s / 60, (int)r.took_s % 60);
    opt_begin("##bench", scale);
    opt_page("Benchmark", sub);
    bool back = false;
    if (r.ok) {
        const BenchPlace &p = r.all;
        tiles(p);
        if (p.limit > 0 && p.fps >= 0.97 * p.limit) {
            snprintf(line, sizeof line, tr("The game stayed at your limit of %d fps: the device may do more. To see how much, choose a higher Frame rate and run it again."), p.limit);
            ui::notice(line);
        }
        if (p.compiles >= 20) {
            snprintf(line, sizeof line, tr("%d shaders were prepared while it measured, and that makes the game stutter. They are kept: run it again for the numbers you'll have from now on."), p.compiles);
            ui::notice(line);
        }
        if (r.plugged) ui::notice("The phone was charging: it runs hotter, and the power it uses can't be read.");
    }
    for (int i = 0; i < r.n; i++) {
        if (r.place[i].ok) continue;
        snprintf(line, sizeof line, tr("%s couldn't be measured: %s"), tr(r.place[i].title), r.place[i].why);
        ui::notice(line, true);
    }
    if (r.status == BENCH_FAILED) {
        snprintf(line, sizeof line, tr("The benchmark couldn't run: %s"), r.why);
        ui::notice(line, true);
    }
    if (r.ok) {
        ui::actions_begin();
        ui::actions_next("Copy result", ui::B_PRIMARY, ui::I_COPY);
        if (ui::button("Copy result", ui::B_PRIMARY, ui::I_COPY)) SDL_SetClipboardText(as_text(r).c_str()), ui::toast("Copied.");
        ui::actions_next("Back to Video", ui::B_SECONDARY);
        back |= ui::button("Back to Video", ui::B_SECONDARY);
        ui::actions_end();
        ImGui::Dummy(ImVec2(0, 14 * k));
        std::vector<Metric> rate(RATE, RATE + IM_ARRAYSIZE(RATE));
        if (r.all.shown > 0) rate.push_back(SHOWN);
        table("Frames a second", r, rate);
        table("Frame times", r, std::vector<Metric>(TIME, TIME + IM_ARRAYSIZE(TIME)));
        table("Heat and power", r, std::vector<Metric>(HEAT, HEAT + IM_ARRAYSIZE(HEAT)));
    }
    if (!g_used.empty()) {
        opt_section("Settings used");
        for (const auto &u : g_used) opt_info(u.first.c_str(), u.second.c_str());
        std::string off;
        for (const char *f : g_off) off += (off.empty() ? "" : ", ") + std::string(tr(f));
        if (!off.empty()) opt_info("Effects turned off", off.c_str());
        opt_info("GPU", vk_gpu_desc());
        opt_info("Graphics driver", vk_driver_desc());
        opt_group_end();
    }
    ui::actions_begin();
    ImGui::PushID("end");
    ui::actions_next("Back to Video", ui::B_SECONDARY);
    back |= ui::button("Back to Video", ui::B_SECONDARY);
    ImGui::PopID();
    ui::actions_end();
    opt_end();
    (void)in_game;
    if (back) g_open = false;
    return true;
}

// The start screen, just back from a run: true to open Settings > Video
bool benchmark_returned(void) {
    static int seen;
    const BenchReport *r = benchmark_report();
    if (r->id == seen) return false;
    seen = r->id;
    if (r->ok || r->status == BENCH_FAILED || r->n) benchmark_page_open();
    else ui::toast("Benchmark stopped.");
    return true;
}

// ------------------------------------------------------------------ over the game while it runs
static double g_back_at = -10;  // the back button, B or Esc pressed once: again within 4 s stops it

void benchmark_back_pressed(void) {
    double now = SDL_GetTicks() / 1000.0;
    if (now - g_back_at < 4) g_back_at = -10, benchmark_stop();
    else g_back_at = now;
}

void benchmark_overlay_draw(void) {
    benchmark_image_shown();
    BenchProgress p;
    benchmark_progress(&p);
    ImGuiIO &io = ImGui::GetIO();
    ui::frame_begin(io.DisplaySize.y);
    ImVec4 in = ui::insets();
    char at[24], step[96];
    snprintf(at, sizeof at, "%d / %d", p.at, p.of);
    if (p.left_s >= 0) snprintf(step, sizeof step, tr("Measuring: %d s left"), p.left_s);
    else snprintf(step, sizeof step, "%s", tr(p.step));
    bool again = SDL_GetTicks() / 1000.0 - g_back_at < 4;
    if (again) snprintf(step, sizeof step, "%s", tr("Press again to stop"));
    const char *title = p.of ? tr(p.title) : tr("Benchmark");
    ImVec2 bs = ui::button_size("Stop", ui::B_DANGER, ui::I_CLOSE);
    float px = 18 * k, gap = 16 * k, h = bs.y + 16 * k;
    float tw = fmaxf(ui::text_size(F_BUTTON, title).x, 220 * k), aw = ui::text_size(F_VALUE, at).x;  // (it stays put as the seconds go)
    tw = fmaxf(tw, ui::text_size(F_HELP, step).x);
    ImVec2 size(px + aw + gap + tw + gap + bs.x + 8 * k, h);
    ImVec2 pos(in.x + (io.DisplaySize.x - in.x - in.z - size.x) * 0.5f, io.DisplaySize.y - in.w - size.y - 14 * k);
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##bench_strip", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar(2);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 e(pos.x + size.x, pos.y + size.y);
    dl->AddRectFilled(pos, e, ui::alpha(col::modal_fill, 0.86f), 16 * k);
    dl->AddRect(pos, e, col::modal_border, 16 * k, 0, fmaxf(1, k));
    ui::text(dl, F_VALUE, ImVec2(pos.x + px, pos.y + (h - ui::size(F_VALUE)) * 0.5f), col::gold_text, at);
    float x = pos.x + px + aw + gap, ty = pos.y + (h - ui::size(F_BUTTON) - 3 * k - ui::size(F_HELP)) * 0.5f;
    ui::text(dl, F_BUTTON, ImVec2(x, ty), col::text_primary, title);
    ui::text(dl, F_HELP, ImVec2(x, ty + ui::size(F_BUTTON) + 3 * k), again ? col::danger_text : col::text_secondary, step);
    ImGui::SetCursorScreenPos(ImVec2(e.x - bs.x - 8 * k, pos.y + (h - bs.y) * 0.5f));
    if (ui::button("Stop", ui::B_DANGER, ui::I_CLOSE)) benchmark_stop();
    ImGui::End();
}
#endif
