#include "settings.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "input_bind.h"
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <sys/system_properties.h>
#endif

#define SETTINGS_FILE settings_file()

// LARECOMP_SETTINGS=<path>: another settings file (test runs never touch the player's larecomp.ini)
const char *settings_file(void) {
    const char *e = getenv("LARECOMP_SETTINGS");
    if (e && *e) return e;
    static int moved;  // (the project's former name: the player's settings carry over, once)
    if (!moved) {
        moved = 1;
        FILE *f = fopen("botwrecompandroid.ini", "rb");
        if (f) fclose(f);
        else rename("botwrecomp.ini", "botwrecompandroid.ini");
    }
    return "botwrecompandroid.ini";
}

Settings g_settings = {
    .aspect = ASPECT_UNLOCKED,
    .center_world_map = false,
    .fullscreen = false,
    .color_saturation = 1.0f, .color_contrast = 1.0f, .color_brightness = 1.0f,
    .volume = 1.0f,
    .music_volume = 100,
    .effects_volume = 100,
    .hdr_paper_white = 140,
    .hdr_paper_white_auto = false,
    .hdr_peak_nits = 1000,
    .no_game_fxaa = false,
    .sgsr_edge_aa = false,
    .sgsr_sharpness = 115,
    .aniso_override = ANISO_DEFAULT,
    .hdr_mode = HDR_OFF,
    .audio_channels = AUDIO_CH_STEREO,
    .reverb = true,
    .movie_audio = true,
    .motion = true,
    .pad_gyro_axes_rev = PAD_GYRO_AXES_REV,
    .shadows = true,
    .bloom = true,
    .depth_of_field = true,
    .ambient_occlusion = true,
    .local_lights = true,
    .light_shafts = true,
    .grass = true,
    .dyn_min = 50,
    .shadow_scale = 1,
    .ssao_res = 0,
    .lod_bias_ultra = false,
    .coop_port = 47000,
    .coop_enemyhp = 50,
#ifdef __ANDROID__
    .show_fps = true,  // (the performance overlay, ui/perf_overlay.mm: on until turned off in the menu)
    .touch_controls = true,
    .overlay_pos = {-1, -1},
    .overlay_scale = 75,
    .vibration = 100,
    .overlay_opacity = 100,
    .overlay_bg = 100,
    .overlay_items = OVERLAY_ALL,
    .touch_pos = {{-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
                  {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}},
    .touch_scheme = 1,
    .touch_pos2 = {{-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
                   {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
                   {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}},
    .touch_scale = 1.0f,
    .touch_opacity = 1.0f,
    .touch_drag_sens = 1.0f,
    .touch_cam_direct = true,
    .touch_cam_sens = 1.0f,
    .touch_cam_sens_y = 0.75f,
    .touch_cam_aim = 0.7f,
    .touch_aim_sens = 1.0f,
    .touch_talk = true,
    .touch_minimap_top = true,
    .lsfg_mult = 2,
    .lsfg_flow = 75,
    .gpu_heap = -1,
    .low_ram = -1,
    .inplace_reads = -1,
    .turnip_lrz = -1,
    .present_fifo = -1,
    .dyn_render = -1,
    .depth16 = -1,
    .event_fps_unlock = false,  // (some events count frames: hle/framepace.c in_event)
    .fps_mode = 1,  // (30: the game's own choice dropped the overworld to 20, where the GPU's clocks settled low)
    .gpu_floor = 0,  // (vulkan/gpu_floor.c: off - the GPU clock dominates the watts)
    .thermal_cap = true,  // (hle/framepace.c: 60 / 45 fps drop to 30 while the phone is too hot)
    .res_mode = 1,  // (1x: the Switch's 900p scene, the HUD at the screen's resolution - Match display drew the scene at
                    // 2560x1440 on the POCO F7 Ultra: 22 fps)
#else
    .show_fps = false,
#endif
#ifdef __ANDROID__
    .upscaler = UPSCALE_SGSR1,  // (one pass: ~1 ms on the Adreno 830 to 2560x1440, FSR 1's two ~2.7 ms; 40 fps against 38)
    .native_code = false,       // (an experiment: runtime/native.c)
    .pipe_prewarm = false,      // (an experiment: vulkan/pipeline_prewarm.inc)
    .core_turns = false,        // (an experiment for #401: kernel.c core0_init)
    .sync_lag = true,           // (a few more fps; the CPU's reads of GPU results a frame old: nvn/objects.c nvnSyncWait)
    .late_input_latch = false,  // (adaptive pre-poll wait inside idle 40 FPS headroom; opt-in)
    .out_lines = OUT_AUTO,      // (POCO F7 Ultra, 3200x1440, 1.8.2's Great Plateau: GPU 22.8 ms a frame at the screen's,
                                // 18.6 at 1080 lines with a larger scene - the final image's passes over 2.2x the pixels)
    .scale_filter = SCALE_FILTER_BILINEAR,  // (the present's bilinear sampling, as it always was)
#else
    .upscaler = UPSCALE_SHARP,  // (MetalFX on macOS, AMD FSR 1 on Windows)
#endif
};

// The game's own text languages: its RomFS carries these per region (regionUS/USen|USes|USfr, regionEU/EUen|EUes|...,
// regionJP/JPja, regionKR/KRko, regionTW/TWzh, regionCN/CNzh), and the game picks one from the system language it
// reads back (runtime/services/am.c), exactly as it does on the console. Codes as the Switch reports them.
// Brazilian Portuguese (regionUS/USpt, Pack/Bootup_USpt.pack) came with the game's v1.8.2 (runtime/language.c in
// SavageWindRecomp); the older versions are told English instead.
// Chinese is zh-Hans / zh-Hant, as GetDesiredLanguage answers since system 4.0 (and Eden): the older zh-CN / zh-TW
// gave Japanese text (issue #15).
// "es" / "fr" give Spain's and France's text (regionEU); Latin America's Spanish and Canada's French are the region US
// ones (Pack/Bootup_USes.pack, Bootup_USfr.pack, in every version), told as es-419 / fr-CA (issue #128).
const char *const g_language_codes[N_LANGUAGES] = {"auto", "ja", "en-US", "es", "fr", "de", "it", "nl", "ru", "ko",
                                                   "zh-Hans", "zh-Hant", "pt-BR", "es-419", "fr-CA"};
const char *const g_language_names[N_LANGUAGES] = {"Auto", "Japanese", "English", "Spanish", "French", "German",
                                                   "Italian", "Dutch", "Russian", "Korean", "Chinese (Simplified)",
                                                   "Chinese (Traditional)", "Portuguese (Brazil)",
                                                   "Spanish (Latin America)", "French (Canada)"};

// The app's own menus (ui/i18n.mm): the game's Language when one is chosen - one setting for both, read once (the menus
// change when the app starts again) - else the phone's first preferred language, which is the app's own when Android
// 13+ has one set for it (res/xml/locales_config.xml)
const char *settings_menu_language(void) {
#ifdef __ANDROID__
    static const char *lang;
    if (!lang) {
        char l[16] = "", country[16] = "";
        const char *e = getenv("LARECOMP_HOST_LANG");
        int chosen = g_settings.language;
        if (!(e && *e) && chosen > LANG_AUTO && chosen < N_LANGUAGES) {
            static const char *const menu[N_LANGUAGES] = {"en", "ja", "en", "es", "fr", "de", "it", "nl", "ru", "ko",
                                                          "zh-Hans", "zh-Hant", "pt", "es", "fr"};  // (g_language_codes' order)
            return lang = menu[chosen];
        }
        if (e && *e) {
            snprintf(l, sizeof l, "%s", e);
            char *dash = strchr(l, '-');
            if (dash) snprintf(country, sizeof country, "%s", dash + 1), *dash = 0;
        } else {  // (the phone's first preferred language, through SDL)
            int n = 0;
            SDL_Locale **loc = SDL_GetPreferredLocales(&n);
            if (loc && n > 0 && loc[0]->language) {
                snprintf(l, sizeof l, "%s", loc[0]->language);
                if (loc[0]->country) snprintf(country, sizeof country, "%s", loc[0]->country);
            }
            SDL_free(loc);
        }
        static const char *const own[] = {"pt", "es", "fr", "de", "it", "nl", "ru", "ja", "ko"};
        lang = "en";
        for (size_t i = 0; i < sizeof own / sizeof *own; i++)
            if (!strcmp(l, own[i])) lang = own[i];
        if (!strcmp(l, "zh"))  // (Taiwan, Hong Kong, Macau: traditional characters)
            lang = !strcmp(country, "TW") || !strcmp(country, "HK") || !strcmp(country, "MO") || !strcmp(country, "Hant")
                       ? "zh-Hant" : "zh-Hans";
    }
    return lang;
#else
    return "en";
#endif
}

bool settings_host_portuguese(void) { return !strcmp(settings_menu_language(), "pt"); }

// LANG_AUTO: the host's own language (LANG=es_ES.UTF-8 -> es), en-US when it is none of the game's. Linux only:
// macOS / Windows apps get no locale variables from the system, so Auto is English there (pick one in settings).
static const char *host_language(void) {
#ifndef __linux__
    return "en-US";
#endif
#ifdef __ANDROID__
    // (Android: no locale variables. The app's preferred language first - the phone's, or the app's own one set in
    // Android 13+'s per-app languages - then the system's as a property, "pt-BR", "es-US", "zh-Hant-TW")
    static char prop[PROP_VALUE_MAX];
    if (!prop[0]) {
        int n = 0;
        SDL_Locale **loc = SDL_GetPreferredLocales(&n);
        if (loc && n > 0 && loc[0]->language)
            snprintf(prop, sizeof prop, "%s%s%s", loc[0]->language, loc[0]->country ? "-" : "",
                     loc[0]->country ? loc[0]->country : "");
        SDL_free(loc);
    }
    if (!prop[0] && __system_property_get("persist.sys.locale", prop) <= 0) __system_property_get("ro.product.locale", prop);
    const char *e = prop;
#else
    const char *e = getenv("LC_ALL");
#endif
#ifndef __ANDROID__
    if (!e || !*e) e = getenv("LC_MESSAGES");
    if (!e || !*e) e = getenv("LANG");
#endif
    if (!e || !*e || !strcmp(e, "C") || !strcmp(e, "POSIX")) return "en-US";
    char l[8] = {0};
    size_t n = 0;
    for (const char *p = e; *p && *p != '.' && *p != '@' && *p != '_' && *p != '-' && n < sizeof l - 1; p++) l[n++] = *p;
    // (the country after the language: "es-MX", "es_AR.UTF-8", "es-419")
    char country[8] = {0};
    const char *sep = e + n;
    if (*sep == '_' || *sep == '-')
        for (size_t k = 0; sep[k + 1] && sep[k + 1] != '.' && sep[k + 1] != '@' && sep[k + 1] != '-' && k < sizeof country - 1; k++)
            country[k] = sep[k + 1];
    if (!strcmp(l, "es")) return country[0] && strcmp(country, "ES") ? "es-419" : "es";  // (Spain's, else the Americas')
    if (!strcmp(l, "fr")) return !strcmp(country, "CA") ? "fr-CA" : "fr";
    static const struct { const char *loc, *code; } map[] = {{"ja", "ja"}, {"ko", "ko"}, {"ru", "ru"}, {"nl", "nl"},
                                                             {"de", "de"}, {"it", "it"}};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (!strcmp(l, map[i].loc)) return map[i].code;
    if (!strcmp(l, "zh"))  // (TW / HK, Hant: traditional)
        return strstr(e, "TW") || strstr(e, "HK") || strstr(e, "Hant") ? "zh-Hant" : "zh-Hans";
    if (!strcmp(l, "pt")) return "pt-BR";  // (the only Portuguese the game has)
    return "en-US";
}

const char *settings_language(void) {
    int i = g_settings.language;
    const char *code = i > LANG_AUTO && i < N_LANGUAGES ? g_language_codes[i] : host_language();
    extern int g_game_version;
    if (!strcmp(code, "pt-BR") && g_game_version && g_game_version < 182) return "en-US";  // (no Portuguese before 1.8.2)
    return code;
}

const char *settings_language_name(void) {
    const char *c = settings_language();
    for (int i = 0; i < N_LANGUAGES; i++)
        if (!strcmp(c, g_language_codes[i])) return g_language_names[i];
    return "English";
}

static int d_hdr_default(void) {
    return HDR_OFF;
}

static int d_audio_channels_default(void) {
#ifdef __ANDROID__
    char chars[PROP_VALUE_MAX] = {0}, model[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.build.characteristics", chars);
    __system_property_get("ro.product.model", model);
    if (strstr(chars, "tablet") || !strncmp(model, "SM-X", 4) || !strncmp(model, "SM-T", 4))
        return AUDIO_CH_51;
    return AUDIO_CH_STEREO;
#else
    return AUDIO_CH_STEREO;
#endif
}

static pthread_mutex_t g_settings_lock = PTHREAD_MUTEX_INITIALIZER;
static Settings g_defaults;  // (the defaults above, kept before the file overrides them: settings_reset_defaults)
static bool g_have_defaults;

void settings_reset_defaults(void) {
    pthread_mutex_lock(&g_settings_lock);
    if (!g_have_defaults) {
        pthread_mutex_unlock(&g_settings_lock);
        return;
    }
    const Settings *d = &g_defaults;
    g_settings.aspect = d->aspect;
    g_settings.center_world_map = d->center_world_map;
    g_settings.fullscreen = d->fullscreen;
    g_settings.res_mode = d->res_mode;
    g_settings.upscaler = d->upscaler;
    g_settings.out_lines = d->out_lines;
    g_settings.out_display = d->out_display;
    g_settings.scale_filter = d->scale_filter;
    g_settings.antialias = d->antialias;
    g_settings.color_saturation = d->color_saturation;
    g_settings.color_contrast = d->color_contrast;
    g_settings.color_brightness = d->color_brightness;
    g_settings.hdr_mode = d->hdr_mode;
    g_settings.hdr_paper_white = d->hdr_paper_white;
    g_settings.hdr_paper_white_auto = d->hdr_paper_white_auto;
    g_settings.hdr_peak_nits = d->hdr_peak_nits;
    g_settings.no_game_fxaa = d->no_game_fxaa;
    g_settings.sgsr_edge_aa = d->sgsr_edge_aa;
    g_settings.sgsr_sharpness = d->sgsr_sharpness;
    g_settings.aniso_override = d->aniso_override;
    g_settings.shadow_scale = d->shadow_scale;
    g_settings.ssao_res = d->ssao_res;
    g_settings.lod_bias_ultra = d->lod_bias_ultra;
    g_settings.shadows = d->shadows;
    g_settings.bloom = d->bloom;
    g_settings.depth_of_field = d->depth_of_field;
    g_settings.ambient_occlusion = d->ambient_occlusion;
    g_settings.local_lights = d->local_lights;
    g_settings.light_shafts = d->light_shafts;
    g_settings.grass = d->grass;
    g_settings.dyn_min = d->dyn_min;
    g_settings.volume = d->volume;
    g_settings.music_volume = d->music_volume;
    g_settings.effects_volume = d->effects_volume;
    g_settings.audio_channels = d->audio_channels;
    g_settings.reverb = d->reverb;
    g_settings.movie_audio = d->movie_audio;
    g_settings.show_fps = d->show_fps;
    g_settings.motion = d->motion;
    g_settings.motion_source = d->motion_source;
    g_settings.motion_flat = d->motion_flat;
    g_settings.pad_gyro_axes = d->pad_gyro_axes;
    g_settings.pad_gyro_axes_rev = d->pad_gyro_axes_rev;
    g_settings.lsfg = d->lsfg;
    g_settings.lsfg_mult = d->lsfg_mult;
    g_settings.lsfg_flow = d->lsfg_flow;
    g_settings.fg_engine = d->fg_engine;
#ifdef __ANDROID__
    g_settings.touch_controls = d->touch_controls;
    g_settings.overlay_style = d->overlay_style;
    g_settings.overlay_scale = d->overlay_scale;
    g_settings.overlay_opacity = d->overlay_opacity;
    g_settings.overlay_bg = d->overlay_bg;
    g_settings.overlay_fps_color = d->overlay_fps_color;
    g_settings.overlay_items = d->overlay_items;
    g_settings.fps_mode = d->fps_mode;
    g_settings.event_fps_unlock = d->event_fps_unlock;
    g_settings.thermal_cap = d->thermal_cap;
    g_settings.gpu_floor = d->gpu_floor;
    g_settings.shader_int32 = d->shader_int32;
    g_settings.sync_lag = d->sync_lag;
    g_settings.late_input_latch = d->late_input_latch;
    g_settings.low_ram = d->low_ram;
    g_settings.native_code = d->native_code;
    g_settings.pipe_prewarm = d->pipe_prewarm;
    g_settings.core_turns = d->core_turns;
    g_settings.files_in_place = d->files_in_place;
#endif
    pthread_mutex_unlock(&g_settings_lock);
}

void settings_load(void) {
    static bool loaded;
    if (!g_have_defaults) {
        g_settings.audio_channels = d_audio_channels_default();
        g_defaults = g_settings, g_have_defaults = true;
    }
    if (loaded) return;
    loaded = true;
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
#ifdef __ANDROID__
    char line[1200];  // (touch_layout: 24 numbers; mods_order)
#else
    char line[256];
#endif
    bool tip_key = false, aspect_key = false, output_key = false, pad_gyro_axes_rev_key = false;
    while (fgets(line, sizeof line, f)) {
        char key[64];
#ifdef __ANDROID__
        char val[1024] = "";  // (a key with nothing after "=": mods_off when every mod is on)
        if (sscanf(line, " %63[^= ] = %1023[^\r\n]", key, val) < 1) continue; val[strcspn(val, "\r\n")] = 0;
#else
        char val[128] = "";
        if (sscanf(line, " %63[^= ] = %127[^\r\n]", key, val) < 1) continue; val[strcspn(val, "\r\n")] = 0;
#endif
        if (!strcmp(key, "aspect")) g_settings.aspect = !strcmp(val, "original") ? ASPECT_ORIGINAL : ASPECT_UNLOCKED;
        else if (!strcmp(key, "center_world_map")) g_settings.center_world_map = atoi(val) != 0, LOG("[settings] center_world_map = '%s' read\n", val);
        else if (!strcmp(key, "fullscreen")) g_settings.fullscreen = atoi(val) != 0;
        else if (!strcmp(key, "color_saturation")) g_settings.color_saturation = (float)atof(val);
        else if (!strcmp(key, "color_contrast")) g_settings.color_contrast = (float)atof(val);
        else if (!strcmp(key, "color_brightness")) g_settings.color_brightness = (float)atof(val);
        else if (!strcmp(key, "volume")) g_settings.volume = (float)atof(val);
        else if (!strcmp(key, "music_volume")) g_settings.music_volume = atoi(val);
        else if (!strcmp(key, "effects_volume")) g_settings.effects_volume = atoi(val);
        else if (!strcmp(key, "reverb")) g_settings.reverb = atoi(val) != 0;
        else if (!strcmp(key, "movie_audio")) g_settings.movie_audio = atoi(val) != 0;
        else if (!strcmp(key, "show_fps")) g_settings.show_fps = atoi(val) != 0;
        else if (!strcmp(key, "motion")) g_settings.motion = atoi(val) != 0;
        else if (!strcmp(key, "motion_source")) g_settings.motion_source = atoi(val) >= 0 && atoi(val) <= 2 ? atoi(val) : 0;
        else if (!strcmp(key, "motion_flat")) g_settings.motion_flat = atoi(val) != 0;
        else if (!strcmp(key, "pad_gyro_axes")) g_settings.pad_gyro_axes = atoi(val) >= 0 && atoi(val) <= 3 ? atoi(val) : 0;
        else if (!strcmp(key, "pad_gyro_axes_rev")) g_settings.pad_gyro_axes_rev = atoi(val), pad_gyro_axes_rev_key = true;
        else if (!strcmp(key, "frame_generation")) g_settings.lsfg = atoi(val) != 0;
        else if (!strcmp(key, "frame_generation_engine")) g_settings.fg_engine = !strcmp(val, "s2nfg") ? FG_S2NFG : FG_LSFG;
        else if (!strcmp(key, "frame_generation_mult")) g_settings.lsfg_mult = atoi(val);
        else if (!strcmp(key, "frame_generation_flow")) g_settings.lsfg_flow = atoi(val);
#ifdef __ANDROID__
        else if (!strcmp(key, "overlay")) g_settings.overlay_style = !strcmp(val, "compact") ? 1 : !strcmp(val, "fps") ? 2 : 0;
        else if (!strcmp(key, "overlay_bg")) g_settings.overlay_bg = atoi(val);
        else if (!strcmp(key, "overlay_fps_color")) g_settings.overlay_fps_color = atoi(val) != 0;
        else if (!strcmp(key, "overlay_pos")) sscanf(val, "%f,%f", &g_settings.overlay_pos[0], &g_settings.overlay_pos[1]);
        else if (!strcmp(key, "overlay_scale")) g_settings.overlay_scale = atoi(val);
        else if (!strcmp(key, "overlay_opacity")) g_settings.overlay_opacity = atoi(val);
        else if (!strcmp(key, "overlay_items")) g_settings.overlay_items = atoi(val);
#endif
#ifdef __ANDROID__
        else if (!strcmp(key, "touch_controls")) g_settings.touch_controls = atoi(val) != 0;
        else if (!strcmp(key, "cutscenes_60")) g_settings.event_fps_unlock = atoi(val) != 0;
        else if (!strcmp(key, "gpu_floor")) g_settings.gpu_floor = atoi(val) < 0 ? 0 : atoi(val) > 2 ? 2 : atoi(val);
        else if (!strcmp(key, "thermal_cap")) g_settings.thermal_cap = atoi(val) != 0;
        else if (!strcmp(key, "frame_rate")) g_settings.fps_mode = !strcmp(val, "30") ? 1 : !strcmp(val, "60") ? 2 : !strcmp(val, "20") ? 3 : (!strcmp(val, "40") || !strcmp(val, "45")) ? 4 : !strcmp(val, "120") ? 5 : 0;
        else if (!strcmp(key, "shader_int32")) g_settings.shader_int32 = atoi(val) != 0;
        else if (!strcmp(key, "sync_lag")) g_settings.sync_lag = atoi(val) != 0;
        else if (!strcmp(key, "late_input_latch")) g_settings.late_input_latch = atoi(val) != 0;
        else if (!strcmp(key, "native_code")) g_settings.native_code = atoi(val) != 0;
        else if (!strcmp(key, "pipe_prewarm")) g_settings.pipe_prewarm = atoi(val) != 0;
        else if (!strcmp(key, "core_turns")) g_settings.core_turns = atoi(val) != 0;
        else if (!strcmp(key, "files_in_place")) g_settings.files_in_place = atoi(val) != 0;
        else if (!strcmp(key, "gpu_heap")) g_settings.gpu_heap = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "low_ram")) g_settings.low_ram = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "inplace_reads")) g_settings.inplace_reads = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "turnip_lrz")) g_settings.turnip_lrz = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "present_fifo")) g_settings.present_fifo = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "dyn_render")) g_settings.dyn_render = !strcmp(val, "auto") ? -1 : atoi(val) != 0;
        else if (!strcmp(key, "depth16"))  // (auto / d16 / d32 / d24: vulkan/textures.c depth16)
            g_settings.depth16 = !strcmp(val, "d16") ? 0 : !strcmp(val, "d32") ? 1 : !strcmp(val, "d24") ? 2 : -1;
        else if (!strcmp(key, "log_file")) g_settings.log_file = atoi(val) != 0;
        else if (!strcmp(key, "gpu_model")) snprintf(g_settings.gpu_model, sizeof g_settings.gpu_model, "%s", val);
        else if (!strcmp(key, "driver_env")) snprintf(g_settings.driver_env, sizeof g_settings.driver_env, "%s", val);
        else if (!strcmp(key, "heap_file")) g_settings.heap_file = atoi(val) != 0;
        else if (!strcmp(key, "touch_scale")) g_settings.touch_scale = (float)atof(val);
        else if (!strcmp(key, "touch_opacity")) g_settings.touch_opacity = (float)atof(val);
        else if (!strcmp(key, "touch_drag_camera")) g_settings.touch_drag_camera = atoi(val) != 0;
        else if (!strcmp(key, "touch_drag_sens")) g_settings.touch_drag_sens = (float)atof(val);
        else if (!strcmp(key, "touch_cam_direct")) g_settings.touch_cam_direct = atoi(val) != 0;
        else if (!strcmp(key, "touch_cam_sens")) g_settings.touch_cam_sens = fminf(fmaxf((float)atof(val), 0.1f), 5);
        else if (!strcmp(key, "touch_cam_aim")) g_settings.touch_cam_aim = fminf(fmaxf((float)atof(val), 0.1f), 5);
        else if (!strcmp(key, "touch_cam_sens_y")) g_settings.touch_cam_sens_y = fminf(fmaxf((float)atof(val), 0.1f), 5);
        else if (!strcmp(key, "stick_deadzone")) g_settings.stick_deadzone = fminf(fmaxf((float)atof(val), 0), 0.4f);
        else if (!strcmp(key, "stick_anti_deadzone")) g_settings.stick_anti_deadzone = fminf(fmaxf((float)atof(val), 0), 0.3f);
        else if (!strcmp(key, "vibration")) g_settings.vibration = atoi(val) < 0 ? 0 : atoi(val) > 100 ? 100 : atoi(val);
        else if (!strcmp(key, "vibration_phone")) g_settings.vibration_phone = atoi(val) != 0;
        else if (!strcmp(key, "touch_sticks_hidden")) g_settings.touch_sticks_hidden = atoi(val) != 0;
        else if (!strcmp(key, "touch_half_areas")) g_settings.touch_half_areas = atoi(val) != 0;
        else if (!strcmp(key, "touch_layout")) {  // x,y per control (a share of the screen; negative: default)
            char *q = val;
            for (int i = 0; i < TOUCH_NCTL * 2 && *q; i++) {
                g_settings.touch_pos[i / 2][i % 2] = strtof(q, &q);
                while (*q == ',' || *q == ' ') q++;
            }
        }
        else if (!strcmp(key, "touch_scheme")) g_settings.touch_scheme = atoi(val);
        else if (!strcmp(key, "touch_aim_sens")) g_settings.touch_aim_sens = (float)atof(val);
        else if (!strcmp(key, "touch_talk")) g_settings.touch_talk = atoi(val) != 0;
        else if (!strcmp(key, "touch_lock_toggle")) g_settings.touch_lock_toggle = atoi(val) != 0;
        else if (!strcmp(key, "touch_run_toggle")) g_settings.touch_run_toggle = atoi(val) != 0;
        else if (!strcmp(key, "touch_auto_run")) g_settings.touch_auto_run = atoi(val) != 0;
        else if (!strcmp(key, "touch_dpad")) g_settings.touch_dpad = atoi(val) != 0;
        else if (!strcmp(key, "touch_hide_events")) g_settings.touch_hide_events = atoi(val) != 0;
        else if (!strcmp(key, "touch_ride")) g_settings.touch_ride = atoi(val) != 0;
        else if (!strcmp(key, "touch_minimap_top")) g_settings.touch_minimap_top = atoi(val) != 0;
        else if (!strcmp(key, "touch_sizes") || !strcmp(key, "touch_icons_sizes")) {  // (a size per control)
            bool two = key[6] == 'i';
            float *s = two ? g_settings.touch_size2 : g_settings.touch_size;
            int n = two ? TOUCH_NCTL2 : TOUCH_NCTL;
            char *q = val;
            for (int i = 0; i < n && *q; i++) {
                s[i] = strtof(q, &q);
                while (*q == ',' || *q == ' ') q++;
            }
        }
        else if (!strcmp(key, "touch_icons_layout")) {  // (the icon layout's: as touch_layout)
            char *q = val;
            for (int i = 0; i < TOUCH_NCTL2 * 2 && *q; i++) {
                g_settings.touch_pos2[i / 2][i % 2] = strtof(q, &q);
                while (*q == ',' || *q == ' ') q++;
            }
        }
