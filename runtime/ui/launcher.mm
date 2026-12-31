// Start screen, shown before the game boots (from LAS Recomp's, styled after Dusklight's launcher): PLAY, SETTINGS,
// QUIT, game-files status at the lower left. Nothing of the game ships with BOTWRecompAndroid: on first launch the user picks
// the folder with their own game files (v1.0.0, 1.6.0 or 1.8.2), we tell the version by the main module's build id,
// copy the files into that version's folder (runtime/paths.h) and build the game's data image; PLAY stays disabled
// until that worked. A version set up beside the one running becomes the one played: the app starts again in its
// folder (Game Files page / Settings > Prelaunch: the versions set up, to switch between). The background uses the
// bundled artwork, with a frame from the user's game files as a fallback for packages without the artwork.
//
// Skipped with --play, LARECOMP_NO_LAUNCHER=1, or any scripted test run (LARECOMP_INPUT): tests boot straight in.
// The in-game menu's "Title screen" comes back here without leaving the process (runtime/main.c reboots the game).
#ifdef __APPLE__
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#endif
#include <SDL3/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <atomic>

#include "i18n.h"
#include "imgui.h"
#include "imgui_internal.h"  // (SetKeyOwner)
#include "option_rows.h"
#include "ui_span.h"
#include "ui_theme.h"
#include "osk.h"
#ifdef __ANDROID__
#include "../benchmark.h"
#include "benchmark_ui.h"
#endif
#ifdef __APPLE__
#include "imgui_impl_metal.h"
#else
#include "imgui_impl_vulkan.h"
#endif
#include "imgui_impl_sdl3.h"

extern "C" {
#ifndef LARECOMP_NO_FFMPEG  // (Android, for now: docs/las/ANDROID-PORT.md, Fase 2)
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#endif
#include "platform.h"
#include "paths.h"
#include "codemods.h"
#include "gamebuild.h"
#include "gamelib.h"
#include "romfs_build.h"
#include "settings.h"
#include "input_bind.h"
#ifdef __ANDROID__
#include "nvn/vulkan/romfs_precompile.h"
#endif
int game_version_of_build(const uint8_t id[8]);  // runtime/loader.c: 100, 160, 182; 0 another one
void controls_bindings_draw(float scale);  // ui/controls_ui.mm
void ui_window_init(void);
SDL_Window *ui_window(void);
#ifdef __APPLE__
void *ui_metal_layer(void);
void *ui_metal_device(void);
#else
// runtime/nvn/vulkan: window frames and ImGui plumbing
bool vk_frame_begin(const float clear[4]);
void vk_frame_end(const char *shot_path);
void *vk_frame_cmd(void);
bool vk_rendering_active(void);
bool vk_imgui_backend_init(void);
void vk_imgui_backend_shutdown(void);
uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);
#endif
}
#ifdef __APPLE__
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

// (test) BGRA texture -> PNG (the game renderer's saver isn't up yet before the game boots)
static void save_png(id<MTLTexture> tex, const char *path) {
    size_t w = tex.width, h = tex.height;
    std::vector<uint8_t> px(w * h * 4);
    [tex getBytes:px.data() bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(px.data(), w, h, 8, w * 4, cs,
                                             kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef img = CGBitmapContextCreateImage(ctx);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), false);
    CGImageDestinationRef dest = CGImageDestinationCreateWithURL(url, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
    if (dest) {  // (NULL when the file can't be created, e.g. its folder isn't there: CFRelease(NULL) traps)
        CGImageDestinationAddImage(dest, img, NULL);
        CGImageDestinationFinalize(dest);
        CFRelease(dest);
    } else fprintf(stderr, "[launcher] can't write %s\n", path);
    CFRelease(url), CGImageRelease(img), CGContextRelease(ctx), CGColorSpaceRelease(cs);
}
#endif

// The release tag this build is (also names the release files; Makefile / tools/bundle_macos.sh / make_dmg.sh read
// it): beta_<n> until 1.0, then v<major>.<minor>.<patch>.
#define LARECOMP_VERSION "alpha_0"

// ------------------------------------------------------------------ update check
// The start screen asks GitHub for the project's releases once per launch (a background curl, which macOS and
// Windows 10+ ship) and offers the best one if it outranks this build: any v1.0.0+ above every beta, betas by
// number; other tags (the alpha_* ones) are ignored. Offline / no curl / anything unexpected: nothing is shown.
#define RELEASES_URL "https://api.github.com/repos/mamcjr/BOTWRecompAndroid/releases?per_page=100"
#define RELEASE_PAGE "https://github.com/mamcjr/BOTWRecompAndroid/releases/tag/"

static long long tag_rank(const std::string &t) {
    int n, a, b, c;
    char end;
    if (sscanf(t.c_str(), "beta_%d%c", &n, &end) == 1 && n > 0) return n;
    if (sscanf(t.c_str(), "v%d.%d.%d%c", &a, &b, &c, &end) == 3 && a >= 1 && b >= 0 && c >= 0 && b < 4096 && c < 4096)
        return (1LL << 48) + ((long long)a << 24) + ((long long)b << 12) + c;
    return -1;
}

// "Beta 2" / "1.0.0" (with_word: "Version 1.0.0")
static std::string tag_label(const std::string &t, bool with_word) {
    int n;
    char end;
    if (sscanf(t.c_str(), "beta_%d%c", &n, &end) == 1) return "Beta " + std::to_string(n);
    std::string v = t.size() > 1 && t[0] == 'v' ? t.substr(1) : t;
    return with_word ? "Version " + v : v;
}

static std::string g_update_tag;  // a newer release's tag (g_update_lock)
static pthread_mutex_t g_update_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef __ANDROID__
// This app's releases: "v0.5.3-beta" (its versionName "0.5.3-beta"); -1 for anything else
static long long app_tag_rank(const std::string &t) {
    int a, b, c;
    const char *s = t.c_str() + (t.size() > 1 && t[0] == 'v' ? 1 : 0);
    if (sscanf(s, "%d.%d.%d", &a, &b, &c) != 3 || a < 0 || b < 0 || c < 0 || b >= 4096 || c >= 4096) return -1;
    return ((long long)a << 24) + ((long long)b << 12) + c;
}
static bool banner_fetch(const std::string &url, const std::string &dst, int max_bytes);  // (below)
static std::string app_version();
#endif

static void *update_thread(void *) {
    std::string body;
    if (const char *t = getenv("LARECOMP_UPDATE_TAGS")) {  // (test) "beta_2,v1.0.0": these releases, no network
        for (const char *p = t; *p;) {
            const char *c = strchr(p, ',');
            body += "\"tag_name\": \"" + std::string(p, c ? c - p : strlen(p)) + "\"\n";
            p = c ? c + 1 : p + strlen(p);
        }
    } else {
#ifdef __ANDROID__
        // (the activity's download: no curl on a phone; GitHub's API wants a User-Agent, which it sends)
        std::string out = std::string(rt_data_root()) + "/cache/releases.json";
        mkdir((std::string(rt_data_root()) + "/cache").c_str(), 0755);
        if (!banner_fetch(RELEASES_URL, out, 4 << 20)) return NULL;
#else
#ifdef _WIN32
        const char *sr = getenv("SystemRoot");
        std::string curl = std::string(sr ? sr : "C:\\Windows") + "\\System32\\curl.exe";
#else
        std::string curl = "/usr/bin/curl";
#endif
        std::string out = std::string(rt_data_root()) + "/cache/releases.json";
        mkdir((std::string(rt_data_root()) + "/cache").c_str(), 0755);
        const char *av[] = {curl.c_str(), "-fsSL", "--max-time", "15", "-H", "Accept: application/vnd.github+json",
                            "-A", "BOTWRecompAndroid/" LARECOMP_VERSION, RELEASES_URL, NULL};
        PlatProc p = plat_spawn(av, out.c_str(), false);
        if (!p || plat_proc_wait(p, true) != 0) { remove(out.c_str()); return NULL; }
#endif
        if (FILE *f = fopen(out.c_str(), "rb")) {
            char buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0 && body.size() < (8u << 20)) body.append(buf, n);
            fclose(f);
        }
        remove(out.c_str());
    }
    std::string best;
#ifdef __ANDROID__
    auto rank = app_tag_rank;  // (against this app's own version, not the PC's tags)
    long long best_rank = app_tag_rank(app_version());
    if (best_rank < 0) return NULL;  // (a build without a version: nothing to compare)
#else
    auto rank = tag_rank;
    long long best_rank = tag_rank(LARECOMP_VERSION);
#endif
    for (size_t at = 0; (at = body.find("\"tag_name\"", at)) != std::string::npos;) {
        size_t q1 = body.find('"', body.find(':', at) + 1), q2 = q1 == std::string::npos ? q1 : body.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string tag = body.substr(q1 + 1, q2 - q1 - 1);
        if (rank(tag) > best_rank) best_rank = rank(tag), best = tag;
        at = q2;
    }
    if (!best.empty()) fprintf(stderr, "[launcher] update available: %s (this build %s)\n", best.c_str(), LARECOMP_VERSION);
    pthread_mutex_lock(&g_update_lock);
    g_update_tag = best;
    pthread_mutex_unlock(&g_update_lock);
    return NULL;
}

// ------------------------------------------------------------------ game files
static std::string g_root;  // extracted game: <root>/exefs, <root>/romfs

static bool file_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// The game version of a main module (game_version_of_build: 100, 160, 182; 0 another one), -1 when it isn't there
static int main_version(const std::string &main_path) {
    FILE *f = fopen(main_path.c_str(), "rb");
    if (!f) return -1;
    uint8_t id[8] = {0};
    fseek(f, 0x40, SEEK_SET);
    size_t n = fread(id, 1, 8, f);
    fclose(f);
    return n == 8 ? game_version_of_build(id) : 0;
}

static const char *version_name(int v) { return v == 190 ? "1.9.0" : v == 182 ? "1.8.2" : v == 160 ? "1.6.0" : "1.0.0"; }

// The player's romfs/ the files of root use in place (root/romfs.link: main.c reads it too), "" when they're copied
static std::string romfs_link_target(const std::string &root) {
    FILE *f = fopen((root + "/romfs.link").c_str(), "rb");
    if (!f) return "";
    char t[1024];
    size_t n = fread(t, 1, sizeof t - 1, f);
    fclose(f);
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r')) n--;
    return std::string(t, n);
}

#ifdef __ANDROID__
static bool android_all_files(void);  // (the access to all files Android gives the app: what reads a folder in place)
#endif
// Game files used in place that can't be read: the access to all files taken back (#712: HyperOS after an update) is
// said as such - Android's page for it opens once (main loop) - instead of the folder being "moved"
static const char k_folder_unreadable[] = "The game files folder was moved or can't be read";
static const char k_need_all_files[] =
    "Android doesn't let the app read your game files folder any more: allow access to all files on the page that "
    "opened (Settings > Apps > BOTWRecompAndroid), then come back";
static const char *in_place_unreadable(void) {
#ifdef __ANDROID__
    if (!android_all_files()) return k_need_all_files;
#endif
    return k_folder_unreadable;
}

// The copied game files alone ("" = there), without the game code built from them: of a version this app runs, the
// one whose folder root is (runtime/paths.h)
static std::string check_copied_files(const std::string &root) {
    int v = main_version(root + "/exefs/main"), want = rt_game_dir_version(root.c_str());
    if (v < 0) return "No game files";
    if (!v || (want && v != want)) return "Wrong game version (needs v1.0.0, v1.6.0, v1.8.2 or v1.9.0)";
    // (the game reads its data through romfs.bin alone: on Android it's built straight from the picked folder, and romfs/
    // holds only the movies, opened by path)
    std::string linked = romfs_link_target(root);
    struct stat lst;
    if (!linked.empty() && stat(linked.c_str(), &lst) == 0 && S_ISREG(lst.st_mode)) {  // (in place: the player's romfs.bin)
        char bad[128];
        return romfs_image_ok(linked.c_str(), bad, sizeof bad) ? "" : in_place_unreadable();
    }
    if (!linked.empty())  // (used in place: the player's own romfs/, runtime/services/fs.c)
        return file_exists(linked + "/System/Version.txt") ? "" : in_place_unreadable();
    if (!file_exists(root + "/romfs.bin")) return "Game data missing";
    char why[128];  // (a copy cut short: the game would abort at start, runtime/romfs_build.c)
    if (!romfs_image_ok((root + "/romfs.bin").c_str(), why, sizeof why)) return "Game data incomplete: set up the game files again";
    return "";
}

// The DLC's files mixed into the game's, copied or in place (romfs_build.h): said on the start screen, the game still
// starts. Two players' game stopped at a white screen after the intro with a romfs/ of 6,687 files too many (#615 #617).
// Looked at once a second, an image's list again when the file changes (its size, its time). The start screen's thread.
static bool dlc_mixed_in(const std::string &root, bool again = false) {
    static std::string for_root, seen;
    static double next;
    static off_t seen_size;
    static time_t seen_time;
    static bool mixed;
    double now = ImGui::GetTime();
    if (!again && for_root == root && now < next) return mixed;
    for_root = root, next = now + 1.0;
    std::string at = romfs_link_target(root);
    if (at.empty()) at = root + "/romfs.bin";
    struct stat st;
    if (stat(at.c_str(), &st) != 0) { seen.clear(); return mixed = false; }
    if (S_ISDIR(st.st_mode)) { seen.clear(); return mixed = file_exists(at + "/System/AocVersion.txt"); }
    if (seen != at || seen_size != st.st_size || seen_time != st.st_mtime) {
        seen = at, seen_size = st.st_size, seen_time = st.st_mtime;
        int fd = open(at.c_str(), O_RDONLY);
        mixed = fd >= 0 && romfs_image_has_dlc(fd);
        if (fd >= 0) close(fd);
    }
    return mixed;
}
static const char k_dlc_mixed[] = "The DLC's files are mixed into the game's";
static const char k_dlc_mixed_hint[] =
    "The game may stop at a white screen after the intro. Set up the game files again from a folder with only the game and "
    "its update, and install the DLC on its own in Settings > Files.";
// A mod's own code stopped the last start before the game began (#656): turned off (runtime/codemods.h)
static const char k_mod_code_off[] =
    "%s's own code stopped the game last time, so it was turned off. To try it again: Settings > Mods.";
static std::atomic<bool> g_dlc_mixed;  // the setup's romfs/ has them (while it runs: nothing to look at yet)

extern "C" bool native_wanted(void);  // (Native game code: nothing to build - runtime/native.c)

// "" = ready to play, else what is wrong
extern "C" void gamelib_absent_reason(const char *game_dir, char *out, size_t cap);  // (gamelib.c; not in gamelib.h:
                                                                                        //  it is in GAMELIB_ID)
static std::string check_game_files(const std::string &root) {
    std::string why = check_copied_files(root);
    if (why.empty() && !native_wanted() && !gamelib_present(root.c_str())) {
        static std::string logged;  // (the reason, once per change: #299)
        char reason[1400];
        gamelib_absent_reason(root.c_str(), reason, sizeof reason);
        if (logged != reason) {
            logged = reason;
            fprintf(stderr, "[launcher] the game code needs building: %s\n", reason);
        }
        return "The game code needs building";
    }
    return why;
}

// The game versions this app runs, and which of them are set up (their copied files there; checked again once a second)
static const int k_versions[] = {100, 160, 182, 190};
enum { N_VERSIONS = 4 };
static bool version_set_up(int i) {
    static bool set_up[N_VERSIONS];
    static double next;
    double now = ImGui::GetTime();
    if (now >= next) {
        next = now + 1.0;
        for (int k = 0; k < N_VERSIONS; k++) {
            char r[1024];
            set_up[k] = rt_version_root(k_versions[k], r, sizeof r) && check_copied_files(std::string(r) + "/extracted").empty();
        }
    }
    return set_up[i];
}

// ------------------------------------------------------------------ setup (background thread)
// The player brings their own game files: a folder holding exefs/ and romfs/. They're copied into the data root (APFS
// clones / hard links where the file system allows) and the data image the game reads is built from romfs/
// (runtime/romfs_build.c).
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_src;           // the picked folder
static std::string g_dest;          // the setup's: the picked files' version's extracted/ ("": this run's, g_root)
static int g_set_up_version;        // a setup that worked: the version it set up (another than this run's: a restart into it)
static std::string g_job;           // current setup step / result for the status line
static std::string g_job_hint;      // a failure: what to do about it (shown under it)
static std::string g_job_detail;    // a failure: its cause as the code saw it, untranslated ("can't read Pack/...")
static std::string g_fail_detail;   // (that cause, from the import thread, until its failure is set)
static bool g_busy, g_job_failed;
static bool g_confirm_delete;       // game-files page: "Delete the game files?" shown

static void set_job(const std::string &s, bool failed = false, const std::string &hint = "") {
    pthread_mutex_lock(&g_lock);
    g_job = s;
    g_job_failed = failed;
    g_job_hint = hint;
    g_job_detail.clear();
    pthread_mutex_unlock(&g_lock);
}

// A failure's cause on the screen too: before, "Setup didn't finish" alone, the cause only in Android's log
// (RedMagic 11 Air, 2026-10-24: a player can't read that)
static void set_job_detail(const std::string &d) {
    if (d.empty()) return;
    fprintf(stderr, "[launcher] setup failed: %s\n", d.c_str());
    pthread_mutex_lock(&g_lock);
    g_job_detail = d;
    pthread_mutex_unlock(&g_lock);
}

// Setup failures: a short headline and what to do next (also LARECOMP_LAUNCHER_SHOT=<f>:fail<1-6>, screenshots)
enum { FAIL_NOT_FOUND = 1, FAIL_UNUSABLE, FAIL_COPY, FAIL_VERSION, FAIL_MISSING, FAIL_BUILD };
static void set_failure(int k) {
    static const char *const head[] = {"", "No game files found in that folder", "Those files can't be used",
                                       "Setup didn't finish", "Wrong version of the game", "Game files incomplete",
                                       "The game code didn't build"};
    static const char *const hint[] = {
        "",
        "Choose the folder that holds the game files.",
        "Choose the folder that holds the game files.",
        "Make sure there's about 30 GB free and try again.",
        "BOTWRecompAndroid runs versions 1.0.0, 1.6.0, 1.8.2 and 1.9.0 of the game.",
        "Some files are missing. Choose the folder again; if it happens again, dump the game again.",
        "Try again: the build goes on where it stopped. If it keeps failing, report it on GitHub with the log."};
    if (k >= 1 && k <= 6) set_job(head[k], true, hint[k]);
}

// The romfs/ found against the exefs/ beside it (romfs_check_set): false = it doesn't go with it, the failure set (the
// versions only in its detail: the hints are translated whole)
static bool romfs_check_result(int r, const char *why, int nfiles, const char *version_txt) {
    if (r == ROMFS_SET_OTHER_VERSION) {
        set_job("Wrong version of the game", true,
                "The game data (romfs) and the game code (exefs) are from different versions. Choose a folder where both "
                "come from the same version.");
    } else if (r == ROMFS_SET_MISSING) {
        set_failure(FAIL_MISSING);
    } else if (r == ROMFS_SET_DAMAGED) {  // (a romfs.bin brought ready-made, romfs_check_image)
        set_job("Game data incomplete: copy romfs.bin again whole", true,
                "The romfs.bin in that folder can't be read whole. Copy it again from where it was made, or make it again.");
    } else {
        if (nfiles >= 0) fprintf(stderr, "[launcher] romfs: %d files, Version.txt %.16s\n", nfiles, version_txt[0] ? version_txt : "-");
        return true;
    }
    set_job_detail(why);
    return false;
}

static bool is_dir(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// exefs: the folder with main and main.npdm; romfs: the folder with Pack (the game's data root). Found
// in the picked folder or a few levels below it (dump tools nest them).
static void find_game(const std::string &dir, int depth, std::string &exefs, std::string &romfs, bool &unusable) {
    if (depth > 4 || (!exefs.empty() && !romfs.empty())) return;
    if (exefs.empty() && file_exists(dir + "/main") && file_exists(dir + "/main.npdm")) exefs = dir;
    if (romfs.empty() && is_dir(dir + "/Pack")) romfs = dir;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> sub;
    while (struct dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n[0] == '.') continue;
        std::string ext = n.size() > 4 ? n.substr(n.size() - 4) : "";
        for (auto &ch : ext) ch = (char)tolower((unsigned char)ch);
        if (ext == ".xci" || ext == ".nsp" || ext == ".nca" || ext == ".nsz" || ext == ".xcz") unusable = true;
        if (n != "Pack" && is_dir(dir + "/" + n)) sub.push_back(dir + "/" + n);
    }
    closedir(d);
    std::sort(sub.begin(), sub.end());
    for (auto &s : sub) find_game(s, depth + 1, exefs, romfs, unusable);
}

// progress (the overlay's bar): the romfs copy, then the image build - each about the size of romfs/ (Android: exefs/
// copied, then the image read straight from the picked romfs/ - one pass)
static std::atomic<unsigned long long> g_done, g_total;
// The bar: copying and the data image are the first tenth, building the game code (runtime/gamebuild.c) the rest
static unsigned long long g_phase_base;
static std::atomic<float> g_build_frac{-1};  // -1: not building
static bool g_copy_skipped;                  // (only the game code to build: the bar is all of that)
static void setup_progress(uint64_t done, uint64_t) { g_done = g_phase_base + done; }
#ifdef __ANDROID__
static void android_call(const char *method);
static void android_call_int(const char *method, int v);
#endif
static void build_progress(double f, const char *step) {
    g_build_frac = (float)f;
#ifdef __ANDROID__
    static int pct = -1;  // (the foreground service's notification, a whole percent at a time)
    int p = (int)(f * 100);
    if (p != pct) pct = p, android_call_int("buildServiceProgress", p);
#endif
    static const char *last;
    if (step != last) last = step, set_job(step);
}
static float extract_progress(void) {
    unsigned long long t = g_total, d = g_done;
    float b = g_build_frac, f = b >= 0 ? (g_copy_skipped ? b : 0.1f + 0.9f * b) : t ? 0.1f * (float)((double)d / (double)t) : 0;
    return f < 0 ? 0 : f > 0.99f ? 0.99f : f;
}

// Builds the game code from the copied files in dir (a few minutes); false = failed (the job line says so)
static bool build_game_code(const std::string &dir) {
    if (native_wanted()) return true;  // (the game's own code runs as it is)
    int cores = SDL_GetNumLogicalCPUCores(), ram_gb = SDL_GetSystemRAM() / 1024;
    GameBuildOpts o = {build_progress, cores < ram_gb - 2 ? cores : ram_gb - 2 > 1 ? ram_gb - 2 : 1};
    char why[256] = "";
    g_build_frac = 0;
#ifdef __ANDROID__
    android_call("buildServiceStart");  // (BuildService: on with the screen off or the app in the background)
#endif
    bool ok = gamebuild_run(dir.c_str(), &o, why, sizeof why);
#ifdef __ANDROID__
    android_call("buildServiceStop");
#endif
    if (!ok) {
        fprintf(stderr, "[launcher] game code: %s\n", why);
        std::string detail = why;
        struct statvfs fs;  // (free space named only when it is short)
        if (statvfs(dir.c_str(), &fs) == 0) {
            double gb = (double)fs.f_bavail * (double)fs.f_frsize / (1024.0 * 1024.0 * 1024.0);
            if (gb < 2.0) {
                char sp[96];
                snprintf(sp, sizeof sp, "; only %.1f GB free on the phone", gb);
                detail += sp;
            }
        }
        set_failure(FAIL_BUILD);
        set_job_detail(detail);
    }
    return ok;
}

// The setup's folder: the picked files' version's extracted/ (g_dest), else this run's
static std::string setup_dest(void) {
    pthread_mutex_lock(&g_lock);
    std::string d = g_dest.empty() ? g_root : g_dest;
    pthread_mutex_unlock(&g_lock);
    return d;
}

