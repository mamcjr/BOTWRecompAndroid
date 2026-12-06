// BOTWRecompAndroid entry: load modules, set up the kernel, run nn::init::Start on the main thread.
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <SDL3/SDL_main.h>  // (main() becomes SDL_main, which SDLActivity runs)
#endif
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gamelib.h"
#include "paths.h"
#include "settings.h"
#include "hle.h"
#include "kernel.h"
#include "benchmark_perf.h"
#include "cheat_system.h"

#define CHEAT_PATH_STORE "cheat_file_path.txt"
#define CHEAT_STATE_STORE "cheat_states.txt"

const char *g_romfs_dir;
const char *g_romfs_link;

static CheatSystem g_cheat_sys;
static char g_cheat_active_path[1200] = "";
static char g_cheat_status_msg[512] = "Empty: no cheat .txt selected yet.";

static volatile int g_reboot_kind = 0; // 0 = RT_REBOOT_NONE, 1 = RT_REBOOT_GAME, 2 = RT_REBOOT_TITLE
static bool g_cheat_txt_confirmed = false;
static bool g_cheat_in_game_loaded = false;

static void cheat_trim_newlines(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[--len] = '\0';
    }
}

static bool file_exists_simple(const char *p) {
    if (!p || !*p) return false;
    FILE *f = fopen(p, "rb");
    if (f) {
        fclose(f);
        return true;
    }
    return false;
}

static bool cheat_txt_can_open(const char *p) {
    if (!p || !*p) return false;
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    int ch = fgetc(f);
    fclose(f);
    return ch != EOF;
}

static void cheat_reset_selection_state(void) {
    g_cheat_txt_confirmed = false;
    g_cheat_in_game_loaded = false;
    g_cheat_active_path[0] = '\0';
    snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
             "Empty: no cheat .txt selected yet.");
}

static void save_cheat_file_path(const char *path) {
    if (!path || !*path) return;
    FILE *f = fopen(CHEAT_PATH_STORE, "wb");
    if (!f) return;
    fprintf(f, "%s\n", path);
    fclose(f);
}

static void save_cheat_states(void) {
    if (!g_cheat_in_game_loaded) return;
    FILE *f = fopen(CHEAT_STATE_STORE, "wb");
    if (!f) return;
    size_t n = cheat_system_count(&g_cheat_sys);
    for (size_t i = 0; i < n; i++) {
        const char *nm = cheat_system_get_name(&g_cheat_sys, i);
        if (nm && *nm) {
            fprintf(f, "%d\t%s\n", cheat_system_is_enabled(&g_cheat_sys, i) ? 1 : 0, nm);
        }
    }
    fclose(f);
}

static bool apply_saved_cheat_states(void) {
    FILE *f = fopen(CHEAT_STATE_STORE, "rb");
    if (!f) return false;
    bool any_applied = false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        cheat_trim_newlines(line);
        if (line[0] != '0' && line[0] != '1') continue;
        if (line[1] != '\t') continue;
        bool en = (line[0] == '1');
        const char *target_name = line + 2;
        size_t n = cheat_system_count(&g_cheat_sys);
        for (size_t i = 0; i < n; i++) {
            const char *nm = cheat_system_get_name(&g_cheat_sys, i);
            if (nm && strcmp(nm, target_name) == 0) {
                cheat_system_set_enabled(&g_cheat_sys, i, en);
                any_applied = true;
            }
        }
    }
    fclose(f);
    return any_applied;
}

static bool cheat_matches_selected(const char *name) {
    if (!name) return false;
    char lower[256];
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof(lower); i++) {
        lower[i] = (char)tolower((unsigned char)name[i]);
    }
    lower[i] = '\0';

    if (strstr(lower, "stamina") != NULL) return true;
    if (strstr(lower, "hp doesnt decrease") != NULL) return true;
    if (strstr(lower, "experimental health") != NULL) return true;
    if (strstr(lower, "infinite arrow") != NULL || strstr(lower, "unlimited arrow") != NULL) return true;
    if (strstr(lower, "thunderproof") != NULL) return true;
    return false;
}

static void auto_enable_selected_cheats(void) {
    size_t n = cheat_system_count(&g_cheat_sys);
    for (size_t i = 0; i < n; i++) {
        const char *nm = cheat_system_get_name(&g_cheat_sys, i);
        if (cheat_matches_selected(nm)) {
            cheat_system_set_enabled(&g_cheat_sys, i, true);
            LOG("[cheat] enabled selected entry [%zu]: %s\n", i, nm ? nm : "(unnamed)");
        }
    }
}