#endif
        else if (!strcmp(key, "resolution")) {
            int n = atoi(val);
            g_settings.res_mode = !strcmp(val, "dynamic") ? RES_DYNAMIC : !strcmp(val, "85%") ? RES_Q85 :
                                  (!strcmp(val, "75%") || !strcmp(val, "67%")) ? RES_Q75 :
                                  !strcmp(val, "70%") ? RES_Q70 : !strcmp(val, "68%") ? RES_Q68 : !strcmp(val, "65%") ? RES_Q65 :
                                  !strcmp(val, "50%") ? RES_Q50 : !strcmp(val, "25%") ? RES_Q25 :
                                  (n >= 1 && n <= 4) ? n : n > 4 ? 4 : RES_MATCH;  // (5x-8x were removed)
        }
        else if (!strcmp(key, "upscaler"))  // (metalfx / fsr1: this OS's sharp one)
            g_settings.upscaler = !strcmp(val, "bilinear") ? UPSCALE_BILINEAR
#ifndef __APPLE__
                                : !strcmp(val, "sgsr1") ? UPSCALE_SGSR1
                                : !strcmp(val, "bicubic") ? UPSCALE_BICUBIC
                                : !strcmp(val, "bicubic_sharp") ? UPSCALE_BICUBIC_SHARP