static void *extract_thread(void *) {
    std::string src, dest = setup_dest();
    pthread_mutex_lock(&g_lock);
    src = g_src;
    pthread_mutex_unlock(&g_lock);
    g_done = 0, g_total = 0, g_phase_base = 0, g_build_frac = -1, g_copy_skipped = false;
    std::string exefs, romfs;
    bool unusable = false;  // (game packages rather than its files)
    bool ok = false;
#ifdef __ANDROID__
    extern std::atomic<bool> g_android_imported;
    if (g_android_imported.exchange(false)) {  // (the activity copied exefs/ and built romfs.bin: below) the code -
        // unless the picked folder brought it built already for this app (its id: runtime/gamelib.c)
        if (gamelib_present(dest.c_str())) fprintf(stderr, "[launcher] game code from the picked folder\n");
        else if (!build_game_code(dest)) goto done;
        goto check;
    }
#endif
    if (src.empty() && check_copied_files(dest).empty()) {  // copied already (an update needs new game code)
        g_copy_skipped = true;
        if (!build_game_code(dest)) goto done;
        goto check;
    }
    set_job("Looking for the game files...");
    find_game(src, 0, exefs, romfs, unusable);
    if (exefs.empty() || romfs.empty()) { set_failure(unusable ? FAIL_UNUSABLE : FAIL_NOT_FOUND); goto done; }
    {   // into that version's own folder (runtime/paths.h)
        int v = main_version(exefs + "/main");
        char vr[1024];
        if (v <= 0 || !rt_version_root(v, vr, sizeof vr)) { set_failure(FAIL_VERSION); goto done; }
        char why[256] = "";
        int r = romfs_check_dir(v, romfs.c_str(), why, sizeof why);
        if (!romfs_check_result(r, why, -1, "")) goto done;  // (before an earlier setup is removed)
        g_dlc_mixed = file_exists(romfs + "/System/AocVersion.txt");
        mkdir(vr, 0755);
        dest = std::string(vr) + "/extracted";
    }
    {
        // (the picked folder can't be BOTWRecompAndroid's own copy: setting up again deletes that first)
        char a[4096], b[4096];
        mkdir(dest.c_str(), 0755);
        if (realpath(exefs.c_str(), a) && realpath(dest.c_str(), b) && !strncmp(a, b, strlen(b)) &&
            (a[strlen(b)] == '/' || a[strlen(b)] == '\\' || !a[strlen(b)])) {
            set_failure(FAIL_NOT_FOUND);
            goto done;
        }
        rt_remove_game_files_for_setup(dest.c_str());  // (an earlier or interrupted setup's; its compiled objects stay)
        mkdir(dest.c_str(), 0755);
        unsigned long long rbytes = romfs_dir_bytes(romfs.c_str());
        g_total = 2 * rbytes;
        set_job("Copying the game files...");
        if (!romfs_copy_tree(exefs.c_str(), (dest + "/exefs").c_str(), NULL) ||
            !romfs_copy_tree(romfs.c_str(), (dest + "/romfs").c_str(), setup_progress)) {
            set_failure(FAIL_COPY);
            goto done;
        }
        g_phase_base = rbytes, g_done = rbytes;
        set_job("Building the game data image...");
        char why[256] = "";
        if (!romfs_build((dest + "/romfs").c_str(), (dest + "/romfs.bin").c_str(), setup_progress, why, sizeof why)) {
            fprintf(stderr, "[launcher] romfs image: %s\n", why);
            set_failure(FAIL_COPY);
            set_job_detail(why);
            goto done;
        }
        if (!build_game_code(dest)) goto done;
    }
check:
    {
        std::string why = check_game_files(dest);
        ok = why.empty();
        if (ok) set_job("Game files ready.");
        else set_failure(why.find("version") != std::string::npos ? FAIL_VERSION : FAIL_MISSING);
    }
done:
    pthread_mutex_lock(&g_lock);
    g_busy = false;
    g_set_up_version = ok ? rt_game_dir_version(dest.c_str()) : 0;
    g_dest.clear();
    pthread_mutex_unlock(&g_lock);
    g_dlc_mixed = false;  // (the set up files are looked at from here on: dlc_mixed_in)
    return NULL;
}

#ifdef __ANDROID__
// ------------------------------------------------------------------ Android: the system's pickers (SAF)
// Android has no POSIX path to a folder the player picks: BOTWRecompAndroidActivity opens the system's folder picker, finds
// exefs/ and romfs/ in the picked folder (a few levels down too, as find_game), tells the game version with
// nativeGameVersion, copies exefs/ into that version's folder (nativeImportBegin: g_dest) and builds romfs.bin straight
// from the picked romfs/ (nativeBuildRomfs:
// no copy of its ~15 GB first; only the movies, opened by path, stay loose - LASRecompAndroid's), then the setup goes
// on as on the desktop with the game code (runtime/gamebuild.c, on the phone itself). The Vulkan driver is
// picked the same way (a Turnip .zip, copied to the drivers folder the activity loads from at start).
#include <jni.h>
std::atomic<bool> g_android_imported{false};
static std::string g_driver_msg;
static bool g_driver_restart;  // (the message asks for a restart: a Restart now button beside it)

static void android_call(const char *method) {  // a static method of the activity
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, method, "()V");
    if (m) env->CallStaticVoidMethod(c, m);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
}

// Android 11+: the access to all files (BOTWRecompAndroidActivity.allFilesAccess); asked at most once a second
static bool android_all_files(void) {
    static bool ok = true;
    static Uint64 next;
    Uint64 now = SDL_GetTicks();
    if (now < next) return ok;
    next = now + 1000;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return ok;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "allFilesAccess", "()Z");
    if (m) ok = env->CallStaticBooleanMethod(c, m) != JNI_FALSE;
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    return ok;
}

// The app closed and opened again, the settings saved first (the menu's options read once as it starts: menu.mm)
void launcher_restart_app(void) {
    settings_save();
    android_call("restartApp");
}

// Video > Frame generation > Import Lossless.dll: the system's file picker, a copy into the app's files
// (BOTWRecompAndroidActivity importLsfgDll), then nativeLsfgImported - the result for the menu
extern "C" void vk_fg_dll_imported(void);  // (vulkan/lsfg/lsfg_present.c)
static std::string g_lsfg_msg;  // (g_lock)
void launcher_pick_lsfg_dll(void) { android_call("pickLsfgDll"); }
std::string launcher_lsfg_import_msg(void) {
    pthread_mutex_lock(&g_lock);
    std::string m = g_lsfg_msg;
    pthread_mutex_unlock(&g_lock);
    return m;
}
extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeLsfgImported(JNIEnv *env, jclass,
                                                                                                        jint result, jstring detail) {
    const char *t = env->GetStringUTFChars(detail, NULL);
    std::string d = t ? t : "";
    if (t) env->ReleaseStringUTFChars(detail, t);
    char msg[700];
    if (result == 0) snprintf(msg, sizeof msg, tr("Lossless.dll imported: %s"), d.c_str());
    else if (result == 1) msg[0] = 0;
    else snprintf(msg, sizeof msg, tr("That didn't work: %s"), d.c_str());
    fprintf(stderr, "[lsfg] import: %s\n", result == 0 ? d.c_str() : result == 1 ? "cancelled" : msg);
    if (result == 0) vk_fg_dll_imported();
    pthread_mutex_lock(&g_lock);
    g_lsfg_msg = msg;
    pthread_mutex_unlock(&g_lock);
}

static void android_call_int(const char *method, int v) {  // (one int argument)
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, method, "(I)V");
    if (m) env->CallStaticVoidMethod(c, m, (jint)v);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
}

// A content:// URI the SDL dialog picked (Import fonts): its name, and a copy of it at an absolute path
// (BOTWRecompAndroidActivity documentName / copyDocument)
static std::string android_document_name(const std::string &uri) {
    std::string v;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return v;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "documentName", "(Ljava/lang/String;)Ljava/lang/String;");
    jstring u = env->NewStringUTF(uri.c_str());
    jstring s = m ? (jstring)env->CallStaticObjectMethod(c, m, u) : NULL;
    if (env->ExceptionCheck()) { env->ExceptionClear(); s = NULL; }
    if (s) {
        const char *t = env->GetStringUTFChars(s, NULL);
        if (t) v = t, env->ReleaseStringUTFChars(s, t);
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(u);
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    return v;
}

static bool android_copy_document(const std::string &uri, const std::string &dst) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return false;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "copyDocument", "(Ljava/lang/String;Ljava/lang/String;)Z");
    jstring u = env->NewStringUTF(uri.c_str()), d = env->NewStringUTF(dst.c_str());
    bool ok = m && env->CallStaticBooleanMethod(c, m, u, d);
    if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
    env->DeleteLocalRef(u);
    env->DeleteLocalRef(d);
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    return ok;
}

// The log file (Driver compatibility; runtime/platform/android.c): written to a folder the player picks
// (BOTWRecompAndroidActivity pickLogFolder / openLog), where a file manager can open it - Android/data/ is out of its reach
extern "C" void android_log_file(bool on);
extern "C" bool vk_adreno_8xx(const char *name);  // (Driver compatibility's Automatic: runtime/nvn/vulkan/device.c)
extern "C" bool vk_fifo_auto(const char *name);  // (the present mode's Automatic, #367)
extern "C" bool vk_turnip_heap_on(int setting);
extern "C" bool vk_turnip_heap_ram_off(void);  // (an Adreno 6xx with 8 GB or less: #520)
extern "C" bool vk_lrz_at_start(void);
extern "C" bool vk_dyn_render_supported(void);
extern "C" bool vk_dyn_render_auto(void);
extern "C" bool vk_dyn_render_at_start(void);
extern "C" const char *vk_driver_env_at_start(void);
extern "C" bool vk_heap_file_possible(void);
extern "C" const char *vk_gpu_name(void);
extern "C" const char *vk_driver_rejected(void);  // (runtime/nvn/vulkan/android_driver.c)
extern "C" const char *vk_driver_desc(void);      // (its own name and version: runtime/nvn/vulkan/device.c)
extern "C" bool vk_driver_is_turnip(void);
extern "C" bool vk_driver_is_mali(void);
extern "C" const char *vk_gpu_desc(void);  // ("Adreno (TM) 830 - Turnip")
static std::string g_log_folder;  // its name ("Download/BOTWRecomp"), "" with none
static bool g_log_folder_read;

static std::string app_version() {  // BOTWRecompAndroidActivity.appVersion, asked once ("0.2.0-beta")
    static std::string v;
    static bool read;
    if (read) return v;
    read = true;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return v;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "appVersion", "()Ljava/lang/String;");
    jstring s = m ? (jstring)env->CallStaticObjectMethod(c, m) : NULL;
    if (env->ExceptionCheck()) { env->ExceptionClear(); s = NULL; }
    if (s) {
        const char *t = env->GetStringUTFChars(s, NULL);
        if (t) v = t, env->ReleaseStringUTFChars(s, t);
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    return v;
}
extern "C" const char *launcher_app_version(void) {  // (hle/benchmark.c)
    static std::string v = app_version();
    return v.c_str();
}

// ---- Controls > Search for controller (#642): what Android lists as a gamepad / joystick against what the game uses.
// BOTWRecompAndroidActivity.findControllers also makes SDL's Java side look at the devices again.
static std::string g_ctl_android, g_ctl_game;
static int g_ctl_state;  // 0 not searched, 1 Android sees none, 2 Android sees some and the game uses none, 3 the game uses one, 4 the list is unreadable
extern "C" void controller_search(void) {
    std::string raw;
    bool ok = false;
    if (JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv()) {
        if (jobject act = (jobject)SDL_GetAndroidActivity()) {
            jclass c = env->GetObjectClass(act);
            jmethodID m = env->GetStaticMethodID(c, "findControllers", "()Ljava/lang/String;");
            jstring s = m ? (jstring)env->CallStaticObjectMethod(c, m) : NULL;
            if (env->ExceptionCheck()) { env->ExceptionClear(); s = NULL; }
            if (s) {
                const char *t = env->GetStringUTFChars(s, NULL);
                if (t) raw = t, ok = true, env->ReleaseStringUTFChars(s, t);
                env->DeleteLocalRef(s);
            }
            env->DeleteLocalRef(c);
            env->DeleteLocalRef(act);
        }
    }
    // the game's side: the gamepads SDL has (the ones the game reads: input_pad_usable), and the joysticks it has no mapping for
    std::string game, nomap;
    int ngame = 0;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) {
        if (!input_pad_usable(ids[i])) continue;
        const char *nm = SDL_GetGamepadNameForID(ids[i]);
        char b[160];
        snprintf(b, sizeof b, "%s%s (%04x:%04x)", ngame ? ", " : "", nm ? nm : "?", SDL_GetGamepadVendorForID(ids[i]), SDL_GetGamepadProductForID(ids[i]));
        game += b, ngame++;
    }
    SDL_free(ids);
    ids = SDL_GetJoysticks(&n);
    for (int i = 0; ids && i < n; i++) {
        if (SDL_IsGamepad(ids[i])) continue;
        const char *nm = SDL_GetJoystickNameForID(ids[i]);
        char b[160];
        snprintf(b, sizeof b, "%s%s (%04x:%04x)", nomap.empty() ? "" : ", ", nm ? nm : "?", SDL_GetJoystickVendorForID(ids[i]), SDL_GetJoystickProductForID(ids[i]));
        nomap += b;
    }
    SDL_free(ids);
    const int nusable = ngame;
    // Android's side: one line per device ("name TAB vendor:product TAB axes"); one without axes is no controller to play
    // with (the game leaves it out too, input_pad_usable)
    std::string android;
    int nandroid = 0;
    for (size_t p = 0; p < raw.size();) {
        size_t e = raw.find('\n', p);
        if (e == std::string::npos) e = raw.size();
        std::string line = raw.substr(p, e - p);
        p = e + 1;
        size_t t1 = line.find('\t'), t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        if (atoi(line.c_str() + t2 + 1) == 0) continue;
        android += (nandroid++ ? ", " : "") + line.substr(0, t1) + " (" + line.substr(t1 + 1, t2 - t1 - 1) + ")";
    }
    pthread_mutex_lock(&g_lock);
    g_ctl_android = android, g_ctl_game = nusable == 0 ? nomap : game;  // (none the game uses: the ones SDL lists without a gamepad mapping)
    g_ctl_state = !ok ? 4 : nandroid == 0 ? 1 : nusable == 0 ? 2 : 3;
    pthread_mutex_unlock(&g_lock);
    fprintf(stderr, "[launcher] controller search: android='%s' game=%d (%s) sdl-without-mapping='%s'\n", android.c_str(), nusable, game.c_str(), nomap.c_str());
}
// state as above; the names Android lists / the game uses (valid until the next search)
extern "C" int controller_search_state(const char **android, const char **game) {
    pthread_mutex_lock(&g_lock);
    int s = g_ctl_state;
    if (android) *android = g_ctl_android.c_str();
    if (game) *game = g_ctl_game.c_str();
    pthread_mutex_unlock(&g_lock);
    return s;
}
extern "C" void controller_open_bluetooth_settings(void) { android_call("openBluetoothSettings"); }

