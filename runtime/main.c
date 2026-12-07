#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <SDL3/SDL_main.h>
#endif
#include <errno.h>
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

const char *g_romfs_dir;
const char *g_romfs_link;

static CheatSystem g_cheat_sys;
static char g_cheat_path[1200] = "";
static char g_cheat_msg[512] = "Empty: no cheat .txt selected yet.";
static bool g_txt_ready = false;
static bool g_cheats_loaded = false;
static _Atomic int g_reboot;

static bool can_read_txt(const char *p) {
    if (!p || !*p) return false;
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    int ch = fgetc(f);
    fclose(f);
    return ch != EOF;
}

static void ensure_parent_dir(const char *file_path) {
    if (!file_path || !*file_path) return;
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s", file_path);
    char *slash = strrchr(tmp, '/');
    if (!slash || slash == tmp) return;
    *slash = '\0';
    mkdir(tmp, 0755);
}

static void build_sidecar_path(char *out, size_t sz, const char *filename) {
    if (!out || sz == 0 || !filename) return;
    if (g_cheat_path[0]) {
        const char *slash = strrchr(g_cheat_path, '/');
        if (slash && (size_t)(slash - g_cheat_path) + strlen(filename) + 2 < sz) {
            size_t dir_len = (size_t)(slash - g_cheat_path);
            memcpy(out, g_cheat_path, dir_len);
            out[dir_len] = '\0';
            snprintf(out + dir_len, sz - dir_len, "/%s", filename);
            return;
        }
    }
    const char *ext_data = getenv("ANDROID_DATA");
    if (ext_data && *ext_data) {
        snprintf(out, sz, "%s/botwrecomp_cheats/%s", ext_data, filename);
        return;
    }
    snprintf(out, sz, "/data/user/0/com.botwrecompandroid/files/cheats/%s", filename);
}

static void save_cheat_path(const char *path) {
    if (!path || !*path) return;
    char store[1200];
    build_sidecar_path(store, sizeof store, "cheat_path.txt");
    ensure_parent_dir(store);
    FILE *f = fopen(store, "wb");
    if (!f) return;
    fputs(path, f);
    fclose(f);
}

static void load_saved_cheat_path(void) {
    if (g_cheat_path[0] && can_read_txt(g_cheat_path)) return;

    const char *candidates[] = {
        "/data/user/0/com.botwrecompandroid/files/cheats/cheat_path.txt",
        "/data/user/0/com.botwrecomp.android/files/cheats/cheat_path.txt",
        "/sdcard/Android/data/com.botwrecompandroid/files/cheats/cheat_path.txt",
        "/sdcard/Android/data/com.botwrecomp.android/files/cheats/cheat_path.txt",
        NULL
    };

    char dyn_store[1200];
    build_sidecar_path(dyn_store, sizeof dyn_store, "cheat_path.txt");

    const char *stores[6];
    size_t sc = 0;
    stores[sc++] = dyn_store;
    for (size_t i = 0; candidates[i] && sc < 5; i++) {
        if (strcmp(candidates[i], dyn_store) != 0) stores[sc++] = candidates[i];
    }
    stores[sc] = NULL;

    for (size_t i = 0; stores[i]; i++) {
        FILE *f = fopen(stores[i], "rb");
        if (!f) continue;
        char buf[1200] = "";
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = '\0';
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = '\0';
        if (n > 0 && can_read_txt(buf)) {
            snprintf(g_cheat_path, sizeof g_cheat_path, "%s", buf);
            return;
        }
    }

    const char *fallbacks[] = {
        "/data/user/0/com.botwrecompandroid/files/cheats/selected_cheat.txt",
        "/data/user/0/com.botwrecomp.android/files/cheats/selected_cheat.txt",
        "/sdcard/Android/data/com.botwrecompandroid/files/cheats/selected_cheat.txt",
        "/sdcard/Android/data/com.botwrecomp.android/files/cheats/selected_cheat.txt",
        NULL
    };
    for (size_t i = 0; fallbacks[i]; i++) {
        if (can_read_txt(fallbacks[i])) {
            snprintf(g_cheat_path, sizeof g_cheat_path, "%s", fallbacks[i]);
            return;
        }
    }
}