#ifdef __ANDROID__
                                : !strcmp(val, "s2nsr") ? UPSCALE_S2NSR
#endif
#endif
                                : UPSCALE_SHARP;
        else if (!strcmp(key, "output")) {  // ("auto", "screen", or the final image's lines: 1080 / 900 / 720 / 540)
            int n = atoi(val);
            g_settings.out_lines = !strcmp(val, "auto") ? OUT_AUTO : out_lines_ok(n) ? n : 0;
            output_key = true;
        }
        else if (!strcmp(key, "output_scaling")) g_settings.out_display = !strcmp(val, "display");
        else if (!strcmp(key, "scaling_filter"))  // (absent or unknown: bilinear, the present's own before the setting)
            g_settings.scale_filter = !strcmp(val, "nearest") ? SCALE_FILTER_NEAREST : !strcmp(val, "bicubic") ? SCALE_FILTER_BICUBIC
                                    : !strcmp(val, "fsr1") ? SCALE_FILTER_FSR1 : SCALE_FILTER_BILINEAR;
        else if (!strcmp(key, "output_resolution") && !output_key) {  // (0.1.11 and before: "screen" was only the default,
            int n = atoi(val);                                         // written by every save - read as Auto now)
            g_settings.out_lines = n == 1080 || n == 900 || n == 720 || n == 540 ? n : g_defaults.out_lines;
        }
        else if (!strcmp(key, "antialias")) g_settings.antialias = !strcmp(val, "off") ? AA_OFF : !strcmp(val, "fxaa") ? AA_FXAA : AA_SMAA;
        else if (!strcmp(key, "hdr_mode"))
            g_settings.hdr_mode = !strcmp(val, "off") ? HDR_OFF : !strcmp(val, "auto") ? HDR_AUTO
                                : !strcmp(val, "scrgb") ? HDR_SCRGB : !strcmp(val, "hdr10") ? HDR_PQ10 : d_hdr_default();
        else if (!strcmp(key, "hdr_paper_white")) g_settings.hdr_paper_white = atoi(val);
        else if (!strcmp(key, "hdr_paper_white_auto")) g_settings.hdr_paper_white_auto = atoi(val) != 0;
        else if (!strcmp(key, "hdr_peak_nits")) g_settings.hdr_peak_nits = atoi(val);
        else if (!strcmp(key, "no_game_fxaa")) g_settings.no_game_fxaa = atoi(val) != 0;
        else if (!strcmp(key, "sgsr_edge_aa")) g_settings.sgsr_edge_aa = atoi(val) != 0;
        else if (!strcmp(key, "sgsr_sharpness")) g_settings.sgsr_sharpness = atoi(val);
        else if (!strcmp(key, "aniso_override")) {
            int n = atoi(val);
            g_settings.aniso_override = (n == ANISO_4X || n == ANISO_8X || n == ANISO_16X) ? n : ANISO_DEFAULT;
        }
        else if (!strcmp(key, "shadow_scale")) g_settings.shadow_scale = atoi(val) == 2 ? 2 : 1;
        else if (!strcmp(key, "ssao_res")) { int v = atoi(val); g_settings.ssao_res = v < 0 ? 0 : v > 2 ? 2 : v; }
        else if (!strcmp(key, "full_res_ssao")) g_settings.ssao_res = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "lod_bias_ultra")) g_settings.lod_bias_ultra = atoi(val) != 0;
        else if (!strcmp(key, "audio_channels"))
            g_settings.audio_channels = !strcmp(val, "5.1") ? AUDIO_CH_51 : AUDIO_CH_STEREO;
        else if (!strcmp(key, "shadows")) g_settings.shadows = atoi(val) != 0;
        else if (!strcmp(key, "bloom")) g_settings.bloom = atoi(val) != 0;
        else if (!strcmp(key, "depth_of_field")) g_settings.depth_of_field = atoi(val) != 0;
        else if (!strcmp(key, "ambient_occlusion")) g_settings.ambient_occlusion = atoi(val) != 0;
        else if (!strcmp(key, "local_lights")) g_settings.local_lights = atoi(val) != 0;
        else if (!strcmp(key, "light_shafts")) g_settings.light_shafts = atoi(val) != 0;
        else if (!strcmp(key, "grass")) g_settings.grass = atoi(val) != 0;
        else if (!strcmp(key, "dynamic_min")) g_settings.dyn_min = atoi(val) < 50 ? 50 : atoi(val) > 100 ? 100 : atoi(val);
        else if (!strcmp(key, "language")) {  // ("auto" or one of the game's codes; anything else: auto)
            g_settings.language = LANG_AUTO;
            const char *v = !strcmp(val, "zh-CN") ? "zh-Hans" : !strcmp(val, "zh-TW") ? "zh-Hant" : val;  // (saved before #15)
            for (int i = 1; i < N_LANGUAGES; i++)
                if (!strcmp(v, g_language_codes[i])) g_settings.language = i;
        }
        else if (!strcmp(key, "menu_tip_seen")) g_settings.menu_tip_seen = atoi(val) != 0, tip_key = true;
        else if (!strcmp(key, "mods_off")) snprintf(g_settings.mods_off, sizeof g_settings.mods_off, "%s", val);
        else if (!strcmp(key, "coop_enabled")) g_settings.coop_enabled = atoi(val) != 0;
        else if (!strcmp(key, "coop_pc")) g_settings.coop_pc = atoi(val) != 0;
        else if (!strcmp(key, "coop_map_off")) g_settings.coop_map_off = atoi(val) != 0;
        else if (!strcmp(key, "coop_enemyhp")) g_settings.coop_enemyhp = atoi(val) >= 0 && atoi(val) <= 400 ? atoi(val) : 50;
        else if (!strcmp(key, "coop_tint")) g_settings.coop_tint = atoi(val) >= 0 && atoi(val) < 8 ? atoi(val) : 0;
        else if (!strcmp(key, "coop_port")) g_settings.coop_port = atoi(val) >= 1 && atoi(val) <= 65535 ? atoi(val) : 47000;
        else if (!strcmp(key, "coop_name")) snprintf(g_settings.coop_name, sizeof g_settings.coop_name, "%s", val);
        else if (!strcmp(key, "coop_room")) snprintf(g_settings.coop_room, sizeof g_settings.coop_room, "%s", val);
        else if (!strcmp(key, "coop_addr")) snprintf(g_settings.coop_addr, sizeof g_settings.coop_addr, "%s", val);
        else if (!strcmp(key, "mods_order")) snprintf(g_settings.mods_order, sizeof g_settings.mods_order, "%s", val);
        else if (!strcmp(key, "mods_code")) snprintf(g_settings.mods_code, sizeof g_settings.mods_code, "%s", val);
        else if (!strcmp(key, "aspect_asked")) g_settings.aspect_asked = atoi(val) != 0, aspect_key = true;
        else bind_settings_load(key, val);  // bind_pad_* / bind_key_*: runtime/hle/bindings.c
    }
    fclose(f);
    if (!pad_gyro_axes_rev_key)
        g_settings.pad_gyro_axes_rev = g_settings.pad_gyro_axes ? 1 : PAD_GYRO_AXES_REV;
    if (!tip_key) g_settings.menu_tip_seen = true;  // (a settings file from before the note: not a first launch)
    if (!aspect_key) g_settings.aspect_asked = true;  // (likewise: the aspect ratio was chosen already)