static void log_folder_read() {  // (BOTWRecompAndroidActivity.logFolderName, once: then from each pick)
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "logFolderName", "()Ljava/lang/String;");
    jstring s = m ? (jstring)env->CallStaticObjectMethod(c, m) : NULL;
    if (env->ExceptionCheck()) { env->ExceptionClear(); s = NULL; }
    if (s) {
        const char *t = env->GetStringUTFChars(s, NULL);
        pthread_mutex_lock(&g_lock);
        g_log_folder = t ? t : "";
        pthread_mutex_unlock(&g_lock);
        if (t) env->ReleaseStringUTFChars(s, t);
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeLogFolderPicked(JNIEnv *env, jclass, jstring name) {
    const char *t = env->GetStringUTFChars(name, NULL);
    pthread_mutex_lock(&g_lock);
    if (t && *t) g_log_folder = t;  // ("": cancelled - the folder before stays)
    pthread_mutex_unlock(&g_lock);
    if (t) env->ReleaseStringUTFChars(name, t);
    if (g_settings.log_file) android_log_file(true);  // (the file moves to the folder, with this run's lines so far)
}

// Saves (Settings > Saves; BOTWRecompAndroidActivity importSave / exportSave): this version's save_0, and the result
static std::string g_save_msg;  // (g_lock) the last import's or export's, shown under the buttons
static bool g_save_failed, g_save_busy;
static int g_save_copies = -1;  // (g_lock) 1: a copy of the saves from before an import is there (Restore shown), 0: none, -1: look

// Is there a save_0.before-import* folder beside this version's save_0 (BOTWRecompAndroidActivity installSave)?
static bool save_copy_exists() {
    char r[1024];
    if (!rt_version_root(rt_game_version(), r, sizeof r)) return false;
    std::string dir = std::string(r) + "/save";
    DIR *d = opendir(dir.c_str());
    if (!d) return false;
    bool found = false;
    while (struct dirent *e = readdir(d))
        if (!strncmp(e->d_name, "save_0.before-import", 20)) found = true;
    closedir(d);
    return found;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeSaveDir(JNIEnv *env, jclass) {
    char r[1024];
    std::string d = rt_version_root(rt_game_version(), r, sizeof r) ? std::string(r) + "/save/save_0" : "";
    return env->NewStringUTF(d.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeSaveDone(JNIEnv *env, jclass,
                                                                                                    jint result, jstring detail) {
    const char *t = env->GetStringUTFChars(detail, NULL);
    std::string d = t ? t : "";
    if (t) env->ReleaseStringUTFChars(detail, t);
    char msg[600];
    switch (result) {
    case 0:
        if (d.empty()) snprintf(msg, sizeof msg, "%s", tr("Saves imported."));
        else snprintf(msg, sizeof msg, tr("Saves imported. A copy of the ones before was kept as %s: Restore previous saves brings it back."), d.c_str());
        break;
    case 5:
        if (d.empty()) snprintf(msg, sizeof msg, "%s", tr("Saves restored."));
        else snprintf(msg, sizeof msg, tr("Saves restored. The ones before are kept as %s."), d.c_str());
        break;
    case 6: snprintf(msg, sizeof msg, tr("Saves imported. The ones before are the same as the copy %s, which stays."), d.c_str()); break;
    case 7: snprintf(msg, sizeof msg, "%s", tr("There are no saves from before an import to restore.")); break;
    case 1: snprintf(msg, sizeof msg, tr("Saves exported to %s."), d.c_str()); break;
    case 2: msg[0] = 0; break;
    case 3: snprintf(msg, sizeof msg, "%s", tr("No BOTW save there: look for the one that holds 0, 1, 2... and option.sav.")); break;
    default: snprintf(msg, sizeof msg, tr("That didn't work: %s"), d.c_str()); break;
    }
    pthread_mutex_lock(&g_lock);
    g_save_msg = msg, g_save_failed = result == 3 || result == 4 || result == 7, g_save_busy = false;
    g_save_copies = -1;  // (a copy was made or taken: look again)
    pthread_mutex_unlock(&g_lock);
}

// Settings export / import (Files > Settings, Controls > Touch layout; runtime/settings.c): the activity reads and
// writes the picked file, the values are applied here, on the thread that draws the menu - never on the activity's
extern "C" void touch_layout_replaced(void);  // ui/touch_controls.mm
static std::string g_cfg_msg;                 // (g_lock) the last one's result, shown where it was asked for
static std::string g_cfg_in, g_cfg_out;       // (g_lock) the picked file's bytes, not yet applied; the export's text
static bool g_cfg_failed, g_cfg_busy, g_cfg_have_in;
static bool g_cfg_layout;                     // (g_lock) asked on the Controls page: the buttons, with no question
static bool g_cfg_ask;                        // "everything or the buttons?" is up, about g_cfg_file (draw thread only)
static std::string g_cfg_file;
static int g_cfg_undo = -1;                   // (draw thread) 1: there is an import to undo, 0: none, -1: look

static void cfg_say(const std::string &msg, bool failed) {
    pthread_mutex_lock(&g_lock);
    g_cfg_msg = msg, g_cfg_failed = failed, g_cfg_busy = false;
    pthread_mutex_unlock(&g_lock);
}

// an import's or undo's result (settings.h SETTINGS_IO_*)
static void cfg_result(int r, const char *ok) {
    static const char *const why[] = {"", "That isn't a settings file of this app.",
                                      "That file is too big to be a settings file.", "Couldn't read that file.",
                                      "Couldn't write the settings."};
    cfg_say(tr(r == SETTINGS_IO_OK ? ok : why[r]), r != SETTINGS_IO_OK);
}

static void cfg_apply(const std::string &file, bool layout_only) {
    bind_capture_cancel();
    int r = settings_import(file.data(), file.size(), layout_only);
    touch_layout_replaced();
    g_cfg_undo = -1;
    cfg_result(r, layout_only ? "Touch layout imported." : "Settings imported.");
}

// A file picked from this page: the buttons applied at once (the Controls page), else the question asked
static void cfg_take(bool layout_page) {
    std::string file;
    pthread_mutex_lock(&g_lock);
    bool take = g_cfg_have_in && g_cfg_layout == layout_page;
    if (take) file.swap(g_cfg_in), g_cfg_have_in = false;
    pthread_mutex_unlock(&g_lock);
    if (!take) return;
    int r = settings_import_check(file.data(), file.size());
    if (r != SETTINGS_IO_OK) cfg_result(r, "");
    else if (layout_page) cfg_apply(file, true);
    else g_cfg_file.swap(file), g_cfg_ask = true, cfg_say("", false);
}

static void cfg_pick(const char *method, bool layout_page, const std::string &out = "") {
    pthread_mutex_lock(&g_lock);
    g_cfg_busy = true, g_cfg_have_in = false, g_cfg_layout = layout_page, g_cfg_msg.clear(), g_cfg_out = out;
    pthread_mutex_unlock(&g_lock);
    android_call(method);
}

static void cfg_export(void) {
    size_t n = 0;
    char *text = settings_export_text(&n);
    if (text) cfg_pick("pickSettingsExport", false, std::string(text, n));
    else cfg_say(tr("Couldn't write the file."), true);
    free(text);
}

static void cfg_rows(void) {  // Files > Settings
    cfg_take(false);
    pthread_mutex_lock(&g_lock);
    std::string msg = g_cfg_layout ? "" : g_cfg_msg;
    bool failed = g_cfg_failed, busy = g_cfg_busy;
    pthread_mutex_unlock(&g_lock);
    if (busy) opt_disable_next();
    if (opt_button("Export settings", "Saves your settings, button bindings and touch layout as a file where you "
                   "choose, to keep or share. Co-op names and addresses, mods and driver options are left out.", "Export"))
        cfg_export();
    if (busy) opt_disable_next();
    if (opt_button("Import settings", "Takes a file exported here (or a botwrecompandroid.ini): everything, or only "
                   "the touch buttons. The settings you have now are kept and can be brought back.", "Import"))
        cfg_pick("pickSettingsImport", false);
    if (g_cfg_undo < 0) g_cfg_undo = settings_undo_available();
    if (g_cfg_undo > 0) {
        if (busy) opt_disable_next();
        if (opt_button("Undo the last import", "Brings back the settings from before the last import.", "Undo")) {
            bind_capture_cancel();
            int r = settings_undo_import();
            touch_layout_replaced();
            g_cfg_undo = -1;
            cfg_result(r, "Import undone.");
        }
    }
    opt_group_end();
    if (!msg.empty()) ui::notice(msg.c_str(), failed);

    if (g_cfg_ask && !ImGui::IsPopupOpen("##cfg_import")) ImGui::OpenPopup("##cfg_import");
    if (!ui::modal_begin("##cfg_import")) return;
    ui::modal_title("Import settings");
    ui::modal_body("What should be brought from this file? The settings you have now are kept, so the import can be "
                   "undone.");
    int pick = 0;  // -1 cancel, 1 everything, 2 the buttons
    ui::actions_begin();
    ui::actions_next("Cancel", ui::B_SECONDARY);
    if (ui::button("Cancel", ui::B_SECONDARY)) pick = -1;
    ui::actions_next("Only the touch layout", ui::B_SECONDARY);
    if (ui::button("Only the touch layout", ui::B_SECONDARY)) pick = 2;
    ui::actions_next("Everything", ui::B_PRIMARY);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ui::button("Everything", ui::B_PRIMARY)) pick = 1;
    ui::actions_end();
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) pick = -1;
    if (pick) {
        if (pick > 0) cfg_apply(g_cfg_file, pick == 2);
        g_cfg_ask = false, g_cfg_file.clear();
        ImGui::CloseCurrentPopup();
    }
    ui::modal_end();
}

extern "C" void settings_io_touch_row(void) {  // Controls > Touch layout (ui/controls_ui.mm)
    cfg_take(true);
    pthread_mutex_lock(&g_lock);
    std::string msg = g_cfg_layout ? g_cfg_msg : "";
    bool busy = g_cfg_busy;
    pthread_mutex_unlock(&g_lock);
    std::string desc = tr("Takes only the touch buttons from a settings file: their places, sizes and opacity. "
                          "Nothing else changes.");
    if (!msg.empty()) desc += "\n\n" + msg;
    if (busy) opt_disable_next();
    if (opt_button("Import touch layout", desc.c_str(), "Import")) cfg_pick("pickSettingsImport", true);
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeSettingsText(
        JNIEnv *env, jclass) {
    pthread_mutex_lock(&g_lock);
    std::string out = g_cfg_out;
    pthread_mutex_unlock(&g_lock);
    jbyteArray a = env->NewByteArray((jsize)out.size());
    if (a) env->SetByteArrayRegion(a, 0, (jsize)out.size(), (const jbyte *)out.data());
    return a;
}

extern "C" JNIEXPORT void JNICALL
Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeSettingsRead(
        JNIEnv *env, jclass, jbyteArray data) {
    std::string in((size_t)env->GetArrayLength(data), '\0');
    env->GetByteArrayRegion(data, 0, (jsize)in.size(), (jbyte *)&in[0]);
    pthread_mutex_lock(&g_lock);
    g_cfg_in.swap(in), g_cfg_have_in = true, g_cfg_busy = false;
    pthread_mutex_unlock(&g_lock);
}

// 0 exported (detail: the file's name), 1 cancelled, 2 couldn't read, 3 couldn't write
extern "C" JNIEXPORT void JNICALL
Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeSettingsDone(
        JNIEnv *env, jclass, jint result, jstring detail) {
    const char *t = env->GetStringUTFChars(detail, NULL);
    char msg[600] = "";
    if (result == 0) snprintf(msg, sizeof msg, tr("Settings exported to %s."), t ? t : "");
    else if (result == 2) snprintf(msg, sizeof msg, "%s", tr("Couldn't read that file."));
    else if (result == 3) snprintf(msg, sizeof msg, "%s", tr("Couldn't write the file."));
    if (t) env->ReleaseStringUTFChars(detail, t);
    cfg_say(msg, result >= 2);
}

// The game version of the picked main module's first bytes (game_version_of_build: 0 = not one this app runs)
extern "C" JNIEXPORT jint JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeGameVersion(JNIEnv *env, jclass, jbyteArray head) {
    if (env->GetArrayLength(head) < 0x48) return 0;
    jbyte b[8];
    env->GetByteArrayRegion(head, 0x40, 8, b);
    return game_version_of_build((const uint8_t *)b);
}

// The picked folder is searched (the activity's import thread, through the file provider: it can take a while) - before,
// nothing on the screen moved until the copy began (issue #17). nativeImportBegin or nativeImportDone follows.
// (the folders searched so far: shown in place of the 0% - a big folder picked, Download or the storage's root, kept it
// at 0% long enough to look stuck, #373)
static std::atomic<int> g_searched;
extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportSearched(JNIEnv *, jclass, jint n) {
    g_searched = n;
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportLooking(JNIEnv *, jclass) {
    g_searched = 0;
    pthread_mutex_lock(&g_lock);
    g_busy = true;
    pthread_mutex_unlock(&g_lock);
    set_job("Looking for the game files...");
}

// The import of that version's files begins: its own extracted/ (runtime/paths.h), emptied of an earlier setup - its
// path back, for the activity to copy exefs/ into
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportBegin(JNIEnv *env, jclass, jstring name,
                                                                                                         jint version) {
    const char *n = env->GetStringUTFChars(name, NULL);
    char vr[1024] = "";
    bool own = rt_version_root(version, vr, sizeof vr);
    std::string dest = own ? std::string(vr) + "/extracted" : g_root;
    pthread_mutex_lock(&g_lock);
    g_busy = true;
    g_src = n ? n : "";
    g_dest = dest;
    pthread_mutex_unlock(&g_lock);
    if (n) env->ReleaseStringUTFChars(name, n);
    rt_remove_game_files_for_setup(dest.c_str());  // (an earlier or interrupted setup's; its compiled objects stay)
    if (own) mkdir(vr, 0755);
    mkdir(dest.c_str(), 0755);
    g_done = 0, g_total = 0, g_phase_base = 0, g_build_frac = -1, g_copy_skipped = false;
    set_job("Copying the game files...");
    return env->NewStringUTF(dest.c_str());
}

// The picked romfs/'s files (relative paths) and its System/Version.txt's first bytes against the picked exefs/'s
// version, before nativeImportBegin: a folder that can't be used leaves an earlier setup alone. false = the failure is
// set (nativeImportDone(6) follows)
extern "C" JNIEXPORT jboolean JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeCheckRomfs(JNIEnv *env, jclass, jint version,
                                                                                                         jobjectArray paths, jstring version_txt) {
    int n = env->GetArrayLength(paths);
    std::vector<std::string> keep(n);
    std::vector<const char *> p(n);
    for (int i = 0; i < n; i++) {
        jstring s = (jstring)env->GetObjectArrayElement(paths, i);
        const char *c = env->GetStringUTFChars(s, NULL);
        keep[i] = c ? c : "";
        if (c) env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        p[i] = keep[i].c_str();
    }
    const char *t = version_txt ? env->GetStringUTFChars(version_txt, NULL) : NULL;
    std::string txt = t ? t : "";
    if (t) env->ReleaseStringUTFChars(version_txt, t);
    char why[256] = "";
    int r = romfs_check_set(version, p.data(), n, txt.c_str(), why, sizeof why);
    while (!txt.empty() && (txt.back() == '\n' || txt.back() == '\r' || txt.back() == ' ')) txt.pop_back();
    if (!romfs_check_result(r, why, n, txt.c_str())) return false;
    bool dlc = false;
    for (const char *path : p) dlc |= romfs_path_is_dlc(path);
    if (dlc) fprintf(stderr, "[launcher] the DLC's files are mixed into that romfs/\n");
    g_dlc_mixed = dlc;
    return true;
}

static bool keep_loose(const char *rel);

// A romfs.bin brought ready-made (the picked folder: exefs/ and romfs.bin - made on a PC from the game's own files, no
// 41,000 files to copy through the file provider): nativeCheckRomfs for it, its descriptor (closed here) read from its
// own tables and System/Version.txt. false = the failure is set (nativeImportDone(6) follows)
extern "C" JNIEXPORT jboolean JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeCheckRomfsImage(JNIEnv *, jclass,
                                                                                                              jint version, jint fd) {
    char why[256] = "";
    int r = romfs_check_image(version, fd, why, sizeof why);
    bool dlc = r == ROMFS_SET_OK && romfs_image_has_dlc(fd);
    close(fd);
    if (r != ROMFS_SET_OK) fprintf(stderr, "[launcher] romfs.bin: %s\n", why);
    if (!romfs_check_result(r, why, -1, "")) return false;
    if (dlc) fprintf(stderr, "[launcher] the DLC's files are mixed into that romfs.bin\n");
    g_dlc_mixed = dlc;
    return true;
}

// The few files the runtime opens by path (keep_loose: the movies), out of a ready-made romfs.bin (its descriptor,
// closed here) into this setup's romfs/. NULL, or why it failed.
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImageLoose(JNIEnv *env, jclass, jint fd) {
    set_job("Taking the movies out of the game data...");
    std::string romfs = setup_dest() + "/romfs";
    mkdir(romfs.c_str(), 0755);
    char why[256] = "";
    bool ok = romfs_image_extract(fd, romfs.c_str(), keep_loose, why, sizeof why);
    close(fd);
    if (ok) return NULL;
    fprintf(stderr, "[launcher] romfs.bin's movies: %s\n", why);
    pthread_mutex_lock(&g_lock);
    g_fail_detail = why;  // (nativeImportDone(5) follows)
    pthread_mutex_unlock(&g_lock);
    return env->NewStringUTF(why);
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportProgress(JNIEnv *, jclass, jlong done, jlong total) {
    g_total = (unsigned long long)total;  // (exefs/ copied, then the data image read straight from romfs/: one pass)
    g_done = (unsigned long long)done;
}

// The few romfs/ files the runtime opens by path rather than through romfs.bin: the movies (hle/movie.c). Only these
// stay loose.
static bool keep_loose(const char *rel) {
    size_t n = strlen(rel);
    return !strncmp(rel, "Movie/", 6) || (n > 5 && !strcmp(rel + n - 5, ".webm"));
}

// Called by the activity's import thread with romfs/'s files (relative paths, sizes): romfs.bin straight from the
// picked folder - each file's descriptor from openRomfsFile(index) - and the loose few beside it. Returns NULL, or why
// it failed.
struct RomfsJni { JNIEnv *env; jobject act; jmethodID open; };
static int romfs_jni_open(void *ctx, int index) {
    RomfsJni *j = (RomfsJni *)ctx;
    int fd = j->env->CallIntMethod(j->act, j->open, (jint)index);
    if (j->env->ExceptionCheck()) { j->env->ExceptionClear(); return -1; }
    return fd;
}
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeBuildRomfs(
        JNIEnv *env, jobject act, jobjectArray paths, jlongArray sizes) {
    int n = env->GetArrayLength(paths);
    std::vector<std::string> keep_alive(n);
    std::vector<RomfsEntry> entries(n);
    std::vector<jlong> sz(n);
    if (n) env->GetLongArrayRegion(sizes, 0, n, sz.data());
    for (int i = 0; i < n; i++) {
        jstring s = (jstring)env->GetObjectArrayElement(paths, i);
        const char *c = env->GetStringUTFChars(s, NULL);
        keep_alive[i] = c ? c : "";
        if (c) env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        entries[i] = {keep_alive[i].c_str(), (uint64_t)sz[i]};
    }
    jclass cls = env->GetObjectClass(act);
    RomfsJni j = {env, act, env->GetMethodID(cls, "openRomfsFile", "(I)I")};
    env->DeleteLocalRef(cls);
    if (!j.open) { env->ExceptionClear(); return env->NewStringUTF("Internal error: openRomfsFile missing."); }
    set_job("Building the game data image...");
    g_phase_base = g_done;  // (exefs/ copied: the image's bytes follow)
    char why[256] = "";
    std::string dest = setup_dest(), romfs = dest + "/romfs";
    mkdir(romfs.c_str(), 0755);
    bool ok = romfs_build_entries(entries.data(), n, romfs_jni_open, &j, (dest + "/romfs.bin").c_str(),
                                  romfs.c_str(), keep_loose, setup_progress, why, sizeof why);
    if (ok) return NULL;
    fprintf(stderr, "[launcher] romfs image: %s\n", why);
    const char *what = why[0] ? why : "Could not build the game data image. Check free storage and try again.";
    pthread_mutex_lock(&g_lock);
    g_fail_detail = what;  // (nativeImportDone(5) follows)
    pthread_mutex_unlock(&g_lock);
    return env->NewStringUTF(what);
}

// The DLC (Settings > DLC; BOTWRecompAndroidActivity importDlc): its image built as romfs.bin is, at
// <1.0.0's data root>/dlc/aoc.bin (services/fs.c fs_aoc_image), the movies loose in dlc/romfs (hle/movie.c)
static std::string g_dlc_msg;  // (g_lock) the last install's result
extern "C" const char *fs_aoc_image(void);  // (runtime/services/fs.c: the DLC image, NULL when not set up or damaged)
extern "C" bool fs_aoc_damaged(char *why, size_t why_size);  // (a DLC file there that can't be used)
static bool g_dlc_failed, g_dlc_busy;
static std::atomic<float> g_dlc_frac{-1};
static std::string dlc_dir(void) {
    char r[1024];
    return rt_version_root(100, r, sizeof r) ? std::string(r) + "/dlc" : std::string();
}
static void dlc_progress(uint64_t done, uint64_t total) { g_dlc_frac = total ? (float)((double)done / (double)total) : 0; }
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeBuildDlc(
        JNIEnv *env, jobject act, jobjectArray paths, jlongArray sizes) {
    int n = env->GetArrayLength(paths);
    std::vector<std::string> keep_alive(n);
    std::vector<RomfsEntry> entries(n);
    std::vector<jlong> sz(n);
    if (n) env->GetLongArrayRegion(sizes, 0, n, sz.data());
    for (int i = 0; i < n; i++) {
        jstring s = (jstring)env->GetObjectArrayElement(paths, i);
        const char *c = env->GetStringUTFChars(s, NULL);
        keep_alive[i] = c ? c : "";
        if (c) env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        entries[i] = {keep_alive[i].c_str(), (uint64_t)sz[i]};
    }
    jclass cls = env->GetObjectClass(act);
    RomfsJni j = {env, act, env->GetMethodID(cls, "openRomfsFile", "(I)I")};
    env->DeleteLocalRef(cls);
    if (!j.open) { env->ExceptionClear(); return env->NewStringUTF("Internal error: openRomfsFile missing."); }
    std::string dir = dlc_dir(), romfs = dir + "/romfs";
    if (dir.empty()) return env->NewStringUTF("no data folder");
    mkdir(dir.c_str(), 0755);
    mkdir(romfs.c_str(), 0755);
    g_dlc_frac = 0;
    char why[256] = "";
    bool ok = romfs_build_entries(entries.data(), n, romfs_jni_open, &j, (dir + "/aoc.bin").c_str(), romfs.c_str(),
                                  keep_loose, dlc_progress, why, sizeof why);
    g_dlc_frac = -1;
    if (ok) return NULL;
    fprintf(stderr, "[launcher] DLC image: %s\n", why);
    return env->NewStringUTF(why[0] ? why : "Could not build the DLC's data image. Check free storage and try again.");
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeDlcDone(JNIEnv *env, jclass,
                                                                                                   jint result, jstring detail) {
    const char *t = env->GetStringUTFChars(detail, NULL);
    std::string d = t ? t : "";
    if (t) env->ReleaseStringUTFChars(detail, t);
    char msg[600];
    switch (result) {
    case 0: snprintf(msg, sizeof msg, "%s", tr("DLC installed. Start the game: the title shows Master Mode.")); break;
    case 2: msg[0] = 0; break;
    case 3: snprintf(msg, sizeof msg, "%s", tr("No DLC there: choose the folder with the DLC's romfs (System/AocVersion.txt and Pack).")); break;
    case 5: snprintf(msg, sizeof msg, "%s", tr("That's only the Champions' Ballad's unlock: choose the larger pack (01007EF00011F001), "
                                               "which holds both DLCs.")); break;
    default: snprintf(msg, sizeof msg, tr("That didn't work: %s"), d.c_str()); break;
    }
    fprintf(stderr, "[launcher] DLC setup: %d %s\n", (int)result, d.c_str());
    pthread_mutex_lock(&g_lock);
    g_dlc_msg = msg, g_dlc_failed = result >= 3, g_dlc_busy = false;
    pthread_mutex_unlock(&g_lock);
}

static void remove_tree(const std::string &p) {
    struct stat st;
    if (lstat(p.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        if (DIR *d = opendir(p.c_str())) {
            while (struct dirent *e = readdir(d))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) remove_tree(p + "/" + e->d_name);
            closedir(d);
        }
        rmdir(p.c_str());
    } else {
        remove(p.c_str());
    }
}

// The import thread's cause of a failure (an exception: "IOException: ..."), ahead of nativeImportDone
extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportDetail(JNIEnv *env, jclass,
                                                                                                         jstring what) {
    const char *c = what ? env->GetStringUTFChars(what, NULL) : NULL;
    pthread_mutex_lock(&g_lock);
    g_fail_detail = c ? c : "";
    pthread_mutex_unlock(&g_lock);
    if (c) env->ReleaseStringUTFChars(what, c);
}

// An earlier version copied all of romfs/ beside romfs.bin (its ~15 GB twice): once the image is there, only the loose
// few stay (keep_loose).
static void prune_loose(const std::string &dir, const std::string &rel) {
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        std::string p = dir + "/" + e->d_name, r = rel.empty() ? e->d_name : rel + "/" + e->d_name;
        struct stat st;
        if (lstat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            prune_loose(p, r);
            rmdir(p.c_str());  // (only when it was left empty)
        } else if (!keep_loose(r.c_str())) {
            remove(p.c_str());
        }
    }
    closedir(d);
}
static void *prune_thread(void *) {
    prune_loose(g_root + "/romfs", "");
    fprintf(stderr, "[launcher] loose game files trimmed to what the runtime opens by path\n");
    return NULL;
}
static void android_prune_loose(void) {  // (start screen, game files ready)
    static bool done;
    if (done) return;
    done = true;
    struct stat st;
    if (stat((g_root + "/romfs.bin").c_str(), &st) != 0 || st.st_size < (1ll << 30)) return;
    pthread_t t;
    if (pthread_create(&t, NULL, prune_thread, NULL) == 0) pthread_detach(t);
}

// 0 copied, 1 cancelled, 2 no game files found, 3 game packages instead of files, 4 another version, 5 copy failed,
// 6 the romfs/ doesn't go with the exefs/ (nativeCheckRomfs set the failure)
extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeImportDone(JNIEnv *, jclass, jint result) {
    if (result == 0) {
        g_android_imported = true;
        pthread_t t;
        pthread_create(&t, NULL, extract_thread, NULL);
        pthread_detach(t);
        return;
    }
    pthread_mutex_lock(&g_lock);
    g_busy = false;
    g_dlc_mixed = false;
    g_dest.clear();
    std::string detail = g_fail_detail;
    g_fail_detail.clear();
    pthread_mutex_unlock(&g_lock);
    if (result == 1 || result == 6) return;
    set_failure(result == 2 ? FAIL_NOT_FOUND : result == 3 ? FAIL_UNUSABLE : result == 4 ? FAIL_VERSION : FAIL_COPY);
    if (result == 5 && detail.rfind("can't read ", 0) == 0)  // (not the free space: issue #17 read it as 30 GB asked for)
        set_job("Setup didn't finish", true,
                "A file in the chosen folder couldn't be read. Copy the whole game folder again and try again.");
    set_job_detail(detail);
}

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeDriverPicked(JNIEnv *env, jclass, jstring name) {
    const char *n = env->GetStringUTFChars(name, NULL);
    pthread_mutex_lock(&g_lock);
    char m[512];
    snprintf(m, sizeof m, tr("%s installed. Restart BOTWRecompAndroid to use it."), n ? n : "");
    g_driver_msg = n && !strcmp(n, "-") ? tr("The system's driver from the next start on. Restart BOTWRecompAndroid to use it.")
                   : n && *n                ? m
                                            : tr("That file isn't a driver.");
    g_driver_restart = n && *n;
    pthread_mutex_unlock(&g_lock);
    if (n) env->ReleaseStringUTFChars(name, n);
}
#endif

// ------------------------------------------------------------------ folder dialog (SDL calls back on any thread)
static void SDLCALL picked(void *, const char *const *files, int) {
    if (!files || !files[0]) return;
    pthread_mutex_lock(&g_lock);
    g_src = files[0];
    pthread_mutex_unlock(&g_lock);
}

// ------------------------------------------------------------------ the user's own Nintendo fonts (not shipped)
// runtime/hle/pl.c loads fonts/ first, else a close substitute (Hiragino Sans). Import copies recognized files only.
static const char *FONT_STD[] = {"nintendo_udsg-r_std_003.bfttf", "nintendo_udsg-r_std_003.ttf",
                                 "nintendo_udsgr_std_003.ttf", "nintendo_udsgr_std_003.bfttf"};
static const char *FONT_EXT[] = {"nintendo_ext_003.bfttf", "nintendo_ext_003.ttf"};
static const char *FONT_CJK[] = {"nintendo_udsg-r_org_zh-cn_003.bfttf", "nintendo_udsg-r_org_zh-cn_003.ttf",  // (pl.c)
                                 "nintendo_udsg-r_ext_zh-cn_003.bfttf", "nintendo_udsg-r_ext_zh-cn_003.ttf",
                                 "nintendo_udjxh-db_zh-tw_003.bfttf",   "nintendo_udjxh-db_zh-tw_003.ttf",
                                 "nintendo_udsg-r_ko_003.bfttf",        "nintendo_udsg-r_ko_003.ttf"};
static std::vector<std::string> g_font_picks;
static std::string g_font_msg;

static bool have_font(const char *const *names, int n) {
    for (int i = 0; i < n; i++)
        if (file_exists(std::string("fonts/") + names[i])) return true;
    return false;
}

static void SDLCALL picked_fonts(void *, const char *const *files, int) {
    if (!files) return;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; files[i]; i++) g_font_picks.push_back(files[i]);
    pthread_mutex_unlock(&g_lock);
}

static void import_fonts() {
    pthread_mutex_lock(&g_lock);
    std::vector<std::string> picks;
    picks.swap(g_font_picks);
    pthread_mutex_unlock(&g_lock);
    if (picks.empty()) return;
    mkdir("fonts", 0755);
    int ok = 0, skipped = 0;
    for (auto &src : picks) {
        std::string base = src.substr(src.find_last_of('/') + 1), low;
#ifdef __ANDROID__
        // Android's dialog hands back content:// URIs, which end in a document id ("primary%3ADownload%2F..." or a
        // number) and which fopen can't open: the name and the copy come through the activity (issue #122)
        bool uri = !src.compare(0, 10, "content://");
        if (uri) base = android_document_name(src);
#endif
        low = base;
        for (auto &c : low) c = (char)tolower(c);
        bool known = false;
        for (auto n : FONT_STD) known |= low == n;
        for (auto n : FONT_EXT) known |= low == n;
        for (auto n : FONT_CJK) known |= low == n;
        if (!known) { skipped++; continue; }
#ifdef __ANDROID__
        if (uri) {
            char cwd[1024];
            if (getcwd(cwd, sizeof cwd) && android_copy_document(src, std::string(cwd) + "/fonts/" + low)) ok++;
            continue;
        }
#endif
        FILE *in = fopen(src.c_str(), "rb"), *out = fopen(("fonts/" + low).c_str(), "wb");
        if (in && out) {
            char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
            ok++;
        }
        if (in) fclose(in);
        if (out) fclose(out);
    }
    g_font_msg = std::to_string(ok) + " font file(s) imported" + (skipped ? ", " + std::to_string(skipped) + " not recognized" : "") +
                 ". Used from the next game start.";
}

static void remove_fonts() {
    for (auto n : FONT_STD) unlink((std::string("fonts/") + n).c_str());
    for (auto n : FONT_EXT) unlink((std::string("fonts/") + n).c_str());
    for (auto n : FONT_CJK) unlink((std::string("fonts/") + n).c_str());
    g_font_msg = "Imported fonts removed: the substitute font is used.";
}

// ------------------------------------------------------------------ background: bundled artwork, then a movie frame
#ifdef __APPLE__
static id<MTLTexture> g_bg;
#define BG_TEXID ((ImTextureID)(__bridge void *)g_bg)
typedef id<MTLDevice> GpuDevice;
#else
static uint64_t g_bg;  // ImGui texture id (Vulkan descriptor set)
#define BG_TEXID ((ImTextureID)g_bg)
typedef void *GpuDevice;
#endif
static int g_bg_w, g_bg_h;

// ------------------------------------------------------------------ banner (banner/README.md)
// A picture above the version (lower right), put up or taken down without a new release: banner/banner.json in the
// repository's main branch, read once per launch on a background thread - the start screen never waits for it, the
// banner appears when it's ready. Offline, no manifest, switched off, outside its dates or a bad image: nothing shown.
// The image is kept in <data>/cache/banner/ and downloaded again only when its name changes.
#define BANNER_URL "https://raw.githubusercontent.com/mamcjr/BOTWRecompAndroid/main/banner/banner.json"
static pthread_mutex_t g_banner_lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<uint8_t> g_banner_px;  // decoded RGBA for the UI thread to upload, kept for a later start screen
static int g_banner_w, g_banner_h;        // (g_banner_lock until g_banner_ready)
static std::string g_banner_link;         // https:// page opened on a tap, "" for none
static std::atomic<bool> g_banner_ready;
#ifdef __APPLE__
static id<MTLTexture> g_banner;
#define BANNER_TEXID ((ImTextureID)(__bridge void *)g_banner)
#else
static uint64_t g_banner;
#define BANNER_TEXID ((ImTextureID)g_banner)
#endif

// url (https, or file:// for tests) saved to dst, at most max_bytes; false on any failure, dst left as it was
static bool banner_fetch(const std::string &url, const std::string &dst, int max_bytes) {
#ifdef __ANDROID__
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();  // (attaches this thread)
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return false;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(c, "download", "(Ljava/lang/String;Ljava/lang/String;I)Z");  // (the activity)
    bool ok = false;
    if (env->ExceptionCheck()) env->ExceptionClear();
    else if (m) {
        jstring ju = env->NewStringUTF(url.c_str()), jd = env->NewStringUTF(dst.c_str());
        ok = env->CallStaticBooleanMethod(c, m, ju, jd, (jint)max_bytes);
        if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
        env->DeleteLocalRef(ju);
        env->DeleteLocalRef(jd);
    }
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    return ok;
#else
#ifdef _WIN32
    const char *sr = getenv("SystemRoot");
    std::string curl = std::string(sr ? sr : "C:\\Windows") + "\\System32\\curl.exe";
#else
    std::string curl = "/usr/bin/curl";
#endif
    std::string part = dst + ".part", max = std::to_string(max_bytes);
    const char *av[] = {curl.c_str(), "-fsSL", "--max-time", "15", "--max-filesize", max.c_str(),
                        "-A", "BOTWRecompAndroid/" LARECOMP_VERSION, url.c_str(), NULL};
    PlatProc p = plat_spawn(av, part.c_str(), false);
    if (!p || plat_proc_wait(p, true) != 0) { remove(part.c_str()); return false; }
    remove(dst.c_str());
    return rename(part.c_str(), dst.c_str()) == 0;
#endif
}

// A field of the manifest's one flat object: a string's contents, or a bare value (true / false); "" when absent
static std::string banner_field(const std::string &j, const char *key) {
    std::string k = std::string("\"") + key + "\"";
    size_t at = j.find(k);
    if (at == std::string::npos || (at = j.find(':', at + k.size())) == std::string::npos) return "";
    if ((at = j.find_first_not_of(" \t\r\n", at + 1)) == std::string::npos) return "";
    if (j[at] == '"') {
        size_t e = j.find('"', at + 1);
        return e == std::string::npos ? "" : j.substr(at + 1, e - at - 1);
    }
    return j.substr(at, j.find_first_of(",} \t\r\n", at) - at);
}

static std::string read_small_file(const std::string &path) {
    std::string s;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && s.size() < (64u << 10)) s.append(buf, n);
        fclose(f);
    }
    return s;
}

static void *banner_thread(void *) {
    const char *u = getenv("LARECOMP_BANNER_URL");  // (test) another manifest, e.g. file:///sdcard/.../banner.json
    std::string url = u && *u ? u : BANNER_URL;
    std::string dir = std::string(rt_data_root()) + "/cache";
    mkdir(dir.c_str(), 0755);
    dir += "/banner";
    mkdir(dir.c_str(), 0755);
    std::string manifest = dir + "/banner.json";
    if (!banner_fetch(url, manifest, 64 << 10)) {
        fprintf(stderr, "[launcher] banner: no manifest at %s\n", url.c_str());
        return NULL;
    }
    std::string j = read_small_file(manifest);
    remove(manifest.c_str());
    std::string image = banner_field(j, "image"), link = banner_field(j, "link");
    std::string start = banner_field(j, "start"), end = banner_field(j, "end");
    char today[16] = "";
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    strftime(today, sizeof today, "%Y-%m-%d", &tm);
    if (banner_field(j, "enabled") != "true" || image.empty() || (!start.empty() && today < start) ||
        (!end.empty() && today > end)) {
        fprintf(stderr, "[launcher] banner: off (enabled %s, %s to %s, today %s)\n", banner_field(j, "enabled").c_str(),
                start.c_str(), end.c_str(), today);
        return NULL;
    }
    // the image: a name beside the manifest, or a full https:// URL; kept under its name (image.name says which)
    std::string name = image.substr(image.rfind('/') + 1), img_url = image;
    if (image.find("://") == std::string::npos) img_url = url.substr(0, url.rfind('/') + 1) + image;
    bool name_ok = !name.empty() && name.size() < 100;
    for (char ch : name) name_ok &= isalnum((unsigned char)ch) || ch == '.' || ch == '-' || ch == '_';
    if (!name_ok || (image.find("://") != std::string::npos && image.compare(0, 8, "https://") != 0)) {
        fprintf(stderr, "[launcher] banner: bad image name %s\n", image.c_str());
        return NULL;
    }
    std::string png = dir + "/image.png", tag = dir + "/image.name";
    if (read_small_file(tag) != name || !file_exists(png)) {
        remove(tag.c_str());
        if (!banner_fetch(img_url, png, 4 << 20)) {
            fprintf(stderr, "[launcher] banner: can't download %s\n", img_url.c_str());
            return NULL;
        }
        if (FILE *f = fopen(tag.c_str(), "wb")) fputs(name.c_str(), f), fclose(f);
    }
    SDL_Surface *src = SDL_LoadPNG(png.c_str());
    SDL_Surface *rgba = src ? SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (src) SDL_DestroySurface(src);
    if (!rgba || rgba->w < 16 || rgba->h < 16 || rgba->w > 4096 || rgba->h > 4096) {
        fprintf(stderr, "[launcher] banner: %s isn't a usable PNG\n", name.c_str());
        if (rgba) SDL_DestroySurface(rgba);
        remove(png.c_str());
        remove(tag.c_str());
        return NULL;
    }
    pthread_mutex_lock(&g_banner_lock);
    g_banner_px.resize((size_t)rgba->w * rgba->h * 4);
    for (int y = 0; y < rgba->h; y++)
        memcpy(g_banner_px.data() + (size_t)y * rgba->w * 4, (const uint8_t *)rgba->pixels + (size_t)y * rgba->pitch,
               (size_t)rgba->w * 4);
    g_banner_w = rgba->w, g_banner_h = rgba->h;
    g_banner_link = link.compare(0, 8, "https://") == 0 ? link : "";  // (web pages only)
    pthread_mutex_unlock(&g_banner_lock);
    SDL_DestroySurface(rgba);
    fprintf(stderr, "[launcher] banner: %s %dx%d%s%s\n", name.c_str(), g_banner_w, g_banner_h,
            g_banner_link.empty() ? "" : ", link ", g_banner_link.c_str());
    g_banner_ready = true;
    return NULL;
}

static void banner_upload(GpuDevice dev) {  // (UI thread, outside a frame) once the thread has the picture
    if (g_banner || !g_banner_ready) return;
    pthread_mutex_lock(&g_banner_lock);
#ifdef __APPLE__
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:g_banner_w height:g_banner_h mipmapped:NO];
    g_banner = [dev newTextureWithDescriptor:td];
    [g_banner replaceRegion:MTLRegionMake2D(0, 0, g_banner_w, g_banner_h) mipmapLevel:0
                  withBytes:g_banner_px.data() bytesPerRow:g_banner_w * 4];
#else
    (void)dev;
    g_banner = vk_imgui_texture_rgba(g_banner_px.data(), g_banner_w, g_banner_h);
#endif
    pthread_mutex_unlock(&g_banner_lock);
    if (!g_banner) g_banner_ready = false;  // (no texture: not tried again)
}

static void load_background(GpuDevice dev) {
    if (g_bg) return;
    char artwork[1100];
    if (rt_resource("launcher-background.png", "assets/artwork/great-plateau-background-v2.png", artwork, sizeof artwork)) {
        SDL_Surface *src = SDL_LoadPNG(artwork);
        SDL_Surface *rgba = src ? SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32) : NULL;
        if (src) SDL_DestroySurface(src);
        if (rgba) {
#ifdef __APPLE__
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:rgba->w height:rgba->h mipmapped:NO];
            g_bg = [dev newTextureWithDescriptor:td];
            [g_bg replaceRegion:MTLRegionMake2D(0, 0, rgba->w, rgba->h) mipmapLevel:0
                     withBytes:rgba->pixels bytesPerRow:rgba->pitch];
#else
            // SDL surfaces may pad rows; the upload helper takes tightly packed RGBA pixels.
            std::vector<uint8_t> pixels((size_t)rgba->w * rgba->h * 4);
            for (int y = 0; y < rgba->h; y++)
                memcpy(pixels.data() + (size_t)y * rgba->w * 4, (const uint8_t *)rgba->pixels + (size_t)y * rgba->pitch,
                       (size_t)rgba->w * 4);
            g_bg = vk_imgui_texture_rgba(pixels.data(), rgba->w, rgba->h);
#endif
            g_bg_w = rgba->w, g_bg_h = rgba->h;
            SDL_DestroySurface(rgba);
            if (g_bg) return;
        }
    }
