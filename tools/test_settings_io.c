// Settings export / import (runtime/settings.c, the Android build's keys): the round trip, what never leaves or enters,
// the buttons alone, undo, hostile files, and every key settings_save writes being in a class.
//   sh tools/test_settings_io.sh
#include <SDL3/SDL.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../runtime/input_bind.h"
#include "../runtime/settings.h"

// what settings.c and bindings.c take from SDL
Uint64 SDL_GetTicks(void) { return 0; }
const char *SDL_GetScancodeName(SDL_Scancode s) {
    static char n[16];
    snprintf(n, sizeof n, "K%d", (int)s);
    return n;
}
SDL_Scancode SDL_GetScancodeFromName(const char *n) { return n[0] == 'K' ? (SDL_Scancode)atoi(n + 1) : SDL_SCANCODE_UNKNOWN; }
SDL_Locale **SDL_GetPreferredLocales(int *n) { *n = 0; return NULL; }
void SDL_free(void *p) { free(p); }
// (bindings.c bind_label_family, not called here)
SDL_GamepadType SDL_GetGamepadTypeForID(SDL_JoystickID id) { (void)id; return SDL_GAMEPAD_TYPE_UNKNOWN; }
int input_pad_family(SDL_GamepadType t) { (void)t; return 0; }
uint32_t input_pad_first(void) { return 0; }
int g_game_version;
const char *settings_file(void);  // (runtime/settings.c)

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static Settings start;
static void reset(void) {
    g_settings = start;
    bind_defaults();
}

// every setting away from its default, in values the file keeps exactly
static void fill(void) {
    Settings *s = &g_settings;
    reset();
    s->aspect = ASPECT_ORIGINAL, s->center_world_map = true, s->volume = 1.5f, s->music_volume = 30, s->effects_volume = 40;
    s->reverb = false, s->show_fps = false, s->motion = false, s->motion_source = 2, s->motion_flat = true;
    s->lsfg = true, s->lsfg_mult = 3, s->lsfg_flow = 50, s->fg_engine = FG_S2NFG;
    s->overlay_style = 1, s->overlay_bg = 30, s->overlay_fps_color = true, s->overlay_pos[0] = 0.25f, s->overlay_pos[1] = 0.5f;
    s->overlay_scale = 100, s->overlay_opacity = 80, s->overlay_items = OVERLAY_FPS | OVERLAY_POWER;
    s->fps_mode = 4, s->event_fps_unlock = true;
    s->touch_drag_camera = true, s->touch_drag_sens = 2, s->touch_sticks_hidden = true, s->touch_half_areas = true;
    s->touch_cam_direct = false, s->touch_cam_sens = 2, s->touch_cam_sens_y = 1.5f, s->touch_cam_aim = 1.25f;
    s->touch_minimap_top = false, s->touch_lock_toggle = true, s->touch_run_toggle = true, s->touch_auto_run = true;
    s->touch_dpad = true, s->touch_hide_events = true, s->touch_ride = true, s->touch_aim_sens = 1.5f, s->touch_talk = false;
    s->stick_deadzone = 0.25f, s->stick_anti_deadzone = 0.125f, s->vibration = 50, s->vibration_phone = true;
    s->touch_scale = 1.25f, s->touch_opacity = 0.5f, s->touch_scheme = 0;
    for (int i = 0; i < TOUCH_NCTL; i++) s->touch_pos[i][0] = 0.1f + i * 0.01f, s->touch_pos[i][1] = 0.5f, s->touch_size[i] = 1.5f;
    for (int i = 0; i < TOUCH_NCTL2; i++) s->touch_pos2[i][0] = 0.2f + i * 0.01f, s->touch_pos2[i][1] = 0.25f, s->touch_size2[i] = 0.75f;
    s->upscaler = UPSCALE_BILINEAR, s->out_lines = 720, s->out_display = true, s->scale_filter = SCALE_FILTER_NEAREST;
    s->color_saturation = 1.25f, s->color_contrast = 1.25f, s->color_brightness = 1.125f, s->antialias = AA_FXAA;
    s->shadows = s->bloom = s->depth_of_field = s->ambient_occlusion = s->local_lights = s->light_shafts = s->grass = false;
    s->dyn_min = 70, s->res_mode = RES_Q50;
    g_bind_pad[BIND_A] = SDL_GAMEPAD_BUTTON_SOUTH, g_bind_key[BIND_A] = 30, g_bind_key[BIND_B] = 0;
}