#define CLAMPF(v, lo, hi) ((v) != (v) ? 1.0f : (v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
    g_settings.color_saturation = CLAMPF(g_settings.color_saturation, 0.5f, 1.5f);
    g_settings.color_contrast = CLAMPF(g_settings.color_contrast, 0.8f, 1.3f);
    g_settings.color_brightness = CLAMPF(g_settings.color_brightness, 0.8f, 1.2f);
    if (g_settings.volume < 0) g_settings.volume = 0;
    if (g_settings.volume > 2) g_settings.volume = 2;
    g_settings.music_volume = g_settings.music_volume < 0 ? 0 : g_settings.music_volume > 100 ? 100 : g_settings.music_volume;
    g_settings.effects_volume = g_settings.effects_volume < 0 ? 0 : g_settings.effects_volume > 100 ? 100 : g_settings.effects_volume;
    if (g_settings.hdr_mode < HDR_OFF || g_settings.hdr_mode > HDR_SCRGB) g_settings.hdr_mode = d_hdr_default();
    if (g_settings.hdr_paper_white < 80) g_settings.hdr_paper_white = 80;
    if (g_settings.hdr_paper_white > 400) g_settings.hdr_paper_white = 400;
    if (g_settings.hdr_peak_nits < 600) g_settings.hdr_peak_nits = 600;
    if (g_settings.hdr_peak_nits > 1600) g_settings.hdr_peak_nits = 1600;
    if (g_settings.sgsr_sharpness < 50) g_settings.sgsr_sharpness = 50;
    if (g_settings.sgsr_sharpness > 300) g_settings.sgsr_sharpness = 300;
    if (g_settings.aniso_override != ANISO_4X && g_settings.aniso_override != ANISO_8X &&
        g_settings.aniso_override != ANISO_16X) g_settings.aniso_override = ANISO_DEFAULT;
    if (g_settings.audio_channels != AUDIO_CH_51) g_settings.audio_channels = AUDIO_CH_STEREO;
    LOG("[settings] center_world_map %d after loading (aspect %d)\n", g_settings.center_world_map, g_settings.aspect);
    LOG("[settings] loaded %s\n", SETTINGS_FILE);
}