#ifdef LARECOMP_NO_FFMPEG
    (void)dev;
#else
    std::string path = g_root + "/romfs/Movie/Demo101_0.webm";  // (to choose: which movie and frame look best)
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path.c_str(), NULL, NULL) < 0) return;
    int si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (si >= 0 && avformat_find_stream_info(fmt, NULL) >= 0) {
        AVStream *st = fmt->streams[si];
        const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
        AVCodecContext *cc = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(cc, st->codecpar);
        if (codec && avcodec_open2(cc, codec, NULL) == 0) {
            AVPacket *pkt = av_packet_alloc();
            AVFrame *fr = av_frame_alloc();
            int64_t want = (int64_t)(6.0 / av_q2d(st->time_base));  // a few seconds in: the island, not black
            av_seek_frame(fmt, si, want, AVSEEK_FLAG_BACKWARD);
            bool got = false;
            while (!got && av_read_frame(fmt, pkt) >= 0) {
                if (pkt->stream_index == si && avcodec_send_packet(cc, pkt) == 0)
                    while (avcodec_receive_frame(cc, fr) == 0)
                        if (fr->best_effort_timestamp >= want) { got = true; break; }
                av_packet_unref(pkt);
            }
            if (got) {
                int w = fr->width, h = fr->height;
                std::vector<uint8_t> rgba((size_t)w * h * 4);
                SwsContext *sws = sws_getContext(w, h, (AVPixelFormat)fr->format, w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
                uint8_t *dst[1] = {rgba.data()};
                int dst_ls[1] = {w * 4};
                sws_scale(sws, fr->data, fr->linesize, 0, h, dst, dst_ls);
                sws_freeContext(sws);
#ifdef __APPLE__
                MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                              width:w height:h mipmapped:NO];
                g_bg = [dev newTextureWithDescriptor:td];
                [g_bg replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:rgba.data() bytesPerRow:w * 4];
#else
                (void)dev;
                g_bg = vk_imgui_texture_rgba(rgba.data(), w, h);
#endif
                g_bg_w = w, g_bg_h = h;
            }
            av_frame_free(&fr);
            av_packet_free(&pkt);
        }
        avcodec_free_context(&cc);
    }
    avformat_close_input(&fmt);
#endif
}

// ------------------------------------------------------------------ screen
static ImFont *g_font_title, *g_font_menu, *g_font_small;
enum Page { MAIN, SETTINGS, SETUP };  // SETTINGS: the in-game menu's tabs (runtime/ui/menu.mm)
static int g_refocus = MAIN;  // back on the main page: select the item of the page we came from (controllers)

// A big menu line: gold + a marker when focused / hovered (keyboard, gamepad or mouse), grey when disabled
static bool g_menu_small;  // sub pages: buttons in the small font
void menu_tabs_draw(float scale, ImFont *font, ImFont *font_big, bool in_game, void (*prelaunch)(float));  // menu.mm
void menu_tabs_focus(bool first_tab);
extern int g_tab_request_ext;
extern "C" void menu_apply_window_requests(void *sdl_window);
extern "C" int g_start_screen;  // runtime/hle/game.c: the start screen is up (no game loaded: don't read its memory)
static float g_menu_gap = 0.35f;  // space under each item, in line heights

// The first PLAY ever (settings.menu_tip_seen): a note on opening the BOTWRecompAndroid menu in game (it isn't obvious),
// OK starts the game. Returns true once OK is pressed.
static bool g_tip_test;  // (LARECOMP_LAUNCHER_SHOT=<frame>:tip)
// First PLAY ever, before the menu note: authentic 16:9 or the unlocked (fill the window) aspect ratio.
static bool aspect_prompt(float s) {
    bool done = false;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.8f, 760 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.03f, 0.04f, 0.05f, 0.94f));
    bool open = ImGui::BeginPopupModal("##aspect", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::SetWindowFontScale(1.25f);
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(tr("How would you like to play?"));
        ImGui::Spacing();
        ImGui::TextDisabled("%s", tr("You can change this any time in Settings."));
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 14 * s));
        float bw = 300 * s, gap = 20 * s;
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 2 * bw - gap) * 0.5f);
        int pick = -1;
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button(tr("Authentic 16:9"), ImVec2(bw, 44 * s))) pick = ASPECT_ORIGINAL;
        ImGui::SameLine(0, gap);
        if (ImGui::Button(tr("Unlocked (fill the screen)"), ImVec2(bw, 44 * s))) pick = ASPECT_UNLOCKED;
        if (pick >= 0) {
            g_settings.aspect = pick;
            g_settings.aspect_asked = true;
            settings_save();
            ImGui::CloseCurrentPopup();
            done = true;
        }
        ImGui::EndPopup();
    }
    return done;
}

static bool menu_tip(float s) {
    bool go = false;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.8f, 760 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.03f, 0.04f, 0.05f, 0.94f));
    bool open = ImGui::BeginPopupModal("##menutip", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::SetWindowFontScale(1.25f);
        // the controller's home button first (what players reach for: the PS button on a DualSense), the combo second
        static const char *const home[] = {"Home button", "Xbox button", "PlayStation button"};  // (bind_label_family)
        static const char *const pad[] = {"Minus + Plus", "View + Menu", "Create + Options"};
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(tr("BOTWRecompAndroid has its own menu for settings and controls."));
        ImGui::Spacing();
        int fam = bind_label_family() % 3;
#ifdef __ANDROID__
        ImGui::Text(tr("Open it in game with the menu button on the screen or the back button, or on a controller with the "
                       "%s (or %s together)."), tr(home[fam]), tr(pad[fam]));
#else
        ImGui::Text(tr("Open it in game with F1 or Esc, or on a controller with the %s (or %s together)."), tr(home[fam]), tr(pad[fam]));
#endif
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 14 * s));
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 180 * s) * 0.5f);
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button(tr("OK"), ImVec2(180 * s, 44 * s)) || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown)) {
            g_settings.menu_tip_seen = true;
            settings_save();
            ImGui::CloseCurrentPopup();
            go = true;
        }
        ImGui::EndPopup();
    }
    return go;
}

// Start-screen text: a soft drop shadow, then the text with a top-to-bottom colour gradient (top == bottom: flat)
static void text_fx(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 top, ImU32 bottom, const char *t,
                    float shadow) {
    if (shadow > 0)
        for (float d : {shadow, shadow * 0.5f}) dl->AddText(font, size, ImVec2(p.x + d, p.y + d), IM_COL32(4, 8, 30, 110), t);
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, p, top, t);
    if (top == bottom) return;
    float y0 = p.y + size * 0.2f, y1 = p.y + size * 0.85f;
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        float f = (dl->VtxBuffer[i].pos.y - y0) / (y1 - y0);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        ImVec4 a = ImGui::ColorConvertU32ToFloat4(top), b = ImGui::ColorConvertU32ToFloat4(bottom);
        dl->VtxBuffer[i].col = ImGui::ColorConvertFloat4ToU32(ImVec4(a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f,
                                                                     a.z + (b.z - a.z) * f, a.w + (b.w - a.w) * f));
    }
}

// A four-point sparkle (PLAY's twinkle): k = 0..1 grows and fades it
static void sparkle(ImDrawList *dl, ImVec2 c, float r, float k, float spin) {
    if (k <= 0) return;
    ImVec2 pts[8];
    for (int i = 0; i < 8; i++) {
        float a = spin + i * 3.14159265f / 4, rr = (i & 1 ? r * 0.22f : r) * k;
        pts[i] = ImVec2(c.x + cosf(a) * rr, c.y + sinf(a) * rr);
    }
    dl->AddCircleFilled(c, r * 0.55f * k, IM_COL32(255, 230, 150, (int)(60 * k)));  // soft glow
    dl->AddConvexPolyFilled(pts, 8, IM_COL32(255, 248, 215, (int)(235 * k)));
}

// split .. split_end: that part of the label in its own colour (PLAY's choice: Vanilla in vanilla cream)
static bool menu_item(const char *label, bool enabled, bool *hovered = NULL, const char *split = NULL, ImU32 col2 = 0,
                      const char *split_end = NULL) {
    ImGui::PushFont(g_menu_small ? g_font_small : g_font_menu);
    ImGui::BeginDisabled(!enabled);
    ImVec2 at = ImGui::GetCursorScreenPos();
    // (the ID from the label's fixed part: a new ID loses the selection)
    ImGui::PushID(label, split ? split : label + strlen(label));
    if (!split) label = tr(label);  // (shown in the menu's language; the id stays the English one)
    ImVec2 sz = ImGui::CalcTextSize(label);
    // (EnableNav: otherwise an InvisibleButton can't be reached with the d-pad / arrow keys - ImGui 1.91)
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // (the hover band shows the selection, no box)
    bool clicked = ImGui::InvisibleButton("##b", ImVec2(sz.x + 40, sz.y + 6), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool hot = ImGui::IsItemFocused() || ImGui::IsItemHovered();
    ImGui::PopID();
    if (hovered) *hovered = hot;
    ImU32 col = !enabled ? IM_COL32(170, 175, 200, 140) : hot ? IM_COL32(255, 214, 64, 255) : IM_COL32(250, 250, 255, 255);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (hot && enabled) {  // a shadow band behind the item (like the version corner's), feathered, with a warm glow
        float x0 = ImGui::GetWindowPos().x, x1 = at.x + sz.x * 0.75f, x2 = at.x + sz.x + sz.y * 3.5f;
        float f = sz.y * 0.22f, y0 = at.y - f * 0.4f, y1 = y0 + f, y3 = at.y + sz.y + f * 0.2f, y2 = y3 - f;
        ImU32 c = IM_COL32(6, 10, 34, 150), g = IM_COL32(255, 190, 80, 34), n = IM_COL32(6, 10, 34, 0), ng = IM_COL32(255, 190, 80, 0);
        for (int pass = 0; pass < 2; pass++) {  // dark band, then the glow over it
            ImU32 a = pass ? g : c, z = pass ? ng : n;
            dl->AddRectFilledMultiColor(ImVec2(x0, y1), ImVec2(x1, y2), a, a, a, a);
            dl->AddRectFilledMultiColor(ImVec2(x1, y1), ImVec2(x2, y2), a, z, z, a);
            dl->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, y1), z, z, a, a);  // (feathered top / bottom)
            dl->AddRectFilledMultiColor(ImVec2(x1, y0), ImVec2(x2, y1), z, z, z, a);
            dl->AddRectFilledMultiColor(ImVec2(x0, y2), ImVec2(x1, y3), a, a, z, z);
            dl->AddRectFilledMultiColor(ImVec2(x1, y2), ImVec2(x2, y3), a, z, z, z);
        }
    }
    ImU32 col_b = hot && enabled ? IM_COL32(255, 160, 50, 255) : col;
    if (split && enabled) {
        std::string head(label, split - label);
        text_fx(dl, ImGui::GetFont(), ImGui::GetFontSize(), at, col, col_b, head.c_str(), sz.y * 0.05f);
        std::string mid = split_end ? std::string(split, split_end - split) : std::string(split);
        ImVec2 p2(at.x + ImGui::CalcTextSize(label, split).x, at.y);
        text_fx(dl, ImGui::GetFont(), ImGui::GetFontSize(), p2, col2, col2, mid.c_str(), sz.y * 0.05f);
        if (split_end)
            text_fx(dl, ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(at.x + ImGui::CalcTextSize(label, split_end).x, at.y),
                    col, col, split_end, sz.y * 0.05f);
    } else
        text_fx(dl, ImGui::GetFont(), ImGui::GetFontSize(), at, col, col_b, label, enabled ? sz.y * 0.05f : 0);
    if (g_menu_gap >= 0) ImGui::Dummy(ImVec2(0, sz.y * g_menu_gap));  // line spacing
    else ImGui::SetCursorPosY(ImGui::GetCursorPosY() + sz.y * g_menu_gap);  // (tighter than the font's line height)
    ImGui::EndDisabled();
    ImGui::PopFont();
    return clicked;
}

// Controllers, as in the in-game menu (runtime/ui/menu.mm): read straight from SDL, Nintendo layout - the right face
// button (A) confirms, the bottom one (B) goes back; d-pad / left stick move. (ImGui's own SDL gamepad handling is
// switched off: it used the Xbox layout and, per the user, didn't work on the start screen.)
static ImGuiKey launcher_pad_key(Uint8 b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceDown;   // A: activate
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceRight; // B: back
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

static void launcher_pad_open_all(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) if (input_pad_usable(ids[i])) SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
}

// true when the event was a controller event (handled here)
static bool launcher_pad_event(const SDL_Event &e) {
    ImGuiIO &io = ImGui::GetIO();
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!input_pad_usable(e.gdevice.which)) return true;  // (a fingerprint sensor, #477)
        SDL_OpenGamepad(e.gdevice.which);
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        ImGuiKey k = launcher_pad_key(e.gbutton.button);
#ifdef __ANDROID__
        // ImGui ignores A while its nav cursor is hidden, as it starts out (PLAY focused at launch): A did nothing until
        // the d-pad had moved the selection. A controller press shows it, so this very press acts
        if (k != ImGuiKey_None && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ImGui::SetNavCursorVisible(true);
#endif
        if (k != ImGuiKey_None) io.AddKeyEvent(k, e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        float v = e.gaxis.value / 32767.0f;
        // the left stick also works as the d-pad (ImGui moves between items with the d-pad only; the stick scrolls):
        // pressed past half way, released under 0.3
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            static bool held[4];  // left, right, up, down
            bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            int neg = x ? 0 : 2, pos = neg + 1;
            const ImGuiKey keys[4] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp,
                                      ImGuiKey_GamepadDpadDown};
            for (int i : {neg, pos}) {
                float m = i == neg ? -v : v;
                bool now = held[i] ? m > 0.3f : m > 0.5f;
                if (now != held[i]) { held[i] = now; io.AddKeyEvent(keys[i], now); }
            }
        }
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, v > 0.3f, v > 0.3f ? v : 0);
        } else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, v > 0.3f, v > 0.3f ? v : 0);
        }
        return true;
    }
    default: return false;
    }
}

// Returns when PLAY is chosen; QUIT exits.
// Settings' first tab, on the start screen only: the extracted game files (size, delete) and the user's own Switch
// fonts (import / back to the substitute)
// Open a folder in Finder / Explorer (relative paths are in the data root, the working directory)
static void reveal_folder(const std::string &dir) {
    std::string path = dir;
    bool abs = !path.empty() && (path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':'));
    if (!abs) path = std::string(rt_data_root()) + "/" + path;
    std::string url = "file://";
    if (path[0] != '/') url += "/";  // (Windows: file:///C:/...)
    for (char ch : path) {
        if (ch == '\\') ch = '/';
        if (ch == ' ') url += "%20";
        else if (ch == '%') url += "%25";
        else if (ch == '#') url += "%23";
        else url += ch;
    }
    SDL_OpenURL(url.c_str());
}

// Another game version from the next start on (runtime/paths.h). Android starts again in it at once (launcher_run, after
// a moment for the line saying so); the desktop asks for a restart.
static int g_switching_to;  // (Android: the version the app is about to start again in)
static double g_switch_at;
static void switch_to_version(int v) {
    if (!rt_select_game_version(v)) {
        set_job("Couldn't switch the game version", true, "BOTWRecompAndroid can't write to its data folder.");
        return;
    }
#ifdef __ANDROID__
    g_switching_to = v;
    g_switch_at = ImGui::GetTime() + 0.6;
#else
    set_job(std::string(tr("Restart BOTWRecompAndroid to play version")) + " " + version_name(v) + ".");
#endif
}

// The setup's Game code (Native or Recompiled) into the version it set up: each version keeps its own settings, so a
// setup of 1.8.2 from 1.9.0's page with Native chosen restarted into 1.8.2's - or a copy of 1.0.0's - with Recompiled,
// and the start screen asked to build the game code the setup had just skipped (players' reports, 2026-10-28)
static void carry_game_code(int version) {
    char vr[1024], main_root[1024];
    if (!rt_version_root(version, vr, sizeof vr) || !rt_version_root(100, main_root, sizeof main_root)) return;
    std::string path = std::string(vr) + "/botwrecompandroid.ini", text, line;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) f = fopen((std::string(main_root) + "/botwrecompandroid.ini").c_str(), "rb");  // (as paths.c version_seed)
    if (f) {
        for (int ch; (ch = fgetc(f)) != EOF;) {
            line += (char)ch;
            if (ch != '\n') continue;
            if (line.compare(0, 11, "native_code")) text += line;
            line.clear();
        }
        if (!line.empty() && line.compare(0, 11, "native_code")) text += line + "\n";
        fclose(f);
    }
    text += std::string("native_code = ") + (g_settings.native_code ? "1" : "0") + "\n";
    f = fopen(path.c_str(), "wb");
    if (f) fputs(text.c_str(), f), fclose(f);
}

// The Game Files page's game versions: the one running, the others set up (choosing one starts the app again in it),
// the ones not set up yet greyed - the files folder below sets them up. focus: the running one takes the cursor.
static void version_rows(bool busy, bool focus) {
    static const char *const notes[N_VERSIONS] = {
        "The game's first release, without updates.",
        "An update of the game.",
        "An update of the game, in Brazilian Portuguese too. 60 fps and widescreen (Video settings) work in this one.",
        "The game's last update (2025), in Brazilian Portuguese too. Being brought up: expect problems."};
    opt_section("Game version");
    int cur = rt_game_version();
    for (int i = 0; i < N_VERSIONS; i++) {
        int v = k_versions[i];
        bool set_up = version_set_up(i);
        std::string label = std::string(tr("Version")) + " " + version_name(v);
        std::string desc = std::string(tr(notes[i])) + "\n\n" +
                           tr(!set_up ? "Not set up yet: choose the folder with this version's game files below."
                                      : "Which version PLAY starts. Each one keeps its own game files, saves and settings; "
                                        "1.6.0, 1.8.2 and 1.9.0 start from a copy of 1.0.0's saves and settings. Choosing another "
                                        "one starts BOTWRecompAndroid again with it.");
        if (busy || g_switching_to || (!set_up && v != cur)) opt_disable_next();
        if (opt_radio(label.c_str(), v == cur, desc.c_str(), focus && v == cur) && v != cur && set_up) switch_to_version(v);
    }
}