// Di menu: mulai kosong dulu, tidak scan folder game / Download/zelda
void runtime_cheat_reload(const char *root) {
    (void)root;
    cheat_reset_selection_state();
    LOG("[cheat] %s\n", g_cheat_status_msg);
}

// Saat path .txt dipilih: konfirmasi terbaca saja di menu, load cheat ditunda sampai masuk game
bool runtime_cheat_set_file_path(const char *path) {
    g_cheat_in_game_loaded = false;
    if (!path || !*path) {
        cheat_reset_selection_state();
        return false;
    }
    save_cheat_file_path(path);
    if (cheat_txt_can_open(path)) {
        g_cheat_txt_confirmed = true;
        snprintf(g_cheat_active_path, sizeof g_cheat_active_path, "%s", path);
        snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
                 "Cheat .txt readable (will load in game):\n%s", path);
        LOG("[cheat] %s\n", g_cheat_status_msg);
        return true;
    }
    g_cheat_txt_confirmed = false;
    snprintf(g_cheat_active_path, sizeof g_cheat_active_path, "%s", path);
    snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
             "File not readable:\n%s", path);
    LOG("[cheat] %s\n", g_cheat_status_msg);
    return false;
}

bool runtime_cheat_txt_confirmed(void) {
    return g_cheat_txt_confirmed;
}

const char *runtime_cheat_status_msg(void) {
    return g_cheat_status_msg;
}

const char *runtime_cheat_active_path(void) {
    return g_cheat_active_path;
}

static void init_cheats_for_boot(const char *root) {
    (void)root;
    cheat_reset_selection_state();
    LOG("[cheat] %s\n", g_cheat_status_msg);
}

// Panggil fungsi ini tepat saat sudah masuk ke dalam game
void runtime_cheat_enter_game(void) {
    if (g_cheat_in_game_loaded) return;
    if (!g_cheat_txt_confirmed || !g_cheat_active_path[0] || !file_exists_simple(g_cheat_active_path)) {
        snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
                 "In-game cheat load skipped: no confirmed .txt file.");
        LOG("[cheat] %s\n", g_cheat_status_msg);
        return;
    }

    cheat_system_reset(&g_cheat_sys);
    cheat_system_init(&g_cheat_sys, (uintptr_t)GUEST_LO);
    if (cheat_system_load_txt(&g_cheat_sys, g_cheat_active_path)) {
        g_cheat_in_game_loaded = true;
        if (!apply_saved_cheat_states()) {
            auto_enable_selected_cheats();
            save_cheat_states();
        }
        snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
                 "Loaded %zu cheats in game from:\n%s",
                 cheat_system_count(&g_cheat_sys), g_cheat_active_path);
        LOG("[cheat] %s\n", g_cheat_status_msg);
    } else {
        snprintf(g_cheat_status_msg, sizeof g_cheat_status_msg,
                 "Found file in game but failed to parse/load:\n%s", g_cheat_active_path);
        LOG("[cheat] %s\n", g_cheat_status_msg);
    }
}

void runtime_cheat_tick(void) {
    if (!g_cheat_in_game_loaded) return;
    cheat_system_tick(&g_cheat_sys);
}

size_t runtime_cheat_count(void) {
    if (!g_cheat_in_game_loaded) return 0;
    return cheat_system_count(&g_cheat_sys);
}

const char *runtime_cheat_name(size_t index) {
    if (!g_cheat_in_game_loaded) return "";
    return cheat_system_get_name(&g_cheat_sys, index);
}

bool runtime_cheat_is_enabled(size_t index) {
    if (!g_cheat_in_game_loaded) return false;
    return cheat_system_is_enabled(&g_cheat_sys, index);
}

void runtime_cheat_set_enabled(size_t index, bool enabled) {
    if (!g_cheat_in_game_loaded) return;
    cheat_system_set_enabled(&g_cheat_sys, index, enabled);
    save_cheat_states();
}

bool runtime_cheat_toggle(size_t index) {
    if (!g_cheat_in_game_loaded) return false;
    bool res = cheat_system_toggle(&g_cheat_sys, index);
    save_cheat_states();
    return res;
}

void rt_request_reboot(int kind) {
    if (kind != 0) {
        g_reboot_kind = kind;
    }
}

int rt_reboot_requested(void) {
    return g_reboot_kind;
}

void reboot_test_frame(uint64_t frame) {
    (void)frame;
}