static void settings_save_locked(void) {
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) { LOG("[settings] cannot write %s\n", SETTINGS_FILE); return; }
    fprintf(f, "# BOTWRecompAndroid settings (edited from the in-game menu: F1, Esc, or Minus+Plus on a controller)\n");
    fprintf(f, "aspect = %s\n", g_settings.aspect == ASPECT_ORIGINAL ? "original" : "unlocked");
    fprintf(f, "center_world_map = %d\n", g_settings.center_world_map);
    fprintf(f, "fullscreen = %d\n", g_settings.fullscreen);
    fprintf(f, "volume = %.2f\n", g_settings.volume);
    fprintf(f, "music_volume = %d\neffects_volume = %d\n", g_settings.music_volume, g_settings.effects_volume);
    fprintf(f, "audio_channels = %s\n", g_settings.audio_channels == AUDIO_CH_51 ? "5.1" : "stereo");
    fprintf(f, "reverb = %d\n", g_settings.reverb);
    fprintf(f, "movie_audio = %d\n", g_settings.movie_audio);
    fprintf(f, "show_fps = %d\n", g_settings.show_fps);
    fprintf(f, "motion = %d\nmotion_source = %d\nmotion_flat = %d\n", g_settings.motion, g_settings.motion_source,
            g_settings.motion_flat);
    fprintf(f, "pad_gyro_axes = %d\n", g_settings.pad_gyro_axes);
    if (g_settings.pad_gyro_axes_rev >= PAD_GYRO_AXES_REV || g_settings.pad_gyro_axes == 0)
        fprintf(f, "pad_gyro_axes_rev = %d\n",
                g_settings.pad_gyro_axes_rev >= PAD_GYRO_AXES_REV ? g_settings.pad_gyro_axes_rev : PAD_GYRO_AXES_REV);
    fprintf(f, "frame_generation = %d\nframe_generation_mult = %d\nframe_generation_flow = %d\n", g_settings.lsfg,
            g_settings.lsfg_mult, g_settings.lsfg_flow);
    fprintf(f, "frame_generation_engine = %s\n", g_settings.fg_engine == FG_S2NFG ? "s2nfg" : "lsfg");