// the KEPT ones, as a phone's own
static void fill_kept(const char *who) {
    Settings *s = &g_settings;
    s->coop_enabled = true, s->coop_pc = true, s->coop_map_off = true, s->coop_tint = 3, s->coop_port = 5000, s->coop_enemyhp = 120;
    snprintf(s->coop_name, sizeof s->coop_name, "%s-name", who);
    snprintf(s->coop_room, sizeof s->coop_room, "%s-room", who);
    snprintf(s->coop_addr, sizeof s->coop_addr, "%s-addr", who);
    snprintf(s->mods_off, sizeof s->mods_off, "%s-off", who);
    snprintf(s->mods_order, sizeof s->mods_order, "%s-order", who);
    snprintf(s->mods_code, sizeof s->mods_code, "%s-code", who);
    snprintf(s->driver_env, sizeof s->driver_env, "%s=1", who);
    snprintf(s->gpu_model, sizeof s->gpu_model, "%s-gpu", who);
    s->gpu_heap = 1, s->heap_file = true, s->inplace_reads = 1, s->turnip_lrz = 1, s->shader_int32 = true, s->sync_lag = false;
    s->dyn_render = 1, s->depth16 = 1, s->present_fifo = 1, s->low_ram = 1, s->files_in_place = true, s->native_code = true;
    s->core_turns = true, s->pipe_prewarm = true, s->gpu_floor = 2, s->pad_gyro_axes = 2, s->log_file = true, s->language = 3;
    s->aspect_asked = true, s->menu_tip_seen = true, s->touch_controls = false, s->thermal_cap = false;
}