static SDL_Window *g_launcher_win;
static bool g_files_deleted;  // set here: the start screen goes back to setting the game files up
static bool g_open_files;     // Settings > Prelaunch: the Game Files page (versions, setup) instead
static void prelaunch_tab(float sc) {
    opt_begin("##files-tab", sc);
    opt_page("Files", "Manage the game installation.");
#ifdef __ANDROID__
    opt_section("Vulkan driver");
    {
        const char *d = getenv("LARECOMP_VK_DRIVER");
        const char *rejected = vk_driver_rejected();  // (chosen, but the system's ran: android_driver.c)
        std::string pkg = tr("the system's driver");
        if (d && *d && !*rejected) {  // (the package's name: its folder, files/drivers/<name>/<library>)
            pkg = d;
            size_t slash = pkg.rfind('/');
            if (slash != std::string::npos) pkg.erase(slash);
            slash = pkg.rfind('/');
            if (slash != std::string::npos) pkg.erase(0, slash + 1);
        }
        opt_info("Driver in use", pkg.c_str(), *vk_driver_desc() ? vk_driver_desc() : NULL);  // (its own name and version)
        if (opt_button("Choose driver", "The game runs on the system's driver, lighting included. On Adreno GPUs, Mesa's Turnip "
                       "driver runs it faster: choose a Turnip driver package (.zip, as for adrenotools).", "Choose"))
            android_call("pickDriver");
        if (d && *d && opt_button("Use the system driver", NULL, "Use"))  // (a custom driver in use: back to the system's)
            android_call("useSystemDriver");
        opt_group_end();
        if (*rejected) {
            char line[400];
            snprintf(line, sizeof line, tr("%s couldn't be used on this GPU: choose a driver made for it."), rejected);
            ui::notice(line, true);
        }
        pthread_mutex_lock(&g_lock);
        std::string msg = g_driver_msg;
        bool restart = g_driver_restart;
        pthread_mutex_unlock(&g_lock);
        if (!msg.empty()) {
            ui::notice(msg.c_str());
            if (restart) {
                ui::actions_begin();
                ui::actions_next("Restart now", ui::B_PRIMARY);
                if (ui::button("Restart now", ui::B_PRIMARY)) android_call("restartApp");
                ui::actions_end();
            }
        }
    }
    opt_section("Driver compatibility");
    {   // (runtime/settings.h gpu_heap / inplace_reads / turnip_lrz / log_file: for GPUs where a Turnip path draws wrong;
        // LASRecompAndroid's, with BOTW's in-place reads of draw targets)
        bool changed = false;
        const bool a8 = vk_adreno_8xx(vk_gpu_name());  // (Automatic: on for Adreno 8xx only)
        // Automatic / On / Off (-1 / 1 / 0) as one choice; auto_on: what Automatic means on this GPU
        auto tri = [&](const char *label, int *v, bool auto_on, const char *desc) {
            const char *names[3] = {auto_on ? "Automatic (on for this GPU)" : "Automatic (off for this GPU)", "On", "Off"};
            int idx = *v < 0 ? 0 : *v == 1 ? 1 : 2;
            if (!opt_choice(label, &idx, names, 3, 0, desc)) return false;
            *v = idx == 0 ? -1 : idx == 1 ? 1 : 0;
            return true;
        };
        std::string gpu_d = tr("For GPUs where the game draws wrong with Turnip (missing text, odd colors, black "
                               "patches). Automatic suits most phones: the fastest paths on Adreno 8xx GPUs, the safer "
                               "ones on the others.");
        if (!vk_driver_is_turnip())
            gpu_d += std::string("\n\n") + tr(vk_driver_is_mali()
                ? "These options are for Turnip: on Mali only draw-target reads in place and dynamic rendering apply."
                : "These options are for Turnip: the driver in use takes the safer paths anyway.");
        opt_info("This GPU", vk_gpu_desc(), gpu_d.c_str());
        std::string heap_d = tr("On: the game's memory is mapped straight into the GPU's, the fastest way. Off: what each "
                                "frame uses is copied instead - it draws right where the fast way doesn't, but this game "
                                "runs at about half the frame rate (15 fps instead of 35 on an Adreno 830). Automatic: on "
                                "wherever Turnip can map it - without it an Adreno 7xx shows no text. Applies when the "
                                "game starts.");
        if (vk_driver_is_turnip() && vk_turnip_heap_ram_off())  // (vulkan/device.c: #520)
            heap_d += std::string("\n\n") + tr("Automatic is off on this phone: an Adreno 6xx with 8 GB of RAM or less runs out of "
                                               "GPU memory with it after a few minutes, and the game closes.");
        changed |= tri("Game memory on the GPU (Turnip)", &g_settings.gpu_heap, vk_turnip_heap_on(-1), heap_d.c_str());  // (any Turnip that places it)
        std::string file_d = tr("For GPUs where the option above can't work (Mali, Xclipse): the game's memory is shared "
                                "with the GPU through a file the driver exports, instead of being copied each frame - "
                                "possibly much faster, but untested on those GPUs: if the game draws wrong, runs slower "
                                "or closes, turn it off. Needs 8 GB of RAM or more. Applies when the game starts.");
        if (!vk_heap_file_possible())
            file_d += std::string("\n\n") + tr("This driver can't export its memory: the option does nothing here.");
        changed |= opt_toggle("Game memory through a shared file (experimental)", &g_settings.heap_file, false, file_d.c_str());
        changed |= tri("Draw-target reads in place", &g_settings.inplace_reads, a8 || vk_driver_is_mali(),  // (Mali: #549)
                       "On: decals and effects read the image they draw on as it is, the fastest way. Off: a copy "
                       "of it each time, slower (fewer fps) but by the Vulkan rules. Automatic: on for Adreno 8xx "
                       "and Mali GPUs, off for the others. Applies when the game starts.");
        changed |= tri("Turnip low-resolution Z (LRZ)", &g_settings.turnip_lrz, a8,
                       "Turnip's early depth test, a little faster. Off can fix missing or broken drawing on "
                       "some Adreno GPUs. Automatic: on for Adreno 8xx GPUs, off for the others. Applies when "
                       "BOTWRecompAndroid restarts.");
        changed |= tri("Wait for the screen (FIFO)", &g_settings.present_fifo, vk_fifo_auto(vk_gpu_name()),  // (settings.h present_fifo, vulkan/device.c present_mode)
                       "On: each finished frame waits for the screen to show it. Off: a newer frame replaces "
                       "one still waiting, a little smoother. Turn it on if the picture freezes for seconds "
                       "while the sound and the game go on. Automatic: on for Adreno 7xx and 8xx "
                       "GPUs, off for the others. Applies when the game starts.");
        {   // 16-bit depth (settings.h depth16, vulkan/textures.c depth16): -1 Automatic, 0 D16, 1 D32, 2 D24
            static const char *const depths[] = {"Automatic", "D16", "D32", "D24"};
            int idx = g_settings.depth16 + 1;
            if (idx < 0 || idx > 3) idx = 0;
            if (opt_choice("16-bit depth (shadows)", &idx, depths, 4, 0,
                           "How the game's 16-bit depth (its shadow maps) is kept: D16 as on the Switch, or D32 or "
                           "D24 for drivers that reject D16. Automatic: D24 on Huawei Maleoon GPUs (D32 where D24 can't be), D16 elsewhere. "
                           "Try another one if shadows or whole scenes look dark, or if the game closes as it opens. "
                           "Applies when the game starts.")) {
                g_settings.depth16 = idx - 1;
                changed = true;
            }
        }
        {   // dynamic rendering (settings.h dyn_render, vulkan/device.c)
            std::string dr_d = tr("On: draws begin passes without building render-pass objects. Off: uses classic "
                                  "render passes instead, avoiding driver memory churn on newer Mali drivers. Automatic: "
                                  "off on ARM Mali r49 and newer and on Huawei Maleoon GPUs, on for other drivers that "
                                  "support it. Applies when "
                                  "BOTWRecompAndroid restarts.");
            if (!vk_dyn_render_supported()) {
                dr_d += std::string("\n\n") + tr("This driver doesn't support dynamic rendering: classic render passes are always used.");
                opt_disable_next();
            }
            changed |= tri("Dynamic rendering", &g_settings.dyn_render, vk_dyn_render_auto(), dr_d.c_str());
        }
        // (#227: g_settings.driver_env, vulkan/device.c)
        changed |= opt_text("Driver variables", g_settings.driver_env, sizeof g_settings.driver_env,
                            "FD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1",
                            "Advanced: switches the Vulkan driver reads when it starts, as NAME=value, separated by "
                            "spaces. Leave it empty unless a guide for your phone tells you which ones. Applies when "
                            "BOTWRecompAndroid restarts.");
        opt_group_end();
        bool lrz_now = g_settings.turnip_lrz < 0 ? a8 : g_settings.turnip_lrz != 0;
        bool dr_now = vk_dyn_render_supported() && (g_settings.dyn_render < 0 ? vk_dyn_render_auto() : g_settings.dyn_render != 0);
        if (lrz_now != vk_lrz_at_start() || dr_now != vk_dyn_render_at_start() ||
            strcmp(g_settings.driver_env, vk_driver_env_at_start())) {  // (read once, at the start)
            ui::notice("Restart BOTWRecompAndroid to apply it.");
            ImGui::PushID("lrz");  // (the driver's own Restart now may be showing too)
            ui::actions_begin();
            ui::actions_next("Restart now", ui::B_PRIMARY);
            if (ui::button("Restart now", ui::B_PRIMARY)) {
                settings_save();
                android_call("restartApp");
            }
            ui::actions_end();
            ImGui::PopID();
        }
        if (!g_log_folder_read) {
            g_log_folder_read = true;
            log_folder_read();
        }
        pthread_mutex_lock(&g_lock);
        std::string folder = g_log_folder;
        pthread_mutex_unlock(&g_lock);
        opt_section("Log file");
        if (opt_toggle("Save a log file", &g_settings.log_file, false,
                       "Writes what the app reports (GPU, driver, errors) to botwrecomp-log.txt in a folder you "
                       "choose (create one, e.g. Download/BOTWRecomp), to open on the phone and send with a "
                       "bug report. Turn it on and play until the problem shows; after a crash, the run "
                       "before is kept as botwrecomp-log-previous.txt.")) {
            changed = true;
            if (g_settings.log_file && folder.empty()) android_call("pickLogFolder");  // (then nativeLogFolderPicked)
            else android_log_file(g_settings.log_file);
        }
        char folder_d[1400];
        if (folder.empty())
            snprintf(folder_d, sizeof folder_d, "%s", tr("No folder chosen: the log stays in the app's own folder, which "
                                                         "Android only lets a computer (adb) read."));
        else snprintf(folder_d, sizeof folder_d, tr("Log folder: %s"), folder.c_str());
        if (opt_button("Log folder", folder_d, folder.empty() ? "Choose" : "Change")) android_call("pickLogFolder");
        if (changed) settings_save();
    }
#endif
    opt_section("Game files");
    opt_info("Game version", version_name(rt_game_version()),
             "Versions 1.0.0, 1.6.0, 1.8.2 and 1.9.0 can be set up side by side, each with its own saves.");
    if (opt_button("Versions and setup", NULL, "Manage")) g_open_files = true;
    static double gb = -1;
    if (gb < 0) gb = rt_game_files_size(g_root.c_str()) / 1e9;
#ifdef __ANDROID__
    // (no file manager to show the folder in)
#elif defined(_WIN32)
    if (opt_button("Show in Explorer", NULL, "Open")) reveal_folder(g_root);
#elif defined(__linux__)
    if (opt_button("Open folder", NULL, "Open")) reveal_folder(g_root);
#else
    if (opt_button("Show in Finder", NULL, "Open")) reveal_folder(g_root);
#endif
    static bool shot_del = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":askdelete");
    {
        char gbs[32];
        snprintf(gbs, sizeof gbs, "%.1f GB", gb);
        std::string del_d = std::string(tr("Frees the space BOTWRecompAndroid's copy of the game files takes. "
                                           "Saves and settings are kept, and your own game files aren't touched: you can "
                                           "set the game files up again from them.")) + "\n\n" + gbs;
        if (opt_button("Delete game files", del_d.c_str(), "Delete") || shot_del) ImGui::OpenPopup("##delfiles"), shot_del = false;  // (test: :askdelete)
    }
    {   // the confirmation (a modal): what goes, what stays
        char body_buf[400];
        snprintf(body_buf, sizeof body_buf, tr("This deletes BOTWRecompAndroid's copy of the game files (%.1f GB)."), gb);
        std::string body = std::string(body_buf) + "\n\n" + tr("Saves and settings are kept. Your own game files aren't touched.");
        if (rt_dev_mode()) {  // (a source checkout: the files are the project's own extracted/)
            bool abs = !g_root.empty() && (g_root[0] == '/' || (g_root.size() > 1 && g_root[1] == ':'));
            std::string where = abs ? g_root : std::string(rt_data_root()) + "/" + g_root;
            body += "\n\nDev checkout: this is " + where;
        }
        if (ui::confirm("##delfiles", "Delete the game files?", body.c_str(), "Delete", true) == 1) {
            bool ok = rt_remove_game_files(g_root.c_str());  // (runtime/paths.c: only what the extraction made)
            set_job(ok ? "Game files deleted." : "Could not delete the game files (not in BOTWRecompAndroid's data folder?).", !ok);
            g_files_deleted = true, gb = -1;
        }
    }
#ifdef __ANDROID__
    opt_section("Saves");
    {
        pthread_mutex_lock(&g_lock);
        std::string msg = g_save_msg;
        bool failed = g_save_failed, sbusy = g_save_busy;
        pthread_mutex_unlock(&g_lock);
        auto save_job = [&](const char *method) {
            pthread_mutex_lock(&g_lock);
            g_save_busy = true, g_save_msg.clear();
            pthread_mutex_unlock(&g_lock);
            android_call(method);
        };
        if (sbusy) opt_disable_next();
        if (opt_button("Export saves", "The saves are in the app's own folder, out of file managers' reach. Export saves "
                       "this version's as one .zip where you choose (to keep, edit, send or move them).", "Export"))
            save_job("pickSaveExport");  // (then nativeSaveDone)
        if (sbusy) opt_disable_next();
        if (opt_button("Import saves", "Replaces them with the saves in a .zip - one exported here, or any holding 0, 1, 2... "
                       "and option.sav. A copy of the ones before is kept (the last 3), and Restore previous saves brings it "
                       "back. A save from a newer version of the game may not load in an older one.", "Import"))
            save_job("pickSaveImport");
        if (sbusy) opt_disable_next();
        if (opt_button("Import from folder", "Takes an emulator's save folder. A copy of the ones before is kept (the last 3).", "Import"))
            save_job("pickSaveImportFolder");
        pthread_mutex_lock(&g_lock);
        if (g_save_copies < 0) g_save_copies = save_copy_exists();
        bool copies = g_save_copies > 0;
        pthread_mutex_unlock(&g_lock);
        if (copies) {
            if (sbusy) opt_disable_next();
            if (opt_button("Restore previous saves", "Brings back the saves from before the last import. The ones now are kept "
                           "as a copy in turn, so this can be undone.", "Restore"))
                save_job("restoreSaveBackup");
        }
        opt_group_end();
        if (!msg.empty()) ui::notice(msg.c_str(), failed);
    }
    opt_section("Settings");
    cfg_rows();
    opt_section("DLC");
    {
        pthread_mutex_lock(&g_lock);
        std::string msg = g_dlc_msg;
        bool failed = g_dlc_failed, dbusy = g_dlc_busy;
        pthread_mutex_unlock(&g_lock);
        bool have = fs_aoc_image() != NULL;
        char damaged_why[128];
        bool damaged = fs_aoc_damaged(damaged_why, sizeof damaged_why);  // (the game then runs without the DLC)
        opt_info("DLC", tr(have ? "Installed" : "Not installed"),
                 "The Expansion Pass - The Master Trials and The Champions' Ballad - for game versions "
                 "1.6.0, 1.8.2 and 1.9.0. Choose the folder with your own DLC's extracted romfs: the "
                 "larger pack (01007EF00011F001, 7,094 files, about 1.4 GB) holds both; the other "
                 "one is only the Ballad's unlock and isn't needed. The DLC isn't included with "
                 "BOTWRecompAndroid.");
        if (dbusy || g_busy) opt_disable_next();
        if (opt_button(have ? "Install again" : "Install DLC", NULL, "Install")) {
            pthread_mutex_lock(&g_lock);
            g_dlc_busy = true, g_dlc_msg.clear();
            pthread_mutex_unlock(&g_lock);
            android_call("pickDlcFolder");  // (then importDlc -> nativeBuildDlc -> nativeDlcDone)
        }
        if (have || damaged) {
            if (dbusy || g_busy) opt_disable_next();
            if (opt_button("Remove DLC", NULL, "Remove")) {
                remove_tree(dlc_dir());
                pthread_mutex_lock(&g_lock);
                g_dlc_msg = tr("DLC removed."), g_dlc_failed = false;
                pthread_mutex_unlock(&g_lock);
            }
        }
        opt_group_end();
        if (damaged) {
            std::string line = std::string(tr("The DLC's file is damaged or incomplete. The game runs "
                                              "without it: reinstall it with Install DLC, or Remove DLC.")) + "\n(" + damaged_why + ")";
            ui::notice(line.c_str(), true);
        }
        float f = g_dlc_frac;
        if (dbusy && f >= 0) {
            char line[100];
            snprintf(line, sizeof line, tr("Installing the DLC... %d%%"), (int)(f * 100));
            ui::notice(line);
        }
        if (!msg.empty()) ui::notice(msg.c_str(), failed);
    }
#endif
    opt_section("Game font");
    import_fonts();
    bool fs = have_font(FONT_STD, 4), fe = have_font(FONT_EXT, 2);
    opt_info("Text", tr(fs ? "Nintendo font (imported)" : "substitute (Hiragino Sans)"),
             "Fonts aren't included. For the original look, dump them from your own Switch and import: "
             "nintendo_udsg-r_std_003.bfttf (text) and nintendo_ext_003.bfttf (button icons). "
             ".ttf versions with the same names work too.");
    opt_info("Button icons", tr(fe ? "imported" : "substitute"));
    static const SDL_DialogFileFilter font_f[] = {{"Switch fonts", "bfttf;ttf"}};
    if (opt_button("Import fonts", NULL, "Import")) SDL_ShowOpenFileDialog(picked_fonts, NULL, g_launcher_win, font_f, 1, NULL, true);
    if ((fs || fe) && opt_button("Use substitute font", NULL, "Use")) remove_fonts();
    opt_group_end();
    if (!g_font_msg.empty()) ui::notice(g_font_msg.c_str());
    opt_end();
}

#ifdef __ANDROID__
// ------------------------------------------------------------------ the start screen, BOTW Mobile UI v2.1
// (design/mobile-menu-v2: TELA-INICIAL.md, CARROSSEL-INICIAL.md, home.css) The Great Plateau under two gradients; the
// project's mark at the top, the game's name, PLAY (gold), SETTINGS and - while the game files aren't ready - SET UP
// GAME FILES on the left; on the right a carousel of the banner and a newer release (both open the project's GitHub);
// the installation, the game's and the app's versions and QUIT (asks first) along the bottom. The actions are the old
// ones: PLAY's first-run questions, Settings' tab memory, Setup's busy state.
static bool g_home_bg;  // the app is in the background (the carousel's timer waits)

// A big action of the start screen: the approved icon, a name over a line of description, an arrow. kind 0 PLAY, 1
// SETTINGS, 2 SET UP GAME FILES.
static int g_home_left_frame = -1;  // the frame one of the home's buttons (PLAY, Settings, Set up) had the cursor
static bool home_button(const char *id, int kind, ui::SheikahIcon ic, const char *name, const char *desc, bool enabled,
                        float w) {
    using namespace ui;
    bool play = kind == 0;
    Font nf = play ? F_PLAY : F_HOME_BUTTON;
    float padx = (play ? 21 : 20) * k, pady = (play ? 16 : 14) * k, isz = play ? 34.0f : 30.0f, gap = (play ? 17 : 15) * k;
    const char *n = tr(name), *d = tr(desc);
    float tw = w - 2 * padx - isz * k - gap - (play ? 22 : 20) * k - 12 * k;
    float dh, nh = size(nf);  // (the name's height: before the description's size override)
    {
        SizeOverride so(13);
        dh = text_size(F_SESSION, d, tw, play ? 0 : 1.45f).y;
    }
    float th = nh + (play ? 3 : 4) * k + dh;
    float h = fmaxf((play ? 77 : 72) * k, 2 * pady + fmaxf(th, isz * k));
    ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + h);
    ImGui::PushID(id);
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    bool hit = ImGui::InvisibleButton("##home", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool foc = nav_focused(), held = ImGui::IsItemActive();
    if (ImGui::IsItemFocused()) g_home_left_frame = ImGui::GetFrameCount();
    bool hov = ImGui::IsItemHovered() && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse;
    ImGui::EndDisabled();
    ImGui::PopID();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float al = enabled ? 1 : 0.4f, r = (play ? 13 : 12) * k;
    ImU32 fill = play ? (hov || held ? UI_RGBA(0xE9, 0xD9, 0xA8, 0xFF) : col::primary_fill)
                      : kind == 2 ? UI_RGBA(0x23, 0x3C, 0x36, 0xED) : UI_RGBA(0x1B, 0x37, 0x38, 0xC7);
    if (!play && (hov || held)) fill = UI_RGBA(0x30, 0x4D, 0x45, 0xFF);
    ImU32 border = play ? UI_RGBA(0xFF, 0xF0, 0xBD, 0x44) : kind == 2 ? UI_RGBA(0xD8, 0xC9, 0x95, 0x55) : UI_RGBA(0xAC, 0xBD, 0xA3, 0x2B);
    dl->AddRectFilled(a, b, alpha(fill, al), r);
    dl->AddRect(a, b, alpha(border, al), r, 0, fmaxf(1, k));
    float cy = (a.y + b.y) * 0.5f, x = a.x + padx;
    sicon(dl, ic, ImVec2(x + isz * k * 0.5f, cy), isz, al);
    x += isz * k + gap;
    float ty = cy - th * 0.5f;
    text(dl, nf, ImVec2(x, ty), alpha(play ? col::primary_text : UI_RGBA(0xE8, 0xE8, 0xD5, 0xFF), al), n);
    {
        SizeOverride so(13);
        text(dl, F_SESSION, ImVec2(x, ty + nh + (play ? 3 : 4) * k),
             alpha(play ? UI_RGBA(0x34, 0x47, 0x3B, 0xFF) : UI_RGBA(0xA5, 0xBB, 0xAF, 0xFF), al), d, tw, play ? 0 : 1.45f);
    }
    // (the arrow: dark on the gold PLAY - the arrow's own tint, not the icon's - light on the others)
    icon(dl, I_ARROW_RIGHT, ImVec2(b.x - padx - (play ? 11 : 10) * k, cy), play ? 22 : 20,
         play ? alpha(IM_COL32(40, 44, 36, 255), 0.75f * al) : alpha(IM_COL32_WHITE, 0.8f * al));
    if (foc) focus_ring(dl, a, b, r);
    return hit && enabled;
}