#ifdef __ANDROID__
    fprintf(f, "overlay = %s\n", g_settings.overlay_style == 1 ? "compact" : g_settings.overlay_style == 2 ? "fps" : "full");
    fprintf(f, "overlay_bg = %d\noverlay_fps_color = %d\n", g_settings.overlay_bg, g_settings.overlay_fps_color ? 1 : 0);
    fprintf(f, "overlay_pos = %.4f,%.4f\n", g_settings.overlay_pos[0], g_settings.overlay_pos[1]);
    fprintf(f, "overlay_scale = %d\noverlay_opacity = %d\noverlay_items = %d\n", g_settings.overlay_scale,
            g_settings.overlay_opacity, g_settings.overlay_items);
#endif
#ifdef __ANDROID__
    fprintf(f, "touch_controls = %d\n", g_settings.touch_controls);
    fprintf(f, "frame_rate = %s\n", g_settings.fps_mode == 1 ? "30" : g_settings.fps_mode == 2 ? "60" : g_settings.fps_mode == 3 ? "20" :
               g_settings.fps_mode == 4 ? "45" : g_settings.fps_mode == 5 ? "120" : "auto");
    fprintf(f, "thermal_cap = %d\n", g_settings.thermal_cap ? 1 : 0);
    fprintf(f, "gpu_floor = %d\n", g_settings.gpu_floor);
    fprintf(f, "cutscenes_60 = %d\n", g_settings.event_fps_unlock);
    fprintf(f, "shader_int32 = %d\nsync_lag = %d\nlate_input_latch = %d\nnative_code = %d\nfiles_in_place = %d\n",
            g_settings.shader_int32,
            g_settings.sync_lag, g_settings.late_input_latch ? 1 : 0, g_settings.native_code, g_settings.files_in_place);
    fprintf(f, "pipe_prewarm = %d\n", g_settings.pipe_prewarm ? 1 : 0);
    fprintf(f, "core_turns = %d\n", g_settings.core_turns ? 1 : 0);
    static const char *const tri[] = {"auto", "0", "1"};  // (-1 / 0 / 1)
#define TRI(v) tri[(v) < 0 ? 0 : (v) ? 2 : 1]
    fprintf(f, "gpu_heap = %s\ninplace_reads = %s\nturnip_lrz = %s\nlog_file = %d\ngpu_model = %s\n", TRI(g_settings.gpu_heap),
            TRI(g_settings.inplace_reads), TRI(g_settings.turnip_lrz), g_settings.log_file, g_settings.gpu_model);
    fprintf(f, "driver_env = %s\nheap_file = %d\n", g_settings.driver_env, g_settings.heap_file);
    fprintf(f, "low_ram = %s\n", TRI(g_settings.low_ram));
    fprintf(f, "present_fifo = %s\n", TRI(g_settings.present_fifo));
    fprintf(f, "dyn_render = %s\n", TRI(g_settings.dyn_render));
    {
        static const char *const d16[] = {"d16", "d32", "d24"};
        fprintf(f, "depth16 = %s\n", g_settings.depth16 >= 0 && g_settings.depth16 <= 2 ? d16[g_settings.depth16] : "auto");
    }
#undef TRI
    fprintf(f, "touch_drag_camera = %d\ntouch_drag_sens = %.2f\ntouch_sticks_hidden = %d\ntouch_half_areas = %d\n",
            g_settings.touch_drag_camera, g_settings.touch_drag_sens, g_settings.touch_sticks_hidden,
            g_settings.touch_half_areas);
    fprintf(f, "touch_cam_direct = %d\ntouch_cam_sens = %.2f\ntouch_cam_sens_y = %.2f\ntouch_cam_aim = %.2f\n",
            g_settings.touch_cam_direct, g_settings.touch_cam_sens, g_settings.touch_cam_sens_y, g_settings.touch_cam_aim);
    fprintf(f, "touch_minimap_top = %d\n", g_settings.touch_minimap_top ? 1 : 0);
    fprintf(f, "touch_lock_toggle = %d\ntouch_run_toggle = %d\ntouch_auto_run = %d\n", g_settings.touch_lock_toggle, g_settings.touch_run_toggle, g_settings.touch_auto_run);
    fprintf(f, "touch_dpad = %d\ntouch_hide_events = %d\ntouch_ride = %d\n", g_settings.touch_dpad, g_settings.touch_hide_events, g_settings.touch_ride);
    fprintf(f, "stick_deadzone = %.2f\n", g_settings.stick_deadzone);
    fprintf(f, "stick_anti_deadzone = %.2f\n", g_settings.stick_anti_deadzone);
    fprintf(f, "vibration = %d\nvibration_phone = %d\n", g_settings.vibration, g_settings.vibration_phone ? 1 : 0);
    fprintf(f, "touch_scale = %.2f\ntouch_opacity = %.2f\ntouch_layout = ", g_settings.touch_scale, g_settings.touch_opacity);
    for (int i = 0; i < TOUCH_NCTL; i++)
        fprintf(f, "%s%.4f,%.4f", i ? "," : "", g_settings.touch_pos[i][0], g_settings.touch_pos[i][1]);
    fprintf(f, "\ntouch_scheme = %d\ntouch_aim_sens = %.2f\ntouch_talk = %d\ntouch_icons_layout = ", g_settings.touch_scheme,
            g_settings.touch_aim_sens, g_settings.touch_talk ? 1 : 0);
    for (int i = 0; i < TOUCH_NCTL2; i++)
        fprintf(f, "%s%.4f,%.4f", i ? "," : "", g_settings.touch_pos2[i][0], g_settings.touch_pos2[i][1]);
    fprintf(f, "\ntouch_sizes = ");
    for (int i = 0; i < TOUCH_NCTL; i++) fprintf(f, "%s%.2f", i ? "," : "", g_settings.touch_size[i]);
    fprintf(f, "\ntouch_icons_sizes = ");
    for (int i = 0; i < TOUCH_NCTL2; i++) fprintf(f, "%s%.2f", i ? "," : "", g_settings.touch_size2[i]);
    fprintf(f, "\n");
#endif
    fprintf(f, "upscaler = %s\n", g_settings.upscaler == UPSCALE_METALFX ? "metalfx" : g_settings.upscaler == UPSCALE_FSR1 ? "fsr1" :
                                   g_settings.upscaler == UPSCALE_SGSR1 ? "sgsr1" : g_settings.upscaler == UPSCALE_BICUBIC ? "bicubic" :
                                   g_settings.upscaler == UPSCALE_BICUBIC_SHARP ? "bicubic_sharp" :
                                   g_settings.upscaler == UPSCALE_S2NSR ? "s2nsr" : "bilinear");
    if (g_settings.out_lines > 0) fprintf(f, "output = %d\n", g_settings.out_lines);
    else fprintf(f, "output = %s\n", g_settings.out_lines == OUT_AUTO ? "auto" : "screen");
#ifdef __ANDROID__
    fprintf(f, "output_scaling = %s\n", g_settings.out_display ? "display" : "gpu");
    fprintf(f, "scaling_filter = %s\n", g_settings.scale_filter == SCALE_FILTER_NEAREST ? "nearest"
                                        : g_settings.scale_filter == SCALE_FILTER_BICUBIC ? "bicubic"
                                        : g_settings.scale_filter == SCALE_FILTER_FSR1 ? "fsr1" : "bilinear");