static char *file_text(const char *path) {
    static char buf[1 << 17];
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

// what settings_save writes now: a whole snapshot to compare
static char *snapshot(void) {
    settings_save();
    return strdup(file_text(settings_file()));
}

static int import(const char *body, bool layout_only) {
    char t[8192];
    snprintf(t, sizeof t, "# BOTWRecompAndroid settings\n%s", body);
    return settings_import(t, strlen(t), layout_only);
}

static bool reachable(void) {
    const Settings *s = &g_settings;
    for (int two = 0; two < 2; two++)
        for (int i = 0; i < (two ? TOUCH_NCTL2 : TOUCH_NCTL); i++) {
            const float *p = two ? s->touch_pos2[i] : s->touch_pos[i];
            float z = two ? s->touch_size2[i] : s->touch_size[i];
            bool def = p[0] == -1 && p[1] == -1;
            if (!def && !(p[0] >= 0.02f && p[0] <= 0.98f && p[1] >= 0.03f && p[1] <= 0.97f)) return false;
            if (!(z == 0 || (z >= 0.5f && z <= 2))) return false;
        }
    return s->touch_scale >= 0.6f && s->touch_scale <= 1.6f && s->touch_opacity >= 0.2f && s->touch_opacity <= 1;
}

int main(void) {
    char dir[] = "/tmp/botw-settings-XXXXXX";
    if (getenv("TMPDIR")) {
        static char d[1024];
        snprintf(d, sizeof d, "%s/botw-settings-XXXXXX", getenv("TMPDIR"));
        assert(mkdtemp(d) && !chdir(d));
    } else assert(mkdtemp(dir) && !chdir(dir));
    unsetenv("LARECOMP_SETTINGS");
    settings_load();  // (no file: the defaults)
    g_settings.upscaler = UPSCALE_BILINEAR;  // (the host build reads "sgsr1", Android's default, as its own sharp one)
    start = g_settings;

    // every key the app writes is in a class (a new setting: add it to settings.c k_keys)
    fill(), fill_kept("mine");
    settings_save();
    int keys = 0;
    for (char *line = strtok(file_text(settings_file()), "\n"); line; line = strtok(NULL, "\n")) {
        char key[64];
        if (*line == '#' || sscanf(line, " %63[^= ]", key) != 1) continue;
        keys++;
        if (settings_key_class(key) < 0) printf("not classified: %s\n", key);
        CHECK(settings_key_class(key) >= 0);
    }
    CHECK(keys > 100);
    CHECK(settings_key_class("no_such_key") == -1);

    // export: no KEPT key leaves
    fill(), fill_kept("mine");
    char *mine = snapshot();
    size_t n = 0;
    char *out = settings_export_text(&n);
    CHECK(out != NULL);
    char *exported = (char *)calloc(n + 1, 1);
    memcpy(exported, out, n);
    free(out);
    CHECK(settings_import_check(exported, n) == SETTINGS_IO_OK);
    CHECK(!strstr(exported, "mine") && !strstr(exported, "coop_") && !strstr(exported, "mods_") && !strstr(exported, "gpu_"));
    CHECK(!strstr(exported, "language") && !strstr(exported, "native_code") && !strstr(exported, "menu_tip_seen"));
    CHECK(strstr(exported, "touch_layout = ") && strstr(exported, "bind_pad_a = south") && strstr(exported, "bind_key_b = none"));

    // round trip, onto another phone's settings: everything but the KEPT arrives
    reset(), fill_kept("other");
    g_bind_pad[BIND_X] = SDL_GAMEPAD_BUTTON_WEST;  // (not in the file: an export is not the whole ini, see below)
    CHECK(settings_import(exported, n, false) == SETTINGS_IO_OK);
    fill_kept("mine");
    char *got = snapshot();
    char *a = strstr(mine, "bind_"), *b = strstr(got, "bind_");
    CHECK(a && b && !strcmp(mine, got));
    if (strcmp(mine, got))
        for (char *x = mine, *y = got; *x || *y; x += strcspn(x, "\n"), y += strcspn(y, "\n"), x += *x != 0, y += *y != 0)
            if (strcspn(x, "\n") != strcspn(y, "\n") || strncmp(x, y, strcspn(x, "\n")))
                printf("wanted %.*s, got %.*s\n", (int)strcspn(x, "\n"), x, (int)strcspn(y, "\n"), y);
    free(got);

    // KEPT keys never enter, even from a file that has them
    reset(), fill_kept("other");
    char *before = snapshot();
    CHECK(import("coop_name = evil\ncoop_addr = evil\nmods_code = evil\ndriver_env = LD_PRELOAD=x\ngpu_model = evil\n"
                 "native_code = 0\nlanguage = ja\ncore_turns = 0\npad_gyro_axes = 3\nlog_file = 0\nfiles_in_place = 0\n"
                 "a_new_key = 1\nmods_off = evil\nmods_order = evil\nlow_ram = 0\nmenu_tip_seen = 0\n", false) == SETTINGS_IO_OK);
    got = snapshot();
    CHECK(!strcmp(before, got));
    free(got), free(before);

    // only the buttons: nothing else changes
    reset();
    before = snapshot();
    CHECK(settings_import(exported, n, true) == SETTINGS_IO_OK);
    CHECK(g_settings.touch_scheme == 0 && g_settings.touch_scale == 1.25f && g_settings.touch_pos[1][0] > 0);
    CHECK(g_settings.touch_dpad && g_settings.touch_half_areas && g_settings.touch_sticks_hidden);
    CHECK(g_settings.volume == start.volume && g_settings.res_mode == start.res_mode && !g_settings.touch_ride);
    CHECK(g_bind_pad[BIND_A] != SDL_GAMEPAD_BUTTON_SOUTH && bind_is_default(BIND_DEV_KEY));
    // and its undo brings back the buttons, leaving a change made since
    g_settings.volume = 0.5f;
    CHECK(settings_undo_available());
    CHECK(settings_undo_import() == SETTINGS_IO_OK);
    CHECK(!settings_undo_available());
    CHECK(g_settings.volume == 0.5f);
    g_settings.volume = start.volume;
    got = snapshot();
    CHECK(!strcmp(before, got));
    free(got), free(before);

    // undo of everything: the settings and bindings from before, the KEPT as they are
    reset(), fill_kept("other");
    g_bind_pad[BIND_Y] = SDL_GAMEPAD_BUTTON_EAST, g_settings.music_volume = 70;
    before = snapshot();
    CHECK(settings_import(exported, n, false) == SETTINGS_IO_OK);
    CHECK(g_bind_pad[BIND_Y] != SDL_GAMEPAD_BUTTON_EAST && g_settings.music_volume == 30);
    CHECK(settings_undo_import() == SETTINGS_IO_OK);
    got = snapshot();
    CHECK(!strcmp(before, got));
    free(got), free(before);
    CHECK(settings_undo_import() == SETTINGS_IO_READ);

    // a plain ini (the whole file) resets the bindings; a few lines by hand leave them
    reset();
    g_bind_pad[BIND_Y] = SDL_GAMEPAD_BUTTON_EAST;
    CHECK(import("volume = 0.5\n", false) == SETTINGS_IO_OK);
    CHECK(g_bind_pad[BIND_Y] == SDL_GAMEPAD_BUTTON_EAST && g_settings.volume == 0.5f && g_settings.music_volume == 100);
    CHECK(settings_import(mine, strlen(mine), false) == SETTINGS_IO_OK);
    CHECK(g_bind_pad[BIND_Y] != SDL_GAMEPAD_BUTTON_EAST && g_bind_pad[BIND_A] == SDL_GAMEPAD_BUTTON_SOUTH);

    // hostile files
    reset();
    before = snapshot();
    CHECK(settings_import("", 0, false) == SETTINGS_IO_NOT_OURS);
    CHECK(settings_import("volume = 0\n", 11, false) == SETTINGS_IO_NOT_OURS);
    CHECK(settings_import("\n# BOTWRecompAndroid settings\n", 30, false) == SETTINGS_IO_NOT_OURS);
    static char big[SETTINGS_IMPORT_MAX + 2] = "# BOTWRecompAndroid settings\n";
    memset(big + strlen(big), '\n', SETTINGS_IMPORT_MAX + 1 - strlen(big));
    CHECK(settings_import(big, SETTINGS_IMPORT_MAX + 1, false) == SETTINGS_IO_TOO_BIG);
    CHECK(settings_import(big, SETTINGS_IMPORT_MAX, false) == SETTINGS_IO_OK);
    static const char nul[] = "# BOTWRecompAndroid settings\nvolume = 0\n\0coop_name = x\n";
    CHECK(settings_import(nul, sizeof nul - 1, false) == SETTINGS_IO_NOT_OURS);
    got = snapshot();
    CHECK(!strcmp(before, got));
    free(got), free(before);

    reset();  // a BOM and CRLF
    static const char crlf[] = "\xef\xbb\xbf# BOTWRecompAndroid settings\r\nvolume = 0.5\r\ntouch_layout = 0.5,0.5\r\nresolution = 2x\r\n";
    CHECK(settings_import(crlf, sizeof crlf - 1, false) == SETTINGS_IO_OK);
    CHECK(g_settings.volume == 0.5f && g_settings.res_mode == 2 && g_settings.touch_pos[0][0] == 0.5f);

    reset();  // nan, inf and out of range
    CHECK(import("volume = nan\ncolor_saturation = nan\ncolor_contrast = inf\nmusic_volume = 99999999999\n"
                 "effects_volume = -5\nframe_generation_mult = 1000\nframe_generation_flow = -3\noverlay_scale = 100000\n"
                 "overlay_opacity = 0\noverlay_bg = -1\noverlay_items = -1\noverlay_pos = nan,inf\ntouch_scale = inf\n"
                 "touch_opacity = 0\ntouch_scheme = 77\ntouch_drag_sens = nan\ntouch_aim_sens = 1e400\ntouch_cam_sens = nan\n"
                 "stick_deadzone = inf\ndynamic_min = 1\nvibration = 500\n"
                 "touch_layout = nan,nan,inf,0.5,5,5,0,1,0.5\ntouch_sizes = inf,nan,100,0.01,-4\n"
                 "touch_icons_layout = 1e30,1e30\ntouch_icons_sizes = 3\n", false) == SETTINGS_IO_OK);
    Settings *s = &g_settings;
    CHECK(reachable());
    CHECK(s->volume == 1 && s->color_saturation == 1 && s->color_contrast == 1.3f && s->effects_volume == 0);
    CHECK(s->music_volume >= 0 && s->music_volume <= 100);
    CHECK(s->lsfg_mult == 2 && s->lsfg_flow == 75 && s->overlay_scale == 150 && s->overlay_opacity == 20 && s->overlay_bg == 0);
    CHECK(s->overlay_pos[0] == -1 && s->overlay_pos[1] == -1 && s->touch_scheme == 1);
    CHECK(isfinite(s->touch_drag_sens) && isfinite(s->touch_aim_sens) && isfinite(s->touch_cam_sens));
    CHECK(s->stick_deadzone <= 0.4f && s->dyn_min == 50 && s->vibration == 100);
    CHECK(s->touch_pos[0][0] == -1 && s->touch_pos[1][0] == -1 && s->touch_pos[2][0] == 0.98f && s->touch_pos[2][1] == 0.97f);
    CHECK(s->touch_pos[3][0] == 0.02f && s->touch_pos[4][0] == -1 && s->touch_pos[4][1] == -1 && s->touch_pos[5][0] == -1);
    CHECK(s->touch_size[0] == 0 && s->touch_size[2] == 2 && s->touch_size[3] == 0 && s->touch_size2[0] == 2);

    // text where numbers go: the array is left as it was (the loader would stack every button in a corner); too few
    // values leave the rest at the defaults, too many are ignored
    fill();
    CHECK(import("touch_layout = abc\ntouch_sizes = 1,x\n", true) == SETTINGS_IO_OK);
    CHECK(s->touch_pos[3][0] > 0.12f && s->touch_size[0] == 1.5f);
    CHECK(import("touch_layout = 0.5,0.5\n", true) == SETTINGS_IO_OK);
    CHECK(s->touch_pos[0][0] == 0.5f && s->touch_pos[1][0] == -1 && s->touch_size[0] == 1.5f);
    char many[2000] = "touch_sizes = 1";
    for (int i = 0; i < 100; i++) strcat(many, ",1");
    CHECK(import(strcat(many, "\n"), true) == SETTINGS_IO_OK);
    CHECK(reachable());

    // a very long line: left out whole, its tail not read as a line of its own
    reset();
    static char longer[6000] = "volume = 0.25";
    memset(longer + strlen(longer), ' ', 1186);
    strcat(longer, "music_volume = 1\nreverb = 0\n");
    CHECK(import(longer, false) == SETTINGS_IO_OK);
    CHECK(s->volume == start.volume && s->music_volume == 100 && !s->reverb);

    // the copy can't be written: nothing changes
    remove("botwrecompandroid.ini.before-import");
    assert(!mkdir("botwrecompandroid.ini.before-import.tmp", 0700));
    reset();
    CHECK(import("volume = 0.5\n", false) == SETTINGS_IO_WRITE);
    CHECK(s->volume == start.volume);
    rmdir("botwrecompandroid.ini.before-import.tmp");

    free(mine), free(exported);
    printf("settings import/export: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