// The carousel (banner + a newer release): one slide at a time, 5 s each while there are two, a single timer that
// waits while a finger is on it, the cursor is in it, a dialog is open or the app is away, and starts over after any
// manual change. A horizontal swipe changes the slide (never opens it); a tap opens the slide's GitHub page.
static void home_carousel(ImVec2 p, float w, bool draw_only_measure, float *out_h) {
    using namespace ui;
    enum { BANNER, UPDATE };
    int slides[2], n = 0;
    if (g_banner && g_banner_w > 0 && g_banner_h > 0) slides[n++] = BANNER;
    pthread_mutex_lock(&g_update_lock);
    std::string upd = g_update_tag;
    pthread_mutex_unlock(&g_update_lock);
    if (!upd.empty()) slides[n++] = UPDATE;
    *out_h = 0;
    if (!n) return;
    static int shown = BANNER;  // (the slide on screen, by what it is: kept when the other one comes or goes)
    static double next_at;
    static bool paused, swiped, touching;
    static ImVec2 press_at;
    int idx = 0;
    for (int i = 0; i < n; i++) if (slides[i] == shown) idx = i;
    shown = slides[idx];
    // the slide's content: its height decides the card's (at least 258)
    float pad = 24 * k, main_h;
    float img_w = w, img_h = w * 9 / 16;  // (the banner: a 16:9 area, contained)
    char title[160];
    snprintf(title, sizeof title, tr("Version %s is available."), tag_label(upd, false).c_str());
    const char *body = tr("See what changed and download the latest version.");
    // (each slide's own height; the card takes the tallest present, so it doesn't jump when the slides turn, and the
    // shorter one's content sits in its middle - the preview's justify-content: center)
    float banner_h = img_h + 2 * 15 * k + size(F_SESSION) * 1.2f + 7 * k + size(F_BUTTON) * 1.2f, update_h;
    {
        SizeOverride so(10);
        update_h = pad + size(F_SECTION);
    }
    update_h += 14 * k + text_size(F_PROMO_TITLE, title, w - 2 * pad, 1.2f).y + 10 * k +
                text_size(F_HELP, body, w - 2 * pad, 1.5f).y + 16 * k + 48 * k + pad;
    main_h = 258 * k;
    for (int i = 0; i < n; i++) main_h = fmaxf(main_h, slides[i] == BANNER ? banner_h : update_h);
    float nav_h = n > 1 ? 48 * k : 0, h = main_h + nav_h;
    *out_h = h;
    if (draw_only_measure) return;

    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 a = p, b(p.x + w, p.y + h);
    dl->AddRectFilled(a, b, UI_RGBA(0x10, 0x28, 0x2B, 0xEF), 16 * k);
    ImGuiIO &io = ImGui::GetIO();
    double now = ImGui::GetTime();
    bool focus_in = false;
    int step = 0;
    // the slide: one link over its whole area
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID("carousel");
    // Up and down between the buttons on the left stay there: to ImGui the tall card beside them is nearer than the
    // button above (up on Settings went to the card, PLAY could not be reached; the user, 2026-12-01)
    ImGuiContext &gc = *ImGui::GetCurrentContext();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, g_home_left_frame == ImGui::GetFrameCount() && gc.NavMoveScoringItems &&
                                                  (gc.NavMoveDir == ImGuiDir_Up || gc.NavMoveDir == ImGuiDir_Down));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
    bool open = ImGui::InvisibleButton("##slide", ImVec2(w, main_h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    ImGuiID slide_id = ImGui::GetItemID();
    bool sfoc = nav_focused();
    focus_in |= sfoc;
    if (ImGui::IsItemActivated()) press_at = io.MousePos, swiped = false, touching = true;
    if (ImGui::IsItemActive()) {
        float dx = io.MousePos.x - press_at.x, dy = io.MousePos.y - press_at.y;
        if (!swiped && fabsf(dx) > 40 * k && fabsf(dx) > fabsf(dy) * 1.25f) swiped = true, step = dx < 0 ? 1 : -1;
    } else touching = false;
    if (open && swiped) open = false, swiped = false;  // (a swipe never opens the page)
    if (sfoc && n > 1) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step = 1;
        for (ImGuiKey key : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            ImGui::SetKeyOwner(key, slide_id);
    }
    if (open) SDL_OpenURL(shown == BANNER ? "https://github.com/mamcjr/BOTWRecompAndroid" : (RELEASE_PAGE + upd).c_str());
    dl->PushClipRect(a, ImVec2(b.x, a.y + main_h), true);
    if (shown == BANNER) {
        dl->AddRectFilled(a, ImVec2(b.x, a.y + img_h), UI_RGBA(0x10, 0x21, 0x26, 0xFF), 16 * k, ImDrawFlags_RoundCornersTop);
        float s = fminf(img_w / g_banner_w, img_h / g_banner_h), bw = g_banner_w * s, bh = g_banner_h * s;
        ImVec2 i0(a.x + (img_w - bw) * 0.5f, a.y + (img_h - bh) * 0.5f);
        dl->AddImage(BANNER_TEXID, i0, ImVec2(i0.x + bw, i0.y + bh));
        float y = a.y + img_h + 15 * k + (main_h - banner_h) * 0.5f;
        {
            SizeOverride so(13);
            text(dl, F_SESSION, ImVec2(a.x + 18 * k, y), UI_RGBA(0xB7, 0xC7, 0xB7, 0xFF), tr("Made with the community's support"));
        }
        y += size(F_SESSION) * 1.2f + 7 * k;
        SizeOverride so(14);
        const char *cta = tr("See on GitHub");
        float cw = text_size(F_BUTTON, cta).x;
        text(dl, F_BUTTON, ImVec2(a.x + 18 * k, y), col::gold, cta);
        icon(dl, I_ARROW_OUT, ImVec2(a.x + 18 * k + cw + 8 * k + 9 * k, y + size(F_BUTTON) * 0.5f), 18);
    } else {
        float y = a.y + pad + (main_h - update_h) * 0.5f, x = a.x + pad, tw = w - 2 * pad;
        {
            SizeOverride so(10);
            y += text(dl, F_SECTION, ImVec2(x, y), col::gold_text, ui_upper(tr("New version")).c_str(), 0, 0, 1.7f);
        }
        y += 14 * k;
        y += text(dl, F_PROMO_TITLE, ImVec2(x, y), col::text_primary, title, tw, 1.2f, -0.4f) + 10 * k;
        y += text(dl, F_HELP, ImVec2(x, y), UI_RGBA(0xB7, 0xC7, 0xB7, 0xFF), body, tw, 1.5f) + 16 * k;
        dl->AddLine(ImVec2(x, y), ImVec2(x + tw, y), UI_RGBA(0xA8, 0xB9, 0xA5, 0x30), fmaxf(1, k));
        SizeOverride so(14);
        const char *cta = tr("See the update on GitHub");
        float cy = y + 15 * k + (48 * k - 15 * k) * 0.5f;
        text(dl, F_BUTTON, ImVec2(x, cy - size(F_BUTTON) * 0.5f), col::gold, cta);
        icon(dl, I_ARROW_OUT, ImVec2(x + tw - 9 * k, cy), 18);
    }
    dl->PopClipRect();
    if (sfoc) focus_ring(dl, ImVec2(a.x + 7.5f * k, a.y + 7.5f * k), ImVec2(b.x - 7.5f * k, a.y + main_h - 7.5f * k), 12 * k);
    if (n > 1) {  // prev, the dots, Pause / Resume, next - each a 48 target
        float ny = a.y + main_h;
        dl->AddLine(ImVec2(a.x, ny), ImVec2(b.x, ny), UI_RGBA(0xA8, 0xB9, 0xA5, 0x22), fmaxf(1, k));
        auto nav_button = [&](const char *bid, ImVec2 at, float bw) {
            ImGui::SetCursorScreenPos(at);
            ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
            bool c = ImGui::InvisibleButton(bid, ImVec2(bw, 48 * k), ImGuiButtonFlags_EnableNav);
            ImGui::PopStyleColor();
            bool f = nav_focused();
            focus_in |= f;
            if (f) focus_ring(dl, ImVec2(at.x + 6 * k, at.y + 6 * k), ImVec2(at.x + bw - 6 * k, at.y + 42 * k), 8 * k);
            return c;
        };
        const char *pl = tr(paused ? "Resume" : "Pause");
        float pw;
        {
            SizeOverride so(12);
            pw = fmaxf(64 * k, text_size(F_BUTTON, pl).x + 20 * k);
        }
        float dots_w = n * 44 * k, inner = w - 16 * k, free = inner - 48 * k * 2 - dots_w - pw;
        float gap = free / 3, x = a.x + 8 * k;
        if (nav_button("##prev", ImVec2(x, ny), 48 * k)) step = -1;
        icon(dl, I_ARROW_LEFT, ImVec2(x + 24 * k, ny + 24 * k), 18);
        x += 48 * k + gap;
        for (int i = 0; i < n; i++) {
            ImGui::PushID(i);
            if (nav_button("##dot", ImVec2(x, ny + 2 * k), 44 * k) && i != idx) step = i - idx;
            ImGui::PopID();
            dl->AddCircleFilled(ImVec2(x + 21.5f * k, ny + 24 * k), 3.5f * k,
                                i == idx ? UI_RGBA(0xDF, 0xC9, 0x8A, 0xFF) : UI_RGBA(0x82, 0x9B, 0x8B, 0x66), 12);
            x += 44 * k;
        }
        x += gap;
        if (nav_button("##pause", ImVec2(x, ny), pw)) paused = !paused, next_at = now + 5;
        {
            SizeOverride so(12);
            float tw = text_size(F_BUTTON, pl).x;
            text(dl, F_BUTTON, ImVec2(x + (pw - tw) * 0.5f, ny + 24 * k - size(F_BUTTON) * 0.5f), UI_RGBA(0xD8, 0xC9, 0x95, 0xFF), pl);
        }
        x = b.x - 8 * k - 48 * k;
        if (nav_button("##next", ImVec2(x, ny), 48 * k)) step = 1;
        icon(dl, I_ARROW_RIGHT, ImVec2(x + 24 * k, ny + 24 * k), 18);
    }
    dl->AddRect(a, b, UI_RGBA(0xC7, 0xC6, 0xA6, 0x38), 16 * k, 0, fmaxf(1, k));
    ImGui::PopItemFlag();
    ImGui::PopID();
    // the timer: one, 5 s from the last change; it doesn't run while waiting (it starts over when it may again)
    bool waits = n < 2 || paused || touching || focus_in || g_home_bg || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    if (step && n > 1) idx = ((idx + step) % n + n) % n, shown = slides[idx], next_at = now + 5;
    else if (waits || next_at <= 0) next_at = now + 5;
    else if (now >= next_at) idx = (idx + 1) % n, shown = slides[idx], next_at = now + 5;
    ImGui::SetCursorScreenPos(ImVec2(a.x, b.y));
    ImGui::Dummy(ImVec2(0, 0));
}

static void home_draw(ImVec2 ds, const std::string &status, bool busy, Page *page, bool *play, float s) {
    using namespace ui;
    frame_begin(ds.y);
    {   // the art, then home.css's gradients: one from the bottom (header / footer), one from the left (the actions)
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        background_art(bg, ImVec2(0, 0), ds);
        const struct { float at; ImU32 c; } v[] = {{0, UI_RGBA(0x0B, 0x20, 0x27, 0xEF)}, {0.35f, UI_RGBA(0x0E, 0x22, 0x25, 0x42)},
                                                   {0.75f, UI_RGBA(0x0A, 0x1B, 0x24, 0x40)}, {1, UI_RGBA(0x10, 0x21, 0x2B, 0xC2)}};
        for (int i = 0; i < 3; i++) {  // (0deg: from the bottom up)
            float y0 = ds.y * (1 - v[i + 1].at), y1 = ds.y * (1 - v[i].at);
            bg->AddRectFilledMultiColor(ImVec2(0, y0), ImVec2(ds.x, y1), v[i + 1].c, v[i + 1].c, v[i].c, v[i].c);
        }
        const struct { float at; ImU32 c; } hz[] = {{0, UI_RGBA(0x0A, 0x1A, 0x20, 0xF5)}, {0.31f, UI_RGBA(0x0C, 0x20, 0x26, 0xE8)},
                                                    {0.64f, UI_RGBA(0x10, 0x26, 0x2A, 0x73)}, {1, UI_RGBA(0x11, 0x2C, 0x32, 0x2B)}};
        for (int i = 0; i < 3; i++)
            bg->AddRectFilledMultiColor(ImVec2(ds.x * hz[i].at, 0), ImVec2(ds.x * hz[i + 1].at, ds.y), hz[i].c, hz[i + 1].c,
                                        hz[i + 1].c, hz[i].c);
    }
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec4 in = insets();
    ImVec2 A(in.x, in.y), B(ds.x - in.z, ds.y - in.w);
    float W = B.x - A.x, H = B.y - A.y;
    bool low = H / k < 650;  // (home.css: max-height 650, the compact composition)
    {   // the whole composition fits the screen's height, as the reference's does: a landscape phone is ~480 units tall
        // against its 730, and scrolling hid the game's name and cut the banner. Everything is drawn a little smaller
        // together (never the text alone) - the compact header, body and footer, the hero and the actions
        bool setup = !status.empty() || busy;
        float need = low ? 75 + 10 + 20 + 60 + (25 + 94 + 49.5f + 42 + 159 + 3) : 95 + 18 + 30 + 66 + (25 + 127.4f + 64.5f + 42 + 159 + 3);
        if (setup) need += 82;
        k = fminf(k, H / need);
    }
    bool mid = W / k <= 1050;  // (701-1050: the narrower text column)

    // ---- header: the mark (crest, BOTW Recomp, ANDROID) and BETA for a beta build
    // (side margins tighter than home.css's 38 / 54 / 36: on a phone they ate the screen - the user, 2026-11-28)
    float hx = 22 * k, hy = (low ? 16 : 26) * k, mark = 43 * k;
    {
        ImVec2 m0(A.x + hx, A.y + hy);
        dl->AddRectFilled(m0, ImVec2(m0.x + mark, m0.y + mark), UI_RGBA(0x11, 0x28, 0x31, 0x66), 12 * k);
        dl->AddRect(m0, ImVec2(m0.x + mark, m0.y + mark), UI_RGBA(0xC4, 0xAC, 0x66, 0x55), 12 * k, 0, fmaxf(1, k));
        icon(dl, I_CREST, ImVec2(m0.x + mark * 0.5f, m0.y + mark * 0.5f), 25);
        float tx = m0.x + mark + 13 * k, l1 = size(F_BRAND), l2;
        {
            SizeOverride so(9);
            l2 = size(F_BADGE);
        }
        float ty = m0.y + (mark - (l1 + 7 * k + l2)) * 0.5f;
        float bw = text_size(F_BRAND, "BOTW", 0, 0, -0.4f).x;
        text(dl, F_BRAND, ImVec2(tx, ty), col::text_primary, "BOTW", 0, 0, -0.4f);
        {
            SizeOverride so(21);
            text(dl, F_VALUE, ImVec2(tx + bw, ty), UI_RGBA(0xD0, 0xD9, 0xCD, 0xFF), "Recomp", 0, 0, -0.4f);
        }
        SizeOverride so(9);
        text(dl, F_BADGE, ImVec2(tx, ty + l1 + 7 * k), UI_RGBA(0xC3, 0xCB, 0xB4, 0xFF), "ANDROID", 0, 0, 4.4f);
    }
    // the project's Discord server, at the right end (then BETA before it)
    float right_x = B.x - hx;
    {
        float dh = 40 * k;
        ImVec2 dsz = discord_size(dh);
        if (discord_button(ImVec2(right_x - dsz.x, A.y + hy + (mark - dh) * 0.5f), dh)) SDL_OpenURL(DISCORD_INVITE);
        right_x -= dsz.x + 14 * k;
    }
    std::string ver = app_version();
    if (ver.find("beta") != std::string::npos) {
        SizeOverride so(11);
        const char *t = "BETA";
        ImVec2 ts = text_size(F_BADGE, t, 0, 0, 1.8f);
        ImVec2 b1(right_x, A.y + hy + mark * 0.5f + (ts.y + 14 * k) * 0.5f), b0(b1.x - ts.x - 24 * k, b1.y - ts.y - 14 * k);
        dl->AddRectFilled(b0, b1, UI_RGBA(0x15, 0x2C, 0x35, 0x4D), 6 * k);
        dl->AddRect(b0, b1, UI_RGBA(0xE4, 0xCC, 0x89, 0x45), 6 * k, 0, fmaxf(1, k));
        text(dl, F_BADGE, ImVec2(b0.x + 12 * k, b0.y + 7 * k), UI_RGBA(0xEA, 0xD8, 0xA1, 0xFF), t, 0, 0, 1.8f);
    }
    float head_h = 2 * hy + mark;

    // ---- footer: the installation and versions on the left, the app's version and QUIT on the right
    float foot_h = (low ? 60 : 66) * k, foot_y = B.y - foot_h;
    pthread_mutex_lock(&g_lock);
    bool failed = g_job_failed;
    std::string job = g_job;
    pthread_mutex_unlock(&g_lock);
    bool ready = status.empty();
    int state = busy ? 2 : ready ? 0 : failed ? 3 : 1;  // ready, missing, preparing, failed
    {
        dl->AddRectFilled(ImVec2(0, foot_y), ImVec2(ds.x, ds.y), UI_RGBA(0x0E, 0x24, 0x2B, 0xD9));
        dl->AddLine(ImVec2(0, foot_y), ImVec2(ds.x, foot_y), UI_RGBA(0xBD, 0xC8, 0xAC, 0x22), fmaxf(1, k));
        float x = A.x + 22 * k, cy = foot_y + foot_h * 0.5f;
        dl->AddCircleFilled(ImVec2(x + 3 * k, cy), 3 * k, state == 0 ? UI_RGBA(0xA5, 0xC4, 0x9B, 0xFF) : state == 3 ? UI_RGBA(0xDF, 0x9E, 0x88, 0xFF)
                                                                                                 : UI_RGBA(0xD4, 0xBB, 0x76, 0xFF), 12);
        x += 6 * k + 9 * k;
        const char *inst = tr(state == 0 ? "Installation ready" : state == 1 ? "Game files not set up"
                              : state == 2 ? "Setting up the game files" : "Check the game files");
        text(dl, F_APP, ImVec2(x, cy - size(F_APP) * 0.5f), UI_RGBA(0xB1, 0xC3, 0xB6, 0xFF), inst);
        x += text_size(F_APP, inst).x + 15 * k;
        dl->AddLine(ImVec2(x, cy - 6.5f * k), ImVec2(x, cy + 6.5f * k), UI_RGBA(0xA6, 0xB9, 0xA5, 0x33), fmaxf(1, k));
        x += 15 * k;
        char gv[64];
        if (ready) snprintf(gv, sizeof gv, tr("Game %s"), version_name(rt_game_version()));
        else snprintf(gv, sizeof gv, "%s", tr("Game not set up"));
        text(dl, F_APP, ImVec2(x, cy - size(F_APP) * 0.5f), UI_RGBA(0xB1, 0xC3, 0xB6, 0xFF), gv);
        // QUIT (asks first), its approved icon after it
        const char *q = tr("Quit");
        float qw;
        {
            SizeOverride so(14);
            qw = text_size(F_SESSION, q).x + 12 * k + 24 * k + 8 * k;
        }
        ImVec2 q0(B.x - 22 * k - qw, cy - 24 * k);
        ImGui::SetCursorScreenPos(q0);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, 0);
        if (ImGui::InvisibleButton("##quit", ImVec2(qw, 48 * k), ImGuiButtonFlags_EnableNav)) ImGui::OpenPopup("##quit_app");
        ImGui::PopStyleColor();
        bool qf = nav_focused();
        {
            SizeOverride so(14);
            text(dl, F_SESSION, ImVec2(q0.x + 4 * k, cy - size(F_SESSION) * 0.5f), UI_RGBA(0xC6, 0xD0, 0xB9, 0xFF), q);
        }
        sicon(dl, S_EXIT, ImVec2(q0.x + qw - 4 * k - 12 * k, cy), 24);
        if (qf) focus_ring(dl, q0, ImVec2(q0.x + qw, q0.y + 48 * k), 8 * k);
        if (!ver.empty()) {
            char vl_b[96];
            snprintf(vl_b, sizeof vl_b, tr("Version %s"), tag_label(ver, false).c_str());
            std::string vl = vl_b;
            SizeOverride so(11);
            float vw = text_size(F_APP, vl.c_str()).x;
            text(dl, F_APP, ImVec2(q0.x - 24 * k - vw, cy - size(F_APP) * 0.5f), UI_RGBA(0x8E, 0xA7, 0x9A, 0xFF), vl.c_str());
        }
        if (confirm("##quit_app", "Close the app?", "BOTWRecompAndroid closes. Your saves stay as they are.", "Close") == 1) exit(0);
    }

    // ---- the body: the game's name and the actions on the left, the carousel on the right; it scrolls when low
    float body_y = A.y + head_h, body_h = foot_y - body_y;
    float bx = (mid ? 24 : 28) * k, bt = (low ? 10 : 18) * k, bb = (low ? 20 : 30) * k;
    ImGui::SetCursorScreenPos(ImVec2(A.x, body_y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(bx, bt));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * k);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, 0);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, UI_RGBA(0x65, 0x86, 0x7A, 0xFF));
    // (no scrolling: the composition is fitted to the height above)
    ImGui::BeginChild("##home_body", ImVec2(W, body_h), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NavFlattened | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);  // (ItemSpacing 0 stays for the body)
    ImGui::SetScrollY(0);  // (nor does a focus move scroll it)
    dl = ImGui::GetWindowDrawList();
    ImVec2 c0 = ImGui::GetCursorScreenPos();
    float cw = ImGui::GetContentRegionAvail().x, ch = body_h - bt - bb;
    float hero_w = fminf(mid ? 400 * k : 470 * k, cw), act_w = fminf(360 * k, hero_w);
    // the hero's height, to centre it (margin-block: auto)
    float hero_size = low ? 48 : 65;
    float eyebrow_h = size(F_TAB) * 12 / 17 + 13 * k, title_h = 2 * 0.98f * hero_size * k;
    float intro_h = (low ? 12 : 17) * k + 1.5f * 17 * k + (low ? 12 : 22) * k, status_h = 24 * k + 18 * k;
    bool setup_shown = !ready || busy;
    float acts_h = 77 * k + 10 * k + 72 * k + (setup_shown ? 10 * k + 72 * k : 0);
    float hero_h = eyebrow_h + title_h + intro_h + status_h + acts_h + 3 * k;
    float y = c0.y + fmaxf(0, (ch - hero_h) * 0.5f), x = c0.x;
    {   // THE LEGEND OF ZELDA, with a short line before it
        SizeOverride so(12);
        dl->AddLine(ImVec2(x, y + size(F_TAB) * 0.5f), ImVec2(x + 27 * k, y + size(F_TAB) * 0.5f), UI_RGBA(0xD1, 0xC1, 0x8D, 0xFF), fmaxf(1, k));
        text(dl, F_TAB, ImVec2(x + 39 * k, y), UI_RGBA(0xD1, 0xC1, 0x8D, 0xFF), "THE LEGEND OF ZELDA", 0, 0, 3.4f);
        y += size(F_TAB) + 13 * k;
    }
    {
        SizeOverride so(hero_size);
        y += text(dl, F_HERO, ImVec2(x, y), UI_RGBA(0xF0, 0xED, 0xDB, 0xFF), "Breath of\nthe Wild", 0, 0.98f, -2.3f);
    }
    y += (low ? 12 : 17) * k;
    y += text(dl, F_VALUE, ImVec2(x, y), UI_RGBA(0xB5, 0xC5, 0xB9, 0xFF), tr("Hyrule in the palm of your hand."), hero_w, 1.5f);
    y += (low ? 12 : 22) * k;
    {   // the installation's state: ready, what's missing, setting up (a pulsing dot), the failure
        bool dlc = state == 0 && dlc_mixed_in(g_root);  // (#632)
        const char *code_off = codemods_turned_off();
        char off_line[300] = "";
        if (state == 0 && !dlc && *code_off) snprintf(off_line, sizeof off_line, tr(k_mod_code_off), code_off);
        dlc |= *off_line != 0;  // (shown the same way: a notice in the status line)
        std::string st = *off_line ? std::string(off_line)
                       : dlc ? std::string(tr(k_dlc_mixed)) + ". " + tr(k_dlc_mixed_hint)
                       : state == 0 ? tr("Everything is ready to start.") : state == 2 ? tr("Setting up the game files...")
                       : state == 3 && !job.empty() ? tr(job.c_str()) : tr(status.c_str());
        ImU32 c = dlc ? col::notice_text : state == 0 ? UI_RGBA(0xBD, 0xCE, 0xBD, 0xFF) : state == 3 ? col::error_text : col::notice_text;
        SizeOverride so(13);
        float sh = text_size(F_SESSION, st.c_str(), hero_w - 14 * k, 1.5f).y, cy = y + fmaxf(24 * k, sh) * 0.5f;
        ImU32 dot = dlc ? col::status_connecting : state == 0 ? UI_RGBA(0xA7, 0xC8, 0xA3, 0xFF) : state == 3 ? col::error_text : col::status_connecting;
        if (state == 2) dot = alpha(dot, 0.3f + 0.7f * (0.5f + 0.5f * cosf((float)ImGui::GetTime() * 6.2832f)));
        dl->AddCircleFilled(ImVec2(x + 3 * k, cy), 3 * k, dot, 12);
        text(dl, F_SESSION, ImVec2(x + 14 * k, cy - sh * 0.5f), c, st.c_str(), hero_w - 14 * k, 1.5f);
        y += fmaxf(24 * k, sh) + 18 * k;
    }
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    static bool focused_once;
    if (!focused_once) ImGui::SetKeyboardFocusHere(), focused_once = true;
    bool pressed = home_button("play", 0, S_PLAY, "Play", "Start the game", ready && !busy, act_w);
    // first PLAY ever: the aspect ratio question, then how to reach our menu, then the game
    if (pressed) {
        if (!g_settings.aspect_asked) ImGui::OpenPopup("##aspect");
        else if (!g_settings.menu_tip_seen) ImGui::OpenPopup("##menutip");
        else *play = true;
    }
    if (g_tip_test) ImGui::OpenPopup(g_settings.aspect_asked ? "##menutip" : "##aspect"), g_tip_test = false;
    if (aspect_prompt(s)) {
        if (g_settings.menu_tip_seen) *play = true;
        else ImGui::OpenPopup("##menutip");
    }
    if (menu_tip(s)) *play = true;
    ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y + 10 * k));
    if (g_refocus == SETTINGS) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;  // (back from Settings: it stays selected)
    if (home_button("settings", 1, S_SETTINGS, "Settings", "Picture, audio, controls and files", true, act_w)) {
        static bool opened;
        menu_tabs_focus(!opened);  // (first time this session: Files; later: the selected tab)
        opened = true;
        *page = SETTINGS;
    }
    if (setup_shown) {  // (once set up, the game files are kept up in Settings > Files)
        ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y + 10 * k));
        if (g_refocus == SETUP) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;
        if (home_button("setup", 2, S_FILES, "Set up game files", "Pick your copy and prepare the installation", !busy, act_w))
            *page = SETUP;
    }
    float left_bottom = ImGui::GetCursorScreenPos().y;
    {   // the carousel, at the bottom right of the body (and its caption under it)
        float aside_x = c0.x + hero_w + (mid ? 24 : 32) * k, aside_w = c0.x + cw - aside_x;
        float pw = fminf(460 * k, aside_w), ph = 0;
        if (pw >= 300 * k) {
            home_carousel(ImVec2(0, 0), pw, true, &ph);
            if (ph > 0) {
                float cap_h = low ? 0 : 9 * k * 1.3f;
                float py = fmaxf(c0.y, c0.y + ch - 8 * k - cap_h - (cap_h > 0 ? 32 * k : 0) - ph);
                home_carousel(ImVec2(c0.x + cw - pw, py), pw, false, &ph);
                left_bottom = fmaxf(left_bottom, py + ph);
            }
            if (!low) {  // (decorative: dropped first on a low screen)
                SizeOverride so(9);
                const char *cap = tr("EXPLORE. DISCOVER. ADVENTURE.");
                float tw = text_size(F_SESSION, cap, 0, 0, 2.2f).x, cy = c0.y + ch - 8 * k - size(F_SESSION) * 0.5f;
                text(dl, F_SESSION, ImVec2(c0.x + cw - tw, cy - size(F_SESSION) * 0.5f), UI_RGBA(0xE2, 0xE2, 0xCA, 0x9C), cap, 0, 0, 2.2f);
                dl->AddLine(ImVec2(c0.x + cw - tw - 13 * k - 42 * k, cy), ImVec2(c0.x + cw - tw - 13 * k, cy), UI_RGBA(0xD1, 0xC1, 0x8D, 0x88),
                            fmaxf(1, k));
            }
        }
    }
    // (the child adds its top padding again under the content: the content ends bb - bt above the box's bottom, so
    // nothing scrolls while it fits)
    ImGui::SetCursorScreenPos(ImVec2(c0.x, fmaxf(left_bottom + bb, c0.y + ch + bb) - bt - 1));
    ImGui::Dummy(ImVec2(0, 1));
    ImGui::EndChild();
    ImGui::PopStyleVar();
    toast_draw();
}
#endif