#endif
    fprintf(f, "color_saturation = %.2f\ncolor_contrast = %.2f\ncolor_brightness = %.2f\n", g_settings.color_saturation, g_settings.color_contrast, g_settings.color_brightness);
    fprintf(f, "antialias = %s\n", g_settings.antialias == AA_SMAA ? "smaa" : g_settings.antialias == AA_FXAA ? "fxaa" : "off");
    fprintf(f, "hdr_mode = %s\n", g_settings.hdr_mode == HDR_AUTO ? "auto" : g_settings.hdr_mode == HDR_PQ10 ? "hdr10"
                                 : g_settings.hdr_mode == HDR_SCRGB ? "scrgb" : "off");
    fprintf(f, "hdr_paper_white = %d\n", g_settings.hdr_paper_white);
    fprintf(f, "hdr_paper_white_auto = %d\n", g_settings.hdr_paper_white_auto ? 1 : 0);
    fprintf(f, "hdr_peak_nits = %d\n", g_settings.hdr_peak_nits);
    fprintf(f, "no_game_fxaa = %d\n", g_settings.no_game_fxaa ? 1 : 0);
    fprintf(f, "sgsr_edge_aa = %d\n", g_settings.sgsr_edge_aa ? 1 : 0);
    fprintf(f, "sgsr_sharpness = %d\n", g_settings.sgsr_sharpness);
    fprintf(f, "aniso_override = %d\n", g_settings.aniso_override);
    fprintf(f, "shadow_scale = %d\nssao_res = %d\nlod_bias_ultra = %d\n",
            g_settings.shadow_scale == 2 ? 2 : 1,
            (g_settings.ssao_res < 0 || g_settings.ssao_res > 2) ? 0 : g_settings.ssao_res,
            g_settings.lod_bias_ultra ? 1 : 0);
    fprintf(f, "shadows = %d\n", g_settings.shadows ? 1 : 0);
    fprintf(f, "bloom = %d\ndepth_of_field = %d\nambient_occlusion = %d\nlocal_lights = %d\nlight_shafts = %d\n",
            g_settings.bloom, g_settings.depth_of_field, g_settings.ambient_occlusion, g_settings.local_lights,
            g_settings.light_shafts);
    fprintf(f, "grass = %d\ndynamic_min = %d\n", g_settings.grass ? 1 : 0, g_settings.dyn_min);
    if (g_settings.res_mode == RES_DYNAMIC) fprintf(f, "resolution = dynamic\n");
    else if (g_settings.res_mode == RES_Q85) fprintf(f, "resolution = 85%%\n");
    else if (g_settings.res_mode == RES_Q75) fprintf(f, "resolution = 75%%\n");
    else if (g_settings.res_mode == RES_Q70) fprintf(f, "resolution = 70%%\n");
    else if (g_settings.res_mode == RES_Q68) fprintf(f, "resolution = 68%%\n");
    else if (g_settings.res_mode == RES_Q65) fprintf(f, "resolution = 65%%\n");
    else if (g_settings.res_mode == RES_Q25) fprintf(f, "resolution = 25%%\n");
    else if (g_settings.res_mode == RES_Q50) fprintf(f, "resolution = 50%%\n");
    else if (g_settings.res_mode >= 1 && g_settings.res_mode <= 8) fprintf(f, "resolution = %dx\n", g_settings.res_mode);
    else fprintf(f, "resolution = match\n");
    fprintf(f, "language = %s\n", g_language_codes[g_settings.language > LANG_AUTO && g_settings.language < N_LANGUAGES
                                                     ? g_settings.language : LANG_AUTO]);
    fprintf(f, "aspect_asked = %d\n", g_settings.aspect_asked);
    fprintf(f, "menu_tip_seen = %d\n", g_settings.menu_tip_seen);
    fprintf(f, "mods_off = %s\n", g_settings.mods_off);
    fprintf(f, "coop_enabled = %d\ncoop_pc = %d\ncoop_tint = %d\ncoop_port = %d\ncoop_name = %s\ncoop_room = %s\ncoop_addr = %s\n",
            g_settings.coop_enabled, g_settings.coop_pc, g_settings.coop_tint, g_settings.coop_port, g_settings.coop_name, g_settings.coop_room,
            g_settings.coop_addr);
    fprintf(f, "coop_map_off = %d\n", g_settings.coop_map_off);
    fprintf(f, "coop_enemyhp = %d\n", g_settings.coop_enemyhp);
    fprintf(f, "mods_code = %s\n", g_settings.mods_code);
    fprintf(f, "mods_order = %s\n", g_settings.mods_order);
    bind_settings_save(f);
    fclose(f);
}

void settings_save(void) {
    pthread_mutex_lock(&g_settings_lock);
    settings_save_locked();
    pthread_mutex_unlock(&g_settings_lock);
}

bool settings_migrate_pad_gyro_axes(int *out_prev) {
    pthread_mutex_lock(&g_settings_lock);
    if (g_settings.pad_gyro_axes == 0 || g_settings.pad_gyro_axes_rev >= PAD_GYRO_AXES_REV) {
        pthread_mutex_unlock(&g_settings_lock);
        return false;
    }
    if (out_prev) *out_prev = g_settings.pad_gyro_axes;
    g_settings.pad_gyro_axes = 0;
    g_settings.pad_gyro_axes_rev = PAD_GYRO_AXES_REV;
    settings_save_locked();
    pthread_mutex_unlock(&g_settings_lock);
    return true;
}

void settings_set_pad_gyro_axes(int val) {
    pthread_mutex_lock(&g_settings_lock);
    g_settings.pad_gyro_axes = (val >= 0 && val <= 3) ? val : 0;
    g_settings.pad_gyro_axes_rev = PAD_GYRO_AXES_REV;
    settings_save_locked();
    pthread_mutex_unlock(&g_settings_lock);
}

static int eff_env_flag(const char *name) {
    const char *v = getenv(name);
    return v && *v ? (atoi(v) != 0 ? 1 : 0) : -1;
}

#ifdef __ANDROID__
// Settings > "Switch-style core turns" (kernel.c core0_init reads it when the game's threads first take turns)
bool settings_core_turns(void) { return g_settings.core_turns; }

bool settings_eff_late_input_latch(void) {
    static _Atomic int e = -2;
    int cached = atomic_load_explicit(&e, memory_order_relaxed);
    if (cached == -2) {
        cached = eff_env_flag("LARECOMP_LATE_LATCH");
        atomic_store_explicit(&e, cached, memory_order_relaxed);
    }
    return cached >= 0 ? cached != 0 : __atomic_load_n(&g_settings.late_input_latch, __ATOMIC_RELAXED);
}
#endif

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return false;
    }
    return *a == *b;
}

static int parse_hdr_env(const char *v) {
    if (!v || !*v) return -1;
    if (!strcmp(v, "0") || ascii_ieq(v, "off")) return HDR_OFF;
    if (ascii_ieq(v, "auto")) return HDR_AUTO;
    if (!strcmp(v, "1") || ascii_ieq(v, "pq") || ascii_ieq(v, "hdr10")) return HDR_PQ10;
    if (!strcmp(v, "2") || ascii_ieq(v, "scrgb")) return HDR_SCRGB;
    return -1;
}

static int normalize_aniso(int n) {
    if (n <= 0) return ANISO_DEFAULT;
    if (n <= 4) return ANISO_4X;
    if (n <= 8) return ANISO_8X;
    return ANISO_16X;
}

int settings_eff_hdr_mode(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = parse_hdr_env(getenv("LARECOMP_HDR"));
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = parse_hdr_env(getenv("LARECOMP_HDR"));
#endif
    int v = env >= 0 ? env : __atomic_load_n(&g_settings.hdr_mode, __ATOMIC_RELAXED);
    return (v >= HDR_OFF && v <= HDR_SCRGB) ? v : d_hdr_default();
}

float settings_eff_hdr_paper_white(void) {
    float env = -1.0f;
#ifdef __ANDROID__
    static _Atomic int c_x10 = -2;
    int c = atomic_load_explicit(&c_x10, memory_order_relaxed);
    if (c == -2) {
        const char *s = getenv("LARECOMP_HDR_PAPER_WHITE");
        c = (s && *s && atof(s) > 0.0) ? (int)(atof(s) * 10.0 + 0.5) : -1;
        atomic_store_explicit(&c_x10, c, memory_order_relaxed);
    }
    if (c > 0) env = c / 10.0f;
#else
    const char *s = getenv("LARECOMP_HDR_PAPER_WHITE");
    if (s && *s && atof(s) > 0.0) env = (float)atof(s);
#endif
    float v = env > 0.0f ? env : (float)__atomic_load_n(&g_settings.hdr_paper_white, __ATOMIC_RELAXED);
    if (v < 80.0f) v = 80.0f;
    if (v > 400.0f) v = 400.0f;
    return v;
}