static void save_cheat_states(void) {
    if (!g_cheats_loaded) return;
    char store[1200];
    build_sidecar_path(store, sizeof store, "cheat_states.txt");
    ensure_parent_dir(store);
    FILE *f = fopen(store, "wb");
    if (!f) return;

    size_t n = cheat_system_count(&g_cheat_sys);
    for (size_t i = 0; i < n; i++) {
        const char *name = cheat_system_get_name(&g_cheat_sys, i);
        bool en = cheat_system_is_enabled(&g_cheat_sys, i);
        if (name && *name) fprintf(f, "%s=%d\n", name, en ? 1 : 0);
    }
    fclose(f);
}

static void apply_saved_cheat_states(void) {
    size_t n = cheat_system_count(&g_cheat_sys);
    for (size_t i = 0; i < n; i++) cheat_system_set_enabled(&g_cheat_sys, i, false);

    char store[1200];
    build_sidecar_path(store, sizeof store, "cheat_states.txt");
    FILE *f = fopen(store, "rb");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof line, f) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *target_name = line;
        int state_val = atoi(eq + 1);
        for (size_t i = 0; i < n; i++) {
            const char *cname = cheat_system_get_name(&g_cheat_sys, i);
            if (cname && strcmp(cname, target_name) == 0) {
                cheat_system_set_enabled(&g_cheat_sys, i, state_val != 0);
                break;
            }
        }
    }
    fclose(f);
}
static void reset_cheat_state(void) {
    g_txt_ready = false;
    g_cheats_loaded = false;
    g_cheat_path[0] = '\0';
    cheat_system_reset(&g_cheat_sys);
    snprintf(g_cheat_msg, sizeof g_cheat_msg, "Empty: no cheat .txt selected yet.");
}

static void load_cheats_now(void) {
    load_saved_cheat_path();
    g_txt_ready = can_read_txt(g_cheat_path);
    if (!g_txt_ready) {
        g_cheats_loaded = false;
        snprintf(g_cheat_msg, sizeof g_cheat_msg, "No readable cheat .txt found.");
        return;
    }

    cheat_system_reset(&g_cheat_sys);
    cheat_system_init(&g_cheat_sys, (uintptr_t)GUEST_LO);
    if (cheat_system_load_txt(&g_cheat_sys, g_cheat_path)) {
        g_cheats_loaded = true;
        apply_saved_cheat_states();
        snprintf(g_cheat_msg, sizeof g_cheat_msg, "Loaded %zu cheats:\n%s",
                 cheat_system_count(&g_cheat_sys), g_cheat_path);
    } else {
        g_cheats_loaded = false;
        snprintf(g_cheat_msg, sizeof g_cheat_msg, "Failed to parse .txt:\n%s", g_cheat_path);
    }
}

void runtime_cheat_reload(const char *root) { (void)root; load_cheats_now(); }

bool runtime_cheat_set_file_path(const char *path) {
    if (!path || !*path) { reset_cheat_state(); return false; }
    snprintf(g_cheat_path, sizeof g_cheat_path, "%s", path);
    if (can_read_txt(g_cheat_path)) {
        save_cheat_path(g_cheat_path);
        load_cheats_now();
        return g_txt_ready;
    }
    g_txt_ready = false;
    g_cheats_loaded = false;
    snprintf(g_cheat_msg, sizeof g_cheat_msg, "File not readable:\n%s", g_cheat_path);
    return false;
}

bool runtime_cheat_txt_confirmed(void) { return g_txt_ready; }
const char *runtime_cheat_status_msg(void) { return g_cheat_msg; }
const char *runtime_cheat_active_path(void) { return g_cheat_path; }
static void init_cheats_for_boot(const char *root) { (void)root; load_cheats_now(); }

void runtime_cheat_enter_game(void) {
    if (!g_cheats_loaded) load_cheats_now();
    else cheat_system_set_code_base(&g_cheat_sys, (uintptr_t)GUEST_LO);
}