#ifdef __ANDROID__
static bool g_files_ready;
extern "C" bool launcher_files_ready(void) { return g_files_ready; }  // (ui/benchmark_ui.mm)
#endif
extern "C" void launcher_run(const char *root) {
    g_root = root;
    g_start_screen = 1;
    // (once per launch, not again after a "Title screen" reboot; on Android this app's own releases, for the start
    // screen's carousel)
    static bool update_checked;
    if (!update_checked && !getenv("LARECOMP_NO_UPDATE_CHECK")) {
        update_checked = true;
        pthread_t t;
        if (pthread_create(&t, NULL, update_thread, NULL) == 0) pthread_detach(t);
    }
    static bool banner_asked;  // (also once per launch)
    if (!banner_asked && !getenv("LARECOMP_NO_BANNER")) {
        banner_asked = true;
        pthread_t t;
        if (pthread_create(&t, NULL, banner_thread, NULL) == 0) pthread_detach(t);
    }
    ui_window_init();
    codemods_recover();  // (#656, after ui_window_init's settings_load: a mod's code that hung the last start is off)
    SDL_Window *win = ui_window();
    g_launcher_win = win;
#ifdef __APPLE__
    CAMetalLayer *layer = (__bridge CAMetalLayer *)ui_metal_layer();
    id<MTLDevice> dev = (__bridge id<MTLDevice>)ui_metal_device();
    id<MTLCommandQueue> queue = [dev newCommandQueue];
#else
    GpuDevice dev = NULL;
#endif

    IMGUI_CHECKVERSION();
    ImGuiContext *prev_ctx = ImGui::GetCurrentContext();  // the in-game menu's, when back here after a reboot
    ImGuiContext *ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigDebugHighlightIdConflicts = false;  // (a message for programmers: not over a player's menu)
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = NULL;
    // fonts belong to this context: back here via "Title screen" (in-place reboot) the previous run's are gone with
    // its context, so load them again (a stale pointer here aborted in PushFont - user, 0.1 RC)
    g_font_small = g_font_menu = g_font_title = NULL;
    // Baloo 2 SemiBold (OFL, shipped: third_party/fonts/Baloo2) - rounded, game-like; it runs small, hence the sizes
    char baloo[1024];
    std::string own = rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo, sizeof baloo) ? baloo : "";
    const char *fonts[] = {getenv("LARECOMP_LAUNCHER_FONT") ? getenv("LARECOMP_LAUNCHER_FONT") : "",  // (test)
                           own.c_str(), "fonts/nintendo_udsgr_std_003.ttf", "/System/Library/Fonts/Avenir Next.ttc",
                           "/System/Library/Fonts/Helvetica.ttc", "C:/Windows/Fonts/segoeui.ttf"};
    static const ImWchar ranges[] = {0x20, 0xFF, 0x2039, 0x203A, 0x2192, 0x2192, 0x2713, 0x2713, 0x25B8, 0x25B8, 0};  // + ‹ › → ✓ ▸
    for (const char *p : fonts) {
        if (g_font_menu || !*p || !file_exists(p)) continue;
        bool b2 = p == own.c_str() || getenv("LARECOMP_LAUNCHER_FONT");
        // (each followed by the menu language's other letters, if it needs any: ui/i18n.mm - not the title's, the
        // app's name)
        g_font_small = io.Fonts->AddFontFromFileTTF(p, 30 * (b2 ? 1.75f : 1), NULL, ranges);
        i18n_merge_fonts(io.Fonts, 30 * (b2 ? 1.75f : 1));
        g_font_menu = io.Fonts->AddFontFromFileTTF(p, 52 * (b2 ? 1.85f : 1), NULL, ranges);
        i18n_merge_fonts(io.Fonts, 52 * (b2 ? 1.85f : 1));
        g_font_title = io.Fonts->AddFontFromFileTTF(p, 92 * (b2 ? 2.3f : 1), NULL, ranges);
    }
    if (!g_font_menu) g_font_small = g_font_menu = g_font_title = io.Fonts->AddFontDefault();
    {   // the v2 menu's Karla faces (ui/ui_theme.mm), baked for the density of the height the start screen renders at
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(win, &pw, &ph);
        ui::add_fonts(io.Fonts, ui::px_per_dp(ph > 0 ? (float)ph : 1080.0f));
    }
    if (!io.Fonts->Build()) {  // (a font ImGui couldn't read left the atlas empty: its upload crashed - ImGui's own font)
        fprintf(stderr, "[ui] the start screen's fonts didn't build: ImGui's default font instead\n");
        io.Fonts->Clear();
        g_font_small = g_font_menu = g_font_title = io.Fonts->AddFontDefault();
    } else io.Fonts->ClearInputData();  // (free per-face font file buffers once the atlas is built: CJK .ttc is ~20 MB each)
    ImGuiStyle &st = ImGui::GetStyle();
    st.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.08f);
    st.Colors[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.14f);
    st.Colors[ImGuiCol_NavCursor] = ImVec4(0.95f, 0.78f, 0.35f, 1);
    st.FrameRounding = st.WindowRounding = 10;
#ifdef __APPLE__
    ImGui_ImplSDL3_InitForMetal(win);
    ImGui_ImplMetal_Init(dev);
#else
    ImGui_ImplSDL3_InitForVulkan(win);
    if (!vk_imgui_backend_init()) {
        fprintf(stderr, "FATAL: ImGui Vulkan backend init failed\n");
        exit(EXIT_FAILURE);
    }
#endif
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, NULL, 0);  // (controllers: launcher_pad_event)
    launcher_pad_open_all();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    std::string status = check_game_files(g_root);
#ifdef __ANDROID__
    if (status.empty()) android_prune_loose();
#endif
    load_background(dev);
    Page page = status.empty() ? MAIN : SETUP;
    bool play = false;
#ifdef __ANDROID__
    if (benchmark_returned() && page == MAIN) page = SETTINGS, g_tab_request_ext = 0;  // (its report, on the Video page)
#endif
    // LARECOMP_LAUNCHER_SHOT=<frame>[:<page>] (test): save build/launcher.png at that frame and exit; page: settings[:<tab>] / askdelete / setup
    long shot_at = getenv("LARECOMP_LAUNCHER_SHOT") ? atol(getenv("LARECOMP_LAUNCHER_SHOT")) : 0, frame = 0;
    if (shot_at) {
#ifdef __APPLE__
        layer.framebufferOnly = NO;
#endif
        const char *pg = strchr(getenv("LARECOMP_LAUNCHER_SHOT"), ':');
        if (pg && (!strncmp(pg + 1, "settings", 8) || !strcmp(pg + 1, "askdelete"))) page = SETTINGS, menu_tabs_focus(true);
        if (pg && !strcmp(pg + 1, "setup")) page = SETUP;
        if (pg && !strncmp(pg + 1, "fail", 4)) page = SETUP, set_failure(atoi(pg + 5));  // (the failure messages)
        if (pg && !strncmp(pg + 1, "settings", 8) && pg[9] == ':') g_tab_request_ext = atoi(pg + 10);  // settings:<tab>
        if (pg && !strcmp(pg + 1, "delete")) page = SETUP, g_confirm_delete = true;
        if (pg && !strcmp(pg + 1, "tip")) g_settings.menu_tip_seen = false, g_tip_test = true;
        if (pg && !strcmp(pg + 1, "aspect")) g_settings.aspect_asked = g_settings.menu_tip_seen = false, g_tip_test = true;
    }

    static int runs;  // (test: =once - only the first time, so a "Title screen" reboot lands on the start screen)
    const char *ap = getenv("LARECOMP_LAUNCHER_AUTOPLAY");
    if (ap && status.empty() && !(runs && !strcmp(ap, "once"))) play = true;  // (test: PLAY at once)
    runs++;
    if (const char *t = getenv("LARECOMP_LAUNCHER_EXTRACT")) {  // (test) <folder>: set the game files up, log, exit
        g_src = t;
        g_busy = true;
        extract_thread(NULL);
        fprintf(stderr, "[launcher] setup: %s -> %s\n", g_job.c_str(), check_game_files(g_root).empty() ? "READY" : "NOT READY");
        exit(0);
    }
    if (const char *t = getenv("LARECOMP_LAUNCHER_SETUP")) {  // (test) <folder>: Set up started on the start screen
        g_src = t;
        g_busy = true;
        page = SETUP;
        pthread_t th;
        pthread_create(&th, NULL, extract_thread, NULL);
        pthread_detach(th);
    }
    if (getenv("LARECOMP_LAUNCHER_DELETE")) {  // (test) what DELETE GAME FILES does, logged; then the start screen
        double gb = rt_game_files_size(g_root.c_str()) / 1e9;
        bool ok = rt_remove_game_files(g_root.c_str());
        status = check_game_files(g_root);
        fprintf(stderr, "[launcher] delete %.1f GB: %s -> %s\n", gb, ok ? "ok" : "refused", status.c_str());
        if (!status.empty()) { g_bg = 0; page = SETUP; }
    }
    while (!play) {
        menu_apply_window_requests(win);  // (the Video tab's Fullscreen)
#ifdef __ANDROID__
        if (status == k_need_all_files) {  // (#712) Android's page once; back with the access given: the start screen
            static bool asked;
            if (!asked) asked = true, fprintf(stderr, "[launcher] game files in place: no access to all files\n"), android_call("openAllFilesAccess");
            static double next;
            if (ImGui::GetTime() >= next) {
                next = ImGui::GetTime() + 1.0;
                status = check_game_files(g_root);
                if (status.empty()) { load_background(dev); page = MAIN; }
            }
        }
#endif
        if (g_files_deleted) {  // (Settings > Prelaunch deleted them)
            g_files_deleted = false;
            status = check_game_files(g_root);
            if (!status.empty()) { g_bg = 0; bind_capture_cancel(); settings_save(); page = SETUP; }
        }
        if (g_open_files) {  // (Settings > Prelaunch: Versions and setup)
            g_open_files = false;
            bind_capture_cancel();
            settings_save();
            page = SETUP;
        }
#ifdef __ANDROID__
        if (g_switching_to && ImGui::GetTime() >= g_switch_at) {  // another game version: the app again, in its folder
            g_switch_at = 1e30;
            settings_save();
            android_call("restartApp");
        }
#endif
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (page == SETTINGS && bind_capture_event(&e)) continue;  // (waiting for a new binding: controls_ui.mm)
            if (!launcher_pad_event(e)) ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) exit(0);
#ifdef __ANDROID__
            if (e.type == SDL_EVENT_DID_ENTER_BACKGROUND) g_home_bg = true;  // (the start screen's carousel waits)
            if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) g_home_bg = false;
#endif
        }
        // extraction finished: re-check, load the background
        pthread_mutex_lock(&g_lock);
        bool busy = g_busy;
        pthread_mutex_unlock(&g_lock);
        static bool was_busy;
        if (was_busy && !busy) {
            pthread_mutex_lock(&g_lock);
            int set_up = g_set_up_version;
            g_set_up_version = 0;
            bool failed = g_job_failed;
            pthread_mutex_unlock(&g_lock);
            if (set_up && set_up != rt_game_version()) {  // (set up beside this one: played now)
                carry_game_code(set_up);
                switch_to_version(set_up);
            }
            status = check_game_files(g_root);
            // (a failure stays on the page with its cause: with this version's files ready, a setup of another folder
            // that failed went back to the start screen without a word)
            // (the DLC's files mixed in: it stays too, saying so)
            if (status.empty() && !g_switching_to && !failed) { load_background(dev); if (!dlc_mixed_in(g_root, true)) page = MAIN; }
        }
        was_busy = busy;
#ifdef __ANDROID__
        g_files_ready = status.empty() && !busy && !g_switching_to;
        if (benchmark_pending() && g_files_ready) play = true;  // (Settings > Video > Benchmark)
#endif
        banner_upload(dev);

#ifdef __APPLE__
        int w, h;
        SDL_GetWindowSizeInPixels(win, &w, &h);
        layer.drawableSize = CGSizeMake(w, h);
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer nextDrawable];
            if (!drawable) { SDL_Delay(16); continue; }
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = drawable.texture;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0.04, 0.05, 0.06, 1);
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            ImGui_ImplMetal_NewFrame(rp);
#else
        {
            // one frame per refresh of the window's display: the swapchain presents without waiting (mailbox, for the
            // game's own pacing: device.c), so the start screen alone would draw as fast as the GPU goes
            static uint64_t next_frame;
            const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win));
            uint64_t period = (uint64_t)(1e9 / (dm && dm->refresh_rate > 1 ? dm->refresh_rate : 60.0f)), now = plat_now_ns();
            bool on_time = next_frame > now && next_frame - now <= period;  // (else late, or the rate changed: start over)
            if (on_time) plat_sleep_until_ns(next_frame);
            next_frame = (on_time ? next_frame : now) + period;
            static const float clear_col[4] = {0.04f, 0.05f, 0.06f, 1};
            if (!vk_frame_begin(clear_col)) { SDL_Delay(16); continue; }
            ImGui_ImplVulkan_NewFrame();
#endif
            ImGui_ImplSDL3_NewFrame();
            // the backend (manual mode, no gamepads of its own) clears HasGamepad every frame, and ImGui then drops the
            // controller presses launcher_pad_event fed in and turns gamepad navigation off: set it again while a
            // controller is connected
            if (input_pad_present()) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            ImGui::NewFrame();

            ImVec2 ds = io.DisplaySize;
            // layout scale (fonts are built for ~2x); upright with Video > Portrait, to a 16:9 band as wide as the
            // window (ui_span.h); in landscape the height, Portrait on or off
            float s = ui_span(ds.x, ds.y, g_settings.portrait) / 720.0f;
            ImGui::GetIO().FontGlobalScale = s * 0.5f;
            ImDrawList *bg = ImGui::GetBackgroundDrawList();
#ifdef __ANDROID__
            const bool v2_home = page == MAIN;  // (the v2 start screen draws its own art and gradients: home_draw)
#else
            const bool v2_home = false;
#endif
            if (v2_home) {
            } else if (g_bg) {  // cover the window, keep the aspect
                float ia = (float)g_bg_w / g_bg_h, wa = ds.x / ds.y;
                ImVec2 uv0(0, 0), uv1(1, 1);
                if (wa > ia) { float v = ia / wa; uv0.y = (1 - v) / 2; uv1.y = 1 - uv0.y; }
                else { float u = wa / ia; uv0.x = (1 - u) / 2; uv1.x = 1 - uv0.x; }
                bg->AddImage(BG_TEXID, ImVec2(0, 0), ds, uv0, uv1);
            } else {
                bg->AddRectFilledMultiColor(ImVec2(0, 0), ds, IM_COL32(18, 34, 40, 255), IM_COL32(40, 70, 64, 255),
                                            IM_COL32(12, 20, 24, 255), IM_COL32(8, 12, 16, 255));
            }
            if (!v2_home) {  // a shadow banner fading in from the left behind the menu, and one from the right behind the version
                const float stops[][2] = {{0.0f, 225}, {0.3f, 215}, {0.44f, 165}, {0.55f, 95}, {0.64f, 35}, {0.74f, 0}};
                for (int i = 0; i + 1 < (int)(sizeof stops / sizeof stops[0]); i++) {
                    ImU32 a = IM_COL32(6, 10, 34, (int)stops[i][1]), b = IM_COL32(6, 10, 34, (int)stops[i + 1][1]);
                    bg->AddRectFilledMultiColor(ImVec2(ds.x * stops[i][0], 0), ImVec2(ds.x * stops[i + 1][0], ds.y), a, b, b, a);
                }
                float y0 = ds.y - 190 * s, y1 = ds.y - 135 * s, y2 = ds.y - 40 * s, y3 = ds.y, x0r = ds.x * 0.5f;
                ImU32 c0 = IM_COL32(6, 10, 34, 0), c1 = IM_COL32(6, 10, 34, 235);
                bg->AddRectFilledMultiColor(ImVec2(x0r, y0), ImVec2(ds.x, y1), c0, c0, c1, c0);  // (feathered top)
                bg->AddRectFilledMultiColor(ImVec2(x0r, y1), ImVec2(ds.x, y2), c0, c1, c1, c0);
                bg->AddRectFilledMultiColor(ImVec2(x0r, y2), ImVec2(ds.x, y3), c0, c1, c0, c0);  // (feathered bottom)
            }

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ds);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
            ImGui::Begin("##launcher", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::SetScrollX(0);  // (the start screen never scrolls; a stray nav move mustn't shift it)
            ImGui::SetScrollY(0);
            float x0 = 90 * s;
            ImGui::SetCursorPos(ImVec2(x0, 120 * s));
            ImGui::PushFont(g_font_title);
            if (page == MAIN && !v2_home) {  // gold to orange, shadowed (not behind the Settings / Game Files windows)
                const char *t = "BOTWRecompAndroid";
                ImVec2 p = ImGui::GetCursorScreenPos();
                text_fx(ImGui::GetWindowDrawList(), ImGui::GetFont(), ImGui::GetFontSize(), p, IM_COL32(255, 232, 120, 255),
                        IM_COL32(255, 138, 48, 255), t, 3 * s);
                ImGui::Dummy(ImGui::CalcTextSize(t));
            }
            ImGui::PopFont();
#ifdef __ANDROID__
            if (page == MAIN && !v2_home) {  // "Android" under the title, after the Android robot's head (Google, CC BY 3.0), in its green
                ImDrawList *dl = ImGui::GetWindowDrawList();
                ImGui::PushFont(g_font_menu);
                float fs = ImGui::GetFontSize();
                ImGui::SetCursorPosX(x0);
                ImVec2 p = ImGui::GetCursorScreenPos();
                p.y -= fs * 0.3f;  // (the title's line runs deep below its letters)
                float r = fs * 0.34f;  // the head: a half disc on its flat side, two antennae, two eyes
                ImVec2 c(p.x + 8 * s + r, p.y + fs * 0.66f);
                const ImU32 green = IM_COL32(61, 220, 132, 255), shade = IM_COL32(4, 8, 30, 150);
                auto head = [&](float dx, float dy, ImU32 col, bool eyes) {
                    ImVec2 o(c.x + dx, c.y + dy);
                    dl->PathArcTo(o, r, IM_PI, 2 * IM_PI, 32);
                    dl->PathFillConvex(col);
                    for (float sg : {-1.0f, 1.0f})
                        dl->AddLine(ImVec2(o.x + sg * r * 0.45f, o.y - r * 0.78f), ImVec2(o.x + sg * r * 0.7f, o.y - r * 1.22f),
                                    col, r * 0.09f);
                    if (eyes)
                        for (float sg : {-1.0f, 1.0f})
                            dl->AddCircleFilled(ImVec2(o.x + sg * r * 0.42f, o.y - r * 0.42f), r * 0.1f, IM_COL32(16, 24, 48, 255));
                };
                head(2.5f * s, 2.5f * s, shade, false);
                head(0, 0, green, true);
                const char *t = "Android";
                ImVec2 tp(c.x + r + fs * 0.28f, p.y);
                for (float d : {2.5f, 1.5f}) dl->AddText(ImGui::GetFont(), fs, ImVec2(tp.x + d * s, tp.y + d * s), shade, t);
                dl->AddText(ImGui::GetFont(), fs, tp, green, t);
                ImGui::PopFont();
            }
#endif
            ImGui::SetCursorPos(ImVec2(x0, 285 * s));
            // typing in a text field / the on-screen keyboard (osk.h): B / Esc are for it, not "back" (from the frame
            // before too, so the Esc that ends the typing doesn't also leave the page)
            static bool typed_before;
            bool typing = typed_before || ui_text_busy();

#ifdef __ANDROID__
            if (v2_home) {
                Page pg = page;
                home_draw(ds, status, busy, &pg, &play, s);
                page = pg;
            } else
#endif
            if (page == MAIN) {
                {  // the four items close together, the block anchored where QUIT always was (the gap to the status
                   // line stays)
                    ImGui::PushFont(g_font_menu);
                    float h = ImGui::CalcTextSize("A").y, sp = ImGui::GetStyle().ItemSpacing.y;
                    ImGui::PopFont();
                    auto pitch = [&](float gap) { return h + 6 + gap * h + (gap >= 0 ? 2 : 1) * sp; };
                    g_menu_gap = -0.18f;
                    ImGui::SetCursorPosY(285 * s + 3 * pitch(0.35f) - 3 * pitch(g_menu_gap));
                }
                ImGui::SetCursorPosX(x0);
                static bool focused_once;
                if (!focused_once) { ImGui::SetKeyboardFocusHere(); focused_once = true; }
                ImVec2 play_at = ImGui::GetCursorScreenPos();
                bool pressed = menu_item("PLAY", status.empty());
                if (status.empty()) {  // PLAY twinkles now and then while the game is ready
                    ImGui::PushFont(g_font_menu);
                    float w = ImGui::CalcTextSize(tr("PLAY")).x, h = ImGui::CalcTextSize(tr("PLAY")).y;
                    ImGui::PopFont();
                    float t = (float)ImGui::GetTime(), ph = fmodf(t, 3.6f), ph2 = fmodf(t + 0.45f, 3.6f);
                    float k1 = ph < 0.9f ? sinf(ph / 0.9f * 3.14159265f) : 0, k2 = ph2 < 0.7f ? sinf(ph2 / 0.7f * 3.14159265f) : 0;
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    sparkle(dl, ImVec2(play_at.x + w + h * 0.05f, play_at.y + h * 0.22f), h * 0.2f, k1, t * 0.6f);
                    sparkle(dl, ImVec2(play_at.x + w - h * 0.32f, play_at.y + h * 0.08f), h * 0.11f, k2 * 0.8f, -t * 0.8f);
                }
                // first PLAY ever: the aspect ratio question, then how to reach our menu, then the game
                if (pressed) {
                    if (!g_settings.aspect_asked) ImGui::OpenPopup("##aspect");
                    else if (!g_settings.menu_tip_seen) ImGui::OpenPopup("##menutip");
                    else play = true;
                }
                if (g_tip_test) ImGui::OpenPopup(g_settings.aspect_asked ? "##menutip" : "##aspect"), g_tip_test = false;
                if (aspect_prompt(s)) {
                    if (g_settings.menu_tip_seen) play = true;
                    else ImGui::OpenPopup("##menutip");
                }
                if (menu_tip(s)) play = true;
                ImGui::SetCursorPosX(x0);
                if (g_refocus == SETTINGS) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;  // (back from Settings: it
                if (menu_item("SETTINGS", true)) {                                             //  stays selected)
                    static bool opened;
                    menu_tabs_focus(!opened);  // (first time this session: Prelaunch; later: the selected tab)
                    opened = true;
                    page = SETTINGS;
                }
                if (!status.empty() || busy) {  // (once set up, the game files are kept up in Settings > Prelaunch)
                    ImGui::SetCursorPosX(x0);
                    if (g_refocus == SETUP) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;
                    if (menu_item("SET UP GAME FILES", !busy)) page = SETUP;
                }
                ImGui::SetCursorPosX(x0);
                if (menu_item("QUIT", true)) exit(0);
                g_menu_gap = 0.35f;
            } else if (page == SETTINGS) {
                // the in-game menu's tabs (runtime/ui/menu.mm); tabs that need a loaded game say so. menu_tabs_draw draws
                // the whole v2 frame (art, header, tabs, content, Back), so the child takes the whole display
                float sc = ds.y / 1080.0f;
                ImVec2 wp = ImGui::GetWindowPos();
                ImGui::SetCursorScreenPos(wp);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0);
                ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                ImGui::BeginChild("##settings", ds, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NavFlattened |
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                ImGui::PopStyleVar(3);
                ImGui::PopStyleColor();
                ImGui::PushFont(g_font_small);
                bool back = false;
                bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);  // (before the pages run, like the menu)
                menu_tabs_draw(sc, g_font_small, g_font_menu, false, prelaunch_tab);
#ifdef __ANDROID__
                extern bool menu_settings_back_requested();
                back |= menu_settings_back_requested();
#endif
                int cap_dev;
                bind_capture_active(&cap_dev, NULL, NULL);
                if (!popup && !typing && cap_dev < 0 && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                    (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    back = true;
                ImGui::PopFont();
                ImGui::EndChild();
                if (back) {
                    bind_capture_cancel();
                    settings_save();
                    page = MAIN, g_refocus = SETTINGS;
                }
            } else {
                // SETUP: the game files, full screen like Settings (option rows: runtime/ui/option_rows.h) - choose the
                // folder with the game files, set up; once set up, delete. Each row's explanation under its name.
                float sc = ds.y / 1080.0f;
                ui::frame_begin(ds.y);
                ImVec2 wp = ImGui::GetWindowPos();
                ImGui::SetCursorScreenPos(wp);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0);
                ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                ImGui::BeginChild("##setup", ds, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NavFlattened |
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                ImGui::PopStyleVar(3);
                ImGui::PopStyleColor();
                ImGui::PushFont(g_font_small);
                ui::background(ImGui::GetWindowDrawList(), wp, ImVec2(wp.x + ds.x, wp.y + ds.y));
                bool back = false;
                // the scrolling content (a column up to 760 wide, centred) and, under it, the footer with Back
                const ImVec4 in = ui::insets();
                const bool popup_before = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);  // (before the rows run)
                const float foot_h = 80 * ui::k + in.w, col_w = fminf(ds.x - 2 * 16 * ui::k, 760 * ui::k);
                ImGui::SetCursorScreenPos(ImVec2(wp.x + (ds.x - col_w) * 0.5f, wp.y));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 24 * ui::k));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
                ImGui::BeginChild("##setup_body", ImVec2(col_w, ds.y - foot_h), ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NavFlattened);
                ImGui::PopStyleColor();
                ImGui::PopStyleVar();
                ui_touch_scroll();

                pthread_mutex_lock(&g_lock);
                std::string src = g_src, job = g_job, job_hint = g_job_hint, job_detail = g_job_detail;
                bool failed = g_job_failed;
                pthread_mutex_unlock(&g_lock);
                bool ready = status.empty() && !busy;  // (set up: the window offers to delete them)
                static double files_gb = -1;
                // chosen: the button says "Change" (the path is in the explanation); choosing again opens the picker again
                std::string src_d = tr("The folder with your own game folders (exefs/romfs, or exefs and a romfs.bin) of The Legend of Zelda: Breath of "
                                       "the Wild for Nintendo Switch: version 1.0.0, 1.6.0, 1.8.2 or 1.9.0 (the last two in "
                                       "Brazilian Portuguese). The version is told from the files, and each one is set up in a place of "
                                       "its own, beside the others. The game isn't included with BOTWRecompAndroid.");
                if (!src.empty()) src_d += std::string(tr("\n\nChosen: ")) + src;
                // the step that's running / its result, under the rows and in the Set up row's explanation
                const std::string &job_line = job;
                bool copied = check_copied_files(g_root).empty();  // (here, the game code to build again: an app update)
                std::string ex_d = tr(native_wanted() ? "Copies the game files BOTWRecompAndroid needs (native game code: "
                                                        "nothing to build). Your own files aren't changed."
                                      : copied ? "The game files are already here: this builds the game code from them again, as "
                                                 "BOTWRecompAndroid needs after an update. It may take a while."
                                               : "Copies the game files BOTWRecompAndroid needs and recompiles the game from them. "
                                                 "This only needs to be done once and may take a while. Your own files aren't changed.");
                if (!job.empty()) ex_d += "\n\n" + std::string(tr(job.c_str())) + (job_hint.empty() ? "" : ".\n" + std::string(tr(job_hint.c_str())));
                if (failed && !job_detail.empty()) ex_d += "\n(" + std::string(tr(job_detail.c_str())) + ")";

                // the controller's cursor starts on the first row (not the X), a few frames while the window lays out
                static int seen_frame = -10, focus_first;  // (not drawn last frame: the window has just opened)
                if (seen_frame != ImGui::GetFrameCount() - 1) focus_first = 4;
                seen_frame = ImGui::GetFrameCount();
                opt_begin("##files", sc);
                opt_page("Files", "Manage the game installation.");
                version_rows(busy, focus_first > 0 && focus_first--);
                // the folder: this version's files when they aren't set up, else another version's (or this one's again)
                opt_section("Your copy of the game");