bool settings_eff_hdr_paper_white_auto(void) {
#ifdef __ANDROID__
    static int bench = -1;
    int b = __atomic_load_n(&bench, __ATOMIC_RELAXED);
    if (b < 0) {
        const char *bm = getenv("LARECOMP_BENCHMARK");
        b = (bm && *bm) ? 1 : 0;
        __atomic_store_n(&bench, b, __ATOMIC_RELAXED);
    }
    if (b > 0) return false;
#endif
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = eff_env_flag("LARECOMP_HDR_PAPER_WHITE_AUTO");
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = eff_env_flag("LARECOMP_HDR_PAPER_WHITE_AUTO");
#endif
    return env >= 0 ? env != 0 : __atomic_load_n(&g_settings.hdr_paper_white_auto, __ATOMIC_RELAXED);
}

float settings_eff_hdr_peak_nits(void) {
    float env = -1.0f;
#ifdef __ANDROID__
    static _Atomic int c_x10 = -2;
    int c = atomic_load_explicit(&c_x10, memory_order_relaxed);
    if (c == -2) {
        const char *s = getenv("LARECOMP_HDR_PEAK");
        c = (s && *s && atof(s) > 0.0) ? (int)(atof(s) * 10.0 + 0.5) : -1;
        atomic_store_explicit(&c_x10, c, memory_order_relaxed);
    }
    if (c > 0) env = c / 10.0f;
#else
    const char *s = getenv("LARECOMP_HDR_PEAK");
    if (s && *s && atof(s) > 0.0) env = (float)atof(s);
#endif
    float v = env > 0.0f ? env : (float)__atomic_load_n(&g_settings.hdr_peak_nits, __ATOMIC_RELAXED);
    if (v < 600.0f) v = 600.0f;
    if (v > 1600.0f) v = 1600.0f;
    return v;
}

bool settings_eff_no_game_fxaa(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = eff_env_flag("LARECOMP_NO_GAME_FXAA");
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = eff_env_flag("LARECOMP_NO_GAME_FXAA");
#endif
    return env >= 0 ? env != 0 : __atomic_load_n(&g_settings.no_game_fxaa, __ATOMIC_RELAXED);
}

bool settings_eff_sgsr_edge_aa(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = eff_env_flag("LARECOMP_SGSR_EDGE_AA");
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = eff_env_flag("LARECOMP_SGSR_EDGE_AA");
#endif
    return env >= 0 ? env != 0 : __atomic_load_n(&g_settings.sgsr_edge_aa, __ATOMIC_RELAXED);
}

float settings_eff_sgsr_sharpness(void) {
    float env = -1.0f;
#ifdef __ANDROID__
    static _Atomic int c_x100 = -2;
    int c = atomic_load_explicit(&c_x100, memory_order_relaxed);
    if (c == -2) {
        const char *s = getenv("LARECOMP_SGSR_SHARPNESS");
        double raw = (s && *s) ? atof(s) : 0.0;
        if (raw > 10.0) raw /= 100.0;
        c = raw > 0.0 ? (int)(raw * 100.0 + 0.5) : -1;
        atomic_store_explicit(&c_x100, c, memory_order_relaxed);
    }
    if (c > 0) env = c / 100.0f;
#else
    const char *s = getenv("LARECOMP_SGSR_SHARPNESS");
    if (s && *s && atof(s) > 0.0) {
        double raw = atof(s);
        if (raw > 10.0) raw /= 100.0;
        env = (float)raw;
    }
#endif
    float v = env > 0.0f ? env : ((float)__atomic_load_n(&g_settings.sgsr_sharpness, __ATOMIC_RELAXED) / 100.0f);
    if (v < 0.5f) v = 0.5f;
    if (v > 3.0f) v = 3.0f;
    return v;
}

int settings_eff_aniso_override(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        const char *s = getenv("LARECOMP_ANISO");
        env = (s && *s) ? normalize_aniso(atoi(s)) : -1;
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    const char *s = getenv("LARECOMP_ANISO");
    if (s && *s) env = normalize_aniso(atoi(s));
#endif
    if (env >= 0) return env;
    return normalize_aniso(__atomic_load_n(&g_settings.aniso_override, __ATOMIC_RELAXED));
}

bool settings_eff_audio_51(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = eff_env_flag("LARECOMP_AUDIO_51");
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = eff_env_flag("LARECOMP_AUDIO_51");
#endif
    return env >= 0 ? env != 0 : __atomic_load_n(&g_settings.audio_channels, __ATOMIC_RELAXED) == AUDIO_CH_51;
}

int settings_eff_shadow_scale(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        const char *v = getenv("LARECOMP_SHADOW_SCALE");
        env = (v && *v) ? (atoi(v) == 2 ? 2 : 1) : -1;
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    const char *v = getenv("LARECOMP_SHADOW_SCALE");
    if (v && *v) env = atoi(v) == 2 ? 2 : 1;
#endif
    if (env >= 0) return env;
    return __atomic_load_n(&g_settings.shadow_scale, __ATOMIC_RELAXED) == 2 ? 2 : 1;
}

float settings_eff_ssao_scale(void) {
#ifdef __ANDROID__
    static _Atomic uint32_t env_s_bits;
    static _Atomic int env_on = -2;
    int on_cached = atomic_load_explicit(&env_on, memory_order_acquire);
    float s_cached;
    if (on_cached == -2) {
        const char *fv = getenv("LARECOMP_FULL_RES_SSAO");
        int on_val = (fv && *fv) ? atoi(fv) : -1;
        const char *sv = getenv("LARECOMP_SSAO_SCALE");
        float s_val = 0.0f;
        if (sv && *sv) {
            float v = (float)atof(sv);
            s_val = (v >= 1.0f && v <= 2.0f) ? v : 1.0f;
        }
        uint32_t s_bits = 0;
        memcpy(&s_bits, &s_val, sizeof s_bits);
        atomic_store_explicit(&env_s_bits, s_bits, memory_order_relaxed);
        atomic_store_explicit(&env_on, on_val, memory_order_release);
        on_cached = on_val;
        s_cached = s_val;
    } else {
        uint32_t s_bits = atomic_load_explicit(&env_s_bits, memory_order_relaxed);
        memcpy(&s_cached, &s_bits, sizeof s_cached);
    }
    if (s_cached >= 1.0f) return s_cached;
    if (on_cached >= 0) return on_cached >= 2 ? 2.0f : on_cached == 1 ? 1.5f : 1.0f;
    int r = __atomic_load_n(&g_settings.ssao_res, __ATOMIC_RELAXED);
    return r == 2 ? 2.0f : r == 1 ? 1.5f : 1.0f;
#else
    const char *sv = getenv("LARECOMP_SSAO_SCALE");
    if (sv && *sv) {
        float v = (float)atof(sv);
        return (v >= 1.0f && v <= 2.0f) ? v : 1.0f;
    }
    const char *fv = getenv("LARECOMP_FULL_RES_SSAO");
    if (fv && *fv) { int n = atoi(fv); return n >= 2 ? 2.0f : n == 1 ? 1.5f : 1.0f; }
    int r = g_settings.ssao_res;
    return r == 2 ? 2.0f : r == 1 ? 1.5f : 1.0f;
#endif
}

bool settings_eff_lod_bias_ultra(void) {
    int env = -1;
#ifdef __ANDROID__
    static _Atomic int c = -2;
    env = atomic_load_explicit(&c, memory_order_relaxed);
    if (env == -2) {
        env = eff_env_flag("LARECOMP_LOD_BIAS_ULTRA");
        atomic_store_explicit(&c, env, memory_order_relaxed);
    }
#else
    env = eff_env_flag("LARECOMP_LOD_BIAS_ULTRA");
#endif
    return env >= 0 ? env != 0 : __atomic_load_n(&g_settings.lod_bias_ultra, __ATOMIC_RELAXED);
}