void runtime_cheat_tick(void) { if (g_cheats_loaded) cheat_system_tick(&g_cheat_sys); }
size_t runtime_cheat_count(void) { return g_cheats_loaded ? cheat_system_count(&g_cheat_sys) : 0; }
const char *runtime_cheat_name(size_t i) { return g_cheats_loaded ? cheat_system_get_name(&g_cheat_sys, i) : ""; }
bool runtime_cheat_is_enabled(size_t i) { return g_cheats_loaded ? cheat_system_is_enabled(&g_cheat_sys, i) : false; }

void runtime_cheat_set_enabled(size_t i, bool en) {
    if (g_cheats_loaded) { cheat_system_set_enabled(&g_cheat_sys, i, en); save_cheat_states(); }
}

bool runtime_cheat_toggle(size_t i) {
    if (!g_cheats_loaded) return false;
    bool next = cheat_system_toggle(&g_cheat_sys, i);
    save_cheat_states();
    return next;
}

static void run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}

static void module_init(Cpu *c, Module *m) {
    if (m->init) guest_call(c, m->init);
    else run_array(c, m->init_array, m->init_array_sz);
}

static void rtld_init_sdk(Cpu *c) { module_init(c, &g_modules[1]); }
static void rtld_init_main(Cpu *c) {
    for (int i = 2; i < g_nmodules; i++)
        if (g_modules[i].init || g_modules[i].init_array_sz) module_init(c, &g_modules[i]);
    module_init(c, &g_modules[0]);
}

static void rtld_fini_main(Cpu *c) {
    Module *m = &g_modules[0];
    if (m->fini) { guest_call(c, m->fini); return; }
    for (uint64_t i = m->fini_array_sz / 8; i-- > 0;) {
        uint64_t fn = ((uint64_t *)m->fini_array)[i];
        if (fn) guest_call(c, fn);
    }
}

static void call_sym(Cpu *c, const char *name, bool required) {
    uint64_t a = loader_find_symbol(name);
    if (!a) { if (required) FATAL("%s not found\n", name); return; }
    guest_call(c, a);
}

static void rtld_start_legacy(Cpu *c) {
    uint64_t handle = c->x[1];
    call_sym(c, "__nnDetailInitLibc0", true);
    c->x[0] = handle, c->x[1] = 0;
    call_sym(c, "nnosInitialize", true);
    call_sym(c, "__nnDetailInitLibc1", true);
    call_sym(c, "nndiagStartup", true);
    call_sym(c, "nninitInitializeSdkModule", false);
    call_sym(c, "nninitInitializeAbortObserver", false);
    call_sym(c, "nninitStartup", true);
    call_sym(c, "__nnDetailInitLibc2", true);
    for (int i = 0; i < g_nmodules; i++) module_init(c, &g_modules[i]);
    { extern void watch_arm(void); watch_arm(); }
    call_sym(c, "nnMain", true);
    call_sym(c, "nninitFinalizeSdkModule", false);
    call_sym(c, "nnosQuickExit", true);
}
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    if (plat_reserve_guest(GUEST_LO, GUEST_HI)) return;
    const char *tries = getenv("LARECOMP_REEXEC");
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
    setenv("LARECOMP_REEXEC", buf, 1);
    plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

void rt_request_reboot(int kind) { g_reboot = kind; }
int rt_reboot_requested(void) { return g_reboot; }

void reboot_test_frame(uint64_t frame) {
    static const char *next;
    static int init;
    if (!init) { init = 1; next = getenv("LARECOMP_REBOOT_AT"); }
    long at;
    char what[128];
    if (!next || !*next || sscanf(next, "%ld:%127[^,]", &at, what) != 2 || (long)frame < at) return;
    next = strchr(next, ',');
    if (next) next++;
    rt_request_reboot(!strcmp(what, "title") ? RT_REBOOT_TITLE : RT_REBOOT_GAME);
}

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];
#else
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

void backend_reset(void);
void backend_guest_memory_reset(void);
void backend_clear_window(void);
void audio_stop(void);