#ifdef __ANDROID__
                {   // how the game's code runs - chosen before the folder (picking it sets the game up at once): built
                    // from the files (recompiled) or the game's own on the CPU (native: no build; runtime/native.c)
                    static const char *const modes[] = {"Recompiled", "Native (experimental)"};
                    int m = g_settings.native_code ? 1 : 0;
                    if (busy) opt_disable_next();
                    opt_choice("Game code", &m, modes, 2, 0,
                               "Recompiled: the setup rebuilds the game's code for this phone from your files (once, it may "
                               "take a while). Set up this way, the game can still run natively: Video > Native game code.\n\n"
                               "Native: the game's own code runs directly on the phone's CPU, so the setup only copies the "
                               "files - no build. An experiment. Switching to Recompiled later means building the game code "
                               "then.");
                    if ((m == 1) != g_settings.native_code) {
                        g_settings.native_code = m == 1;
                        settings_save();
                        status = check_game_files(g_root);
                    }
                }
                {   // copied, or read where they are (the romfs/: services/fs.c romfs.link; the exefs/ is copied, small)
                    static const char *const ways[] = {"Copy them", "Use them in place"};
                    int w = g_settings.files_in_place ? 1 : 0;
                    if (busy) opt_disable_next();
                    opt_choice("Game files", &w, ways, 2, 0,
                               "Copy them: the setup copies the game data (about 16 GB) into BOTWRecompAndroid's folder - "
                               "your folder can be moved or deleted afterwards.\n\n"
                               "Use them in place: the game reads its data from your folder, no copy - it saves the space "
                               "and the wait. It needs the permission to access all files (Android asks), and the folder "
                               "must stay where it is: moved or deleted, the game files have to be set up again.");
                    if ((w == 1) != g_settings.files_in_place) {
                        g_settings.files_in_place = w == 1;
                        settings_save();
                    }
                }
#endif
                if (busy) opt_disable_next();
#ifdef __ANDROID__
                if (opt_button("Game files folder", src_d.c_str(), src.empty() ? "Select" : "Change"))
                    android_call(g_settings.files_in_place ? "pickGameFolderInPlace" : "pickGameFolder");
#else
                if (opt_button("Game files folder", src_d.c_str(), src.empty() ? "Select" : "Change"))
                    SDL_ShowOpenFolderDialog(picked, NULL, win, NULL, false);
#endif
                if (!ready || !src.empty()) {  // (Android: picking the folder sets it up at once)
                    opt_section("Set up");
                    if (busy || (src.empty() && !copied)) opt_disable_next();
                    if (opt_button("Set up game files", ex_d.c_str(), busy ? "Working..." : "Set up")) {
                        pthread_mutex_lock(&g_lock);
                        g_busy = true;
                        pthread_mutex_unlock(&g_lock);
                        pthread_t t;
                        pthread_create(&t, NULL, extract_thread, NULL);
                        pthread_detach(t);
                    }
                    files_gb = -1;  // (re-measured after a setup)
                }
                if (ready) {
                    // DELETE: frees BOTWRecompAndroid's copy (runtime/paths.c removes only what the setup made, only inside
                    // the data root). Saves, settings and the user's own files stay.
                    if (files_gb < 0) files_gb = rt_game_files_size(g_root.c_str()) / 1e9;
                    char gb[32];
                    snprintf(gb, sizeof gb, "%.1f GB", files_gb);
                    opt_section("Game files");
                    std::string del_d = std::string(tr("Frees the space BOTWRecompAndroid's copy of the game files takes. "
                                                       "Saves and settings are kept, and your own game files aren't touched: you can "
                                                       "set the game files up again from them.")) + "\n\n" + gb;
                    if (opt_button("Delete game files", del_d.c_str(), "Delete")) g_confirm_delete = true;
                    if (g_confirm_delete && !ImGui::IsPopupOpen("##setupdel")) ImGui::OpenPopup("##setupdel");
                    int answer = ui::confirm("##setupdel", "Delete the game files?", "Deletes the extracted game files now.", "Delete", true);
                    if (answer == 1) {
                        bool ok = rt_remove_game_files(g_root.c_str());
                        status = check_game_files(g_root);
                        if (ok) set_job("Game files deleted.");
                        else set_job("Couldn't delete the game files", true, "They aren't in BOTWRecompAndroid's data folder, "
                                     "so they were left alone.");
                        if (!status.empty()) g_bg = 0;
                        files_gb = -1;
                    }
                    if (answer) g_confirm_delete = false;
                }
                if (status.empty() && !busy && dlc_mixed_in(g_root)) {  // (#632: the DLC's files mixed into the game's)
                    opt_group_end();
                    ImGui::Dummy(ImVec2(0, 14 * ui::k));
                    std::string line = std::string(tr(k_dlc_mixed)) + "\n" + tr(k_dlc_mixed_hint);
                    ui::notice(line.c_str(), false);
                }
                if (!job_line.empty()) {  // the current step / result (a notice: gold while it runs or done, red on failure)
                    opt_group_end();
                    ImGui::Dummy(ImVec2(0, 14 * ui::k));
                    std::string line = tr(job_line.c_str());
                    if (failed && !job_hint.empty()) line += "\n" + std::string(tr(job_hint.c_str()));  // (what to do next)
                    if (failed && !job_detail.empty()) line += "\n(" + std::string(tr(job_detail.c_str())) + ")";  // (its cause: only what the player does about it is translated)
                    ui::notice(line.c_str(), failed);
                }
                opt_end();
                ImGui::EndChild();  // ##setup_body
                {   // the footer: Back (not while the setup runs: input waits)
                    ImVec2 fa(wp.x, wp.y + ds.y - foot_h), fb(wp.x + ds.x, wp.y + ds.y);
                    ImGui::GetWindowDrawList()->AddRectFilled(fa, fb, ui::col::footer_fill);
                    ImGui::SetCursorScreenPos(ImVec2(wp.x + fmaxf(in.x, 0) + 16 * ui::k, fa.y + (foot_h - in.w - 48 * ui::k) * 0.5f));
                    if (!busy && ui::button("Back", ui::B_BACK, ui::I_ARROW_LEFT)) back = true;
                }
                // (B / Esc: the delete question or any list open takes it first)
                if (!popup_before && !g_confirm_delete && !busy && !typing && !opt_modal_open() &&
                    (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    back = true;
                ImGui::PopFont();
                ImGui::EndChild();
                if (back && !busy) {
                    settings_save();
                    g_confirm_delete = false;
                    page = MAIN, g_refocus = SETUP;
                }
                static bool test_busy = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":extracting");
                if (busy || test_busy) {  // extracting: everything dimmed, a progress bar in front (input waits)
                    ImDrawList *fg = ImGui::GetForegroundDrawList();
                    ImVec2 o = ImGui::GetMainViewport()->Pos;
                    fg->AddRectFilled(o, ImVec2(o.x + ds.x, o.y + ds.y), IM_COL32(0, 0, 0, 170));
                    float f = test_busy ? 0.42f : extract_progress();
                    // (while the game code is built: what's happening, on whose files - runtime/gamebuild.c)
                    bool recompiling = g_build_frac >= 0;
                    const char *title = tr(recompiling ? "Recompiling the game" : "Setting up the game files");
                    const char *notes[2];
                    int nnotes = 0;
                    if (recompiling) notes[nnotes++] = tr("This only needs to be done once and may take a while.");
                    if (g_dlc_mixed) notes[nnotes++] = tr(k_dlc_mixed);
                    float tfs = g_font_menu->FontSize * 0.75f, sfs = g_font_small->FontSize * 0.85f;
                    ImVec2 ts = g_font_menu->CalcTextSizeA(tfs, FLT_MAX, 0, title);
                    float line_h = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, "A").y;
                    float pw = fminf(ds.x * 0.6f, 900 * sc), bar_y = 36 * sc + ts.y + 30 * sc;
                    for (int i = 0; i < nnotes; i++)  // (wide enough for its text, within the window)
                        pw = fmaxf(pw, g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, notes[i]).x + 96 * sc);
                    pw = fminf(fmaxf(pw, ts.x + 96 * sc), ds.x - 32 * sc);
                    float ph = bar_y + 24 * sc + 26 * sc + line_h + (nnotes ? 14 * sc + nnotes * line_h : 0) + 40 * sc;
                    ImVec2 a(o.x + (ds.x - pw) * 0.5f, o.y + (ds.y - ph) * 0.5f), b(a.x + pw, a.y + ph);
                    fg->AddRectFilled(a, b, IM_COL32(15, 23, 20, 250), 14 * sc);
                    fg->AddRect(a, b, IM_COL32(236, 194, 84, 140), 14 * sc, 0, 1.5f * sc);
                    fg->AddText(g_font_menu, tfs, ImVec2((a.x + b.x - ts.x) * 0.5f, a.y + 36 * sc), IM_COL32(236, 194, 84, 255), title);
                    ImVec2 ba(a.x + 48 * sc, a.y + bar_y), bb(b.x - 48 * sc, a.y + bar_y + 24 * sc);
                    fg->AddRectFilled(ba, bb, IM_COL32(255, 255, 255, 25), 12 * sc);
                    if (f > 0) fg->AddRectFilled(ba, ImVec2(ba.x + (bb.x - ba.x) * f, bb.y), IM_COL32(236, 194, 84, 255), 12 * sc);
                    char line[200];
#ifdef __ANDROID__
                    if (!test_busy && job == "Looking for the game files..." && g_searched > 0)  // (#373)
                        snprintf(line, sizeof line, "%s   (%d)", tr(job.c_str()), (int)g_searched);
                    else
#endif
                    snprintf(line, sizeof line, "%s   %d%%", tr(test_busy ? "Setting up the game files..." : job.c_str()),
                             (int)(f * 100));
                    ImVec2 ls = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, line);
                    fg->AddText(g_font_small, sfs, ImVec2((a.x + b.x - ls.x) * 0.5f, bb.y + 26 * sc), IM_COL32(220, 216, 205, 255), line);
                    for (int i = 0; i < nnotes; i++) {
                        ImVec2 ns = g_font_small->CalcTextSizeA(sfs, FLT_MAX, 0, notes[i]);
                        fg->AddText(g_font_small, sfs, ImVec2((a.x + b.x - ns.x) * 0.5f, bb.y + 26 * sc + (i + 1) * line_h + 14 * sc),
                                    IM_COL32(150, 148, 140, 255), notes[i]);
                    }
                }
            }

            if (g_switching_to) {  // (Android) starting again in another game version: everything dimmed, saying so
                ImDrawList *fg = ImGui::GetForegroundDrawList();
                ImVec2 o = ImGui::GetMainViewport()->Pos;
                fg->AddRectFilled(o, ImVec2(o.x + ds.x, o.y + ds.y), IM_COL32(0, 0, 0, 170));
                std::string t = std::string(tr("Starting version")) + " " + version_name(g_switching_to) + "...";
                float tfs = g_font_menu->FontSize * 0.75f;
                ImVec2 ts = g_font_menu->CalcTextSizeA(tfs, FLT_MAX, 0, t.c_str());
                fg->AddText(g_font_menu, tfs, ImVec2(o.x + (ds.x - ts.x) * 0.5f, o.y + (ds.y - ts.y) * 0.5f),
                            IM_COL32(236, 194, 84, 255), t.c_str());
            }

            // status (lower left) and version (lower right) - not under the Settings / Game Files windows
            if (page == MAIN && !v2_home) {
            ImGui::PushFont(g_font_small);
            ImGui::SetCursorPos(ImVec2(x0, ds.y - 118 * s));
            if (status.empty() && dlc_mixed_in(g_root)) {  // (what to do: Settings > Files > Versions and setup)
                ImGui::TextColored(ImVec4(1, 0.72f, 0.4f, 1), "!  %s", tr(k_dlc_mixed));
                ImGui::SetCursorPosX(x0);
                ImGui::TextColored(ImVec4(0.66f, 0.76f, 0.98f, 1), "Nintendo Switch  \xc2\xb7  v%s", version_name(rt_game_version()));
            } else if (status.empty()) {
                {  // a drawn check mark (the Switch font has no ✓)
                    ImVec2 p = ImGui::GetCursorScreenPos();
                    float u = ImGui::GetTextLineHeight();
                    ImU32 g = IM_COL32(140, 230, 140, 255);
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + u * 0.1f, p.y + u * 0.55f), ImVec2(p.x + u * 0.35f, p.y + u * 0.8f), g, u * 0.12f);
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + u * 0.35f, p.y + u * 0.8f), ImVec2(p.x + u * 0.85f, p.y + u * 0.2f), g, u * 0.12f);
                    ImGui::SetCursorPosX(x0 + u * 1.3f);
                }
                ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.55f, 1), "%s", tr("Game files ready."));
                ImGui::SetCursorPosX(x0);
                ImGui::TextColored(ImVec4(0.66f, 0.76f, 0.98f, 1), "Nintendo Switch  \xc2\xb7  v%s", version_name(rt_game_version()));
            } else {
                ImGui::TextColored(ImVec4(1, 0.72f, 0.4f, 1), "!  %s", tr(busy ? "Setting up the game files..." : status.c_str()));
                ImGui::SetCursorPosX(x0);
                ImGui::TextDisabled("%s", tr("Set up the game files to play."));
            }
            if (const char *f = getenv("LARECOMP_LAUNCHER_FONT")) {  // (test) which typeface this window shows
                const char *b = strrchr(f, '/');
                ImGui::GetWindowDrawList()->AddText(ImVec2(ImGui::GetWindowPos().x + 20 * s, ImGui::GetWindowPos().y + 16 * s),
                                                    IM_COL32(255, 255, 255, 255), b ? b + 1 : f);
            }
            {  // version, and a newer release when the update check found one (lower right). The background is
               // always the title movie's still: bright clouds here, under a shadow banner from the right
                ImDrawList *dl = ImGui::GetWindowDrawList();
                ImFont *font = ImGui::GetFont();
                float fs = ImGui::GetFontSize(), right = ImGui::GetWindowPos().x + ds.x - 60 * s;
                auto text = [&](ImVec2 p, float size, ImU32 col, const char *t, bool bold) {
                    for (float d : {2.5f, 1.5f, 0.8f}) dl->AddText(font, size, ImVec2(p.x + d * s, p.y + d * s), IM_COL32(4, 8, 30, 150), t);
                    dl->AddText(font, size, p, col, t);
                    if (bold) dl->AddText(font, size, ImVec2(p.x + 0.7f * s, p.y), col, t);
                };
#ifdef __ANDROID__
                std::string ver = app_version();  // this app's versionName, not the PC version's tag
                if (!ver.empty()) ver = tag_label(ver, true);  // "Version 0.2.0-beta", as the PC version shows its own
#else
                std::string ver = tag_label(LARECOMP_VERSION, true);
#endif
                float vs = fs * 1.4f, y = ImGui::GetWindowPos().y + ds.y - 134 * s;
                if (g_banner) {  // the banner (banner/README.md) above the version: up to a third of the width, in the
                                 // right half (clear of the menu), below the top margin, its corner on the version's
                    float bw = fminf(ds.x / 3, ds.x * 0.5f - 60 * s), bh = bw * g_banner_h / g_banner_w;
                    float bottom = y - 14 * s, max_h = bottom - (ImGui::GetWindowPos().y + 40 * s);
                    if (bh > max_h) bh = max_h, bw = bh * g_banner_w / g_banner_h;
                    if (bw > 120 * s) {
                        ImVec2 b0(right - bw, bottom - bh), b1(right, bottom);
                        float r = 12 * s;
                        for (float d : {7.0f, 4.0f, 2.0f})  // (a soft shadow, as the text's)
                            dl->AddRectFilled(ImVec2(b0.x + d * s, b0.y + d * s), ImVec2(b1.x + d * s, b1.y + d * s),
                                              IM_COL32(4, 8, 30, 60), r + d * s);
                        ImGui::SetCursorScreenPos(b0);
                        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);  // (not a stop for the controller's menu moves)
                        bool click = ImGui::InvisibleButton("banner", ImVec2(bw, bh));
                        ImGui::PopItemFlag();
                        bool link = !g_banner_link.empty(), hover = link && ImGui::IsItemHovered();
                        dl->AddImageRounded(BANNER_TEXID, b0, b1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, r);
                        dl->AddRect(b0, b1, hover ? IM_COL32(255, 214, 64, 255) : IM_COL32(236, 194, 84, 150), r, 0,
                                    (hover ? 2.5f : 1.5f) * s);
                        if (hover) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        if (click && link) SDL_OpenURL(g_banner_link.c_str());
                    }
                }
                ImVec2 vsz = font->CalcTextSizeA(vs, FLT_MAX, 0, ver.c_str());
                text(ImVec2(right - vsz.x, y), vs, IM_COL32(255, 255, 255, 255), ver.c_str(), false);
                pthread_mutex_lock(&g_update_lock);
                std::string upd = g_update_tag;
                pthread_mutex_unlock(&g_update_lock);
                if (!upd.empty()) {
                    const char *arrow = font->FindGlyphNoFallback(0x2192) ? " \xe2\x86\x92" : " \xe2\x96\xb8";
                    std::string pre = "Update available!  ", link = "DOWNLOAD " + tag_label(upd, false) + arrow;
                    float wp = font->CalcTextSizeA(fs, FLT_MAX, 0, pre.c_str()).x;
                    ImVec2 lsz = font->CalcTextSizeA(fs, FLT_MAX, 0, link.c_str());
                    ImVec2 lp(right - lsz.x, y + vsz.y + 2 * s);
                    text(ImVec2(lp.x - wp, lp.y), fs, IM_COL32(200, 214, 250, 255), pre.c_str(), false);
                    ImGui::SetCursorScreenPos(lp);
                    bool click = ImGui::InvisibleButton("update", lsz);
                    bool hover = ImGui::IsItemHovered();
                    // the menu's hover colours (yellow to orange), lighter while the link itself is hovered
                    ImU32 col = hover ? IM_COL32(255, 238, 150, 255) : IM_COL32(255, 214, 64, 255);
                    ImU32 col_b = hover ? IM_COL32(255, 196, 110, 255) : IM_COL32(255, 160, 50, 255);
                    text_fx(dl, font, fs, lp, col, col_b, link.c_str(), 1.5f * s);
                    text_fx(dl, font, fs, ImVec2(lp.x + 0.7f * s, lp.y), col, col_b, link.c_str(), 0);  // (faux bold)
                    if (hover) {
                        dl->AddLine(ImVec2(lp.x, lp.y + lsz.y), ImVec2(lp.x + lsz.x, lp.y + lsz.y), col, 1.5f * s);
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    }
                    if (click) SDL_OpenURL((RELEASE_PAGE + upd).c_str());
                }
            }
            ImGui::PopFont();
            }
            ImGui::End();
            ImGui::PopStyleColor();
            osk_draw(g_font_menu, s * 0.7f);  // (a text field activated with the controller)
            typed_before = ui_text_busy();

            ImGui::Render();
#ifdef __APPLE__
            ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cb, enc);
            [enc endEncoding];
            id<MTLTexture> shot = nil;
            if (shot_at && ++frame == shot_at) {
                MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:drawable.texture.pixelFormat
                                             width:drawable.texture.width height:drawable.texture.height mipmapped:NO];
                td.storageMode = MTLStorageModeShared;
                shot = [dev newTextureWithDescriptor:td];
                id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
                [bl copyFromTexture:drawable.texture toTexture:shot];
                [bl endEncoding];
            }
            [cb presentDrawable:drawable];
            [cb commit];
            if (shot) {
                [cb waitUntilCompleted];
                save_png(shot, getenv("LARECOMP_SHOT_PATH") ? getenv("LARECOMP_SHOT_PATH") : "build/launcher.png");
                exit(0);
            }
#else
            if (vk_rendering_active())
                ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)vk_frame_cmd());
            bool shot = shot_at && ++frame == shot_at;
            vk_frame_end(shot ? getenv("LARECOMP_SHOT_PATH") ? getenv("LARECOMP_SHOT_PATH") : "build/launcher.png" : NULL);
            if (shot) exit(0);
#endif
        }
    }
    // play: hand the window to the game
    settings_save();
#ifdef __ANDROID__
    if (vk_precompile_enabled(false) && vk_precompile_begin(g_root.c_str())) {
        bool detached = false;
        while (!detached) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                ImGui_ImplSDL3_ProcessEvent(&ev);
                if (ev.type == SDL_EVENT_QUIT) {
                    vk_precompile_stop_and_drain();
                    exit(0);
                }
                if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                    (ev.gbutton.button == SDL_GAMEPAD_BUTTON_EAST || ev.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH)) {
                    vk_precompile_detach_to_background();
                    detached = true;
                }
            }
            PrecompileProgress pr;
            vk_precompile_get_progress(&pr);
            if (pr.done || detached) break;
            const char *skip_e = getenv("LARECOMP_PRECOMPILE_SKIP_MS");
            uint32_t skip_ms = (skip_e && *skip_e) ? (uint32_t)strtoul(skip_e, NULL, 10) : 0u;
            if (skip_ms && pr.elapsed_ms >= skip_ms) {
                vk_precompile_detach_to_background();
                detached = true;
                break;
            }

            static const float clear_col[4] = {0.04f, 0.05f, 0.06f, 1.0f};
            if (!vk_frame_begin(clear_col)) { SDL_Delay(16); continue; }
            vk_imgui_backend_init();
            ImGui_ImplVulkan_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();

            ImVec2 ds = io.DisplaySize;
            float s = ds.y / 720.0f;
            ImGui::GetIO().FontGlobalScale = s * 0.5f;
            ImDrawList *bg = ImGui::GetBackgroundDrawList();
            if (g_bg) {
                float ia = (float)g_bg_w / g_bg_h, wa = ds.x / ds.y;
                ImVec2 uv0(0, 0), uv1(1, 1);
                if (wa > ia) { float v = ia / wa; uv0.y = (1 - v) / 2; uv1.y = 1 - uv0.y; }
                else { float u = wa / ia; uv0.x = (1 - u) / 2; uv1.x = 1 - uv0.x; }
                bg->AddImage(BG_TEXID, ImVec2(0, 0), ds, uv0, uv1);
            }
            bg->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(8, 12, 18, 200));

            ImVec2 card(560 * s, 260 * s);
            ImGui::SetNextWindowPos(ImVec2((ds.x - card.x) * 0.5f, (ds.y - card.y) * 0.5f));
            ImGui::SetNextWindowSize(card);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.11f, 0.13f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.84f, 0.78f, 0.58f, 0.45f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f * s);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * s, 24 * s));
            ImGui::Begin("##precompile", NULL,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImGui::PushFont(g_font_menu);
            ImGui::TextColored(ImVec4(0.95f, 0.88f, 0.64f, 1.0f), "%s", tr("Preparing shaders"));
            ImGui::PopFont();
            ImGui::PushFont(g_font_small);
            const char *stage_lbl = tr("Scanning shader archives...");
            if (pr.stage == PRECOMPILE_STAGE_CORE_SHADERS) stage_lbl = tr("Compiling core shaders...");
            else if (pr.stage == PRECOMPILE_STAGE_EFFECT_SHADERS) stage_lbl = tr("Compiling effect shaders...");
            else if (pr.stage == PRECOMPILE_STAGE_PIPELINES) stage_lbl = tr("Warming graphics pipelines...");
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.76f, 0.84f, 0.80f, 1.0f), "%s", stage_lbl);
            ImGui::Spacing();

            float frac = 0.0f;
            if (pr.stage == PRECOMPILE_STAGE_PIPELINES && pr.pipes_total > 0)
                frac = (float)pr.pipes_done / (float)pr.pipes_total;
            else if (pr.shaders_total > 0)
                frac = (float)pr.shaders_done / (float)pr.shaders_total;
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.85f, 0.75f, 0.44f, 1.0f));
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 18 * s), "");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::Text("%s %u / %u    %s %u / %u",
                        tr("Shaders:"), pr.shaders_done, pr.shaders_total,
                        tr("Pipelines:"), pr.pipes_done, pr.pipes_total);
            ImGui::Spacing();
            ImGui::Spacing();
            if (ImGui::Button(tr("Skip / Run in Background"), ImVec2(-1.0f, 44 * s))) {
                vk_precompile_detach_to_background();
                detached = true;
            }
            ImGui::PopFont();
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(2);

            ImGui::Render();
            if (vk_rendering_active())
                ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)vk_frame_cmd());
            vk_frame_end(NULL);
            SDL_Delay(16);
        }
    }
#endif
#ifdef __APPLE__
    ImGui_ImplMetal_Shutdown();
#else
    vk_imgui_backend_shutdown();
#endif
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev_ctx);
    g_bg = 0;
    g_banner = 0;  // (its pixels stay: uploaded again by a later start screen)
    g_start_screen = 0;
}