static void reboot_idle(void) {
    if (bench_on()) { extern void benchmark_reboot_poll(void); benchmark_reboot_poll(); }
    SDL_Event e;
    while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_QUIT) exit(0);
}

static void teardown(void) {
    kernel_stop_threads(reboot_idle);
    audio_stop();
    backend_clear_window();
    backend_reset();
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const ResetFn *p = start; p < stop; p++) if (*p) (*p)();
    kernel_reset();
    if (!plat_reset_guest(GUEST_LO, GUEST_HI)) FATAL("cannot reset guest memory\n");
    backend_guest_memory_reset();
    save_cheat_states();
    cheat_system_reset(&g_cheat_sys);
    g_cheats_loaded = false;
    g_nmodules = 0;
    g_reboot = RT_REBOOT_NONE;
}

static void boot(const char *root) {
    char exefs[1024], romfs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);

    char link[1024], target[1024] = "";
    snprintf(link, sizeof link, "%s/romfs.link", root);
    FILE *f = fopen(link, "rb");
    if (f) {
        size_t n = fread(target, 1, sizeof target - 1, f);
        fclose(f);
        target[n] = 0;
        while (n && (target[n - 1] == '\n' || target[n - 1] == '\r')) target[--n] = 0;
        struct stat st;
        if (n) g_romfs_link = strdup(target);
        if (n && !(stat(target, &st) == 0 && S_ISREG(st.st_mode))) g_romfs_dir = g_romfs_link;
    }
    if (!g_romfs_dir) g_romfs_dir = strdup(romfs);

    char why[512];
    native_begin_boot();
    if (!native_on() && !gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    loader_load(exefs);
    { extern void settings_load(void); settings_load(); }
    { extern void benchmark_boot(void); benchmark_boot(); }
    { extern void coop_session_boot(void); coop_session_boot(); }
    kernel_init();
    if (!native_on()) dispatch_init();
    native_prepare();
    init_cheats_for_boot(root);
    runtime_cheat_enter_game();

    uint32_t stack_size = 0x100000;
    int prio = 44;
    f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
        }
        fclose(f);
    }

    uint64_t start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_S2_");
    bool has_fini = start != 0;
    if (!start) start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_");
    if (!start) {
        KThread *t = kernel_create_main_thread(hle_register("<rtld_start_legacy>", rtld_start_legacy), stack_size, prio);
        kernel_run_main(t, 0, t->handle, 0, 0, 0);
        return;
    }
    uint64_t init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint64_t fini_fn = hle_register("<rtld_init_main>", rtld_init_main);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    uint64_t fini_main = has_fini ? hle_register("<rtld_fini_main>", rtld_fini_main) : 0;
    kernel_run_main(t, t->handle, 0, init_fn, fini_fn, fini_main);
}

int main(int argc, char **argv) {
    plat_init();
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    const char *root = "extracted";
    bool skip_launcher = getenv("LARECOMP_NO_LAUNCHER") || getenv("LARECOMP_INPUT");
    static char arg_root[4096];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--play")) skip_launcher = true;
        else if (argv[i][0] != '-' && !realpath(argv[i], arg_root)) root = argv[i];
        else if (argv[i][0] != '-') root = arg_root;
    }
    rt_paths_init();
    { extern void benchmark_init(void); benchmark_init(); }
    for (bool title = !skip_launcher;;) {
        if (title) {
            extern void launcher_run(const char *root);
            launcher_run(root);
        }
        boot(root);
        int kind = ui_run();
        teardown();
        title = kind == RT_REBOOT_TITLE;
    }
}

void launcher_pick_cheat_txt(void);
bool runtime_cheat_set_file_path(const char *path);
size_t runtime_cheat_count(void);
const char *runtime_cheat_name(size_t index);
bool runtime_cheat_is_enabled(size_t index);
void runtime_cheat_set_enabled(size_t index, bool enabled);
void runtime_cheat_reload(const char *root);
const char *runtime_cheat_status_msg(void);
const char *runtime_cheat_active_path(void);
