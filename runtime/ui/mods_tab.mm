// The menu's Mods page (Android; LASRecompAndroid's): the game mods in mods/ (runtime/mods.c), each on or off, its own
// note (its .txt: the authors, the credits) as the description, and Import a mod folder
// (BOTWRecompAndroidActivity.importMod: the Android folder picker; the folder is copied into this game version's
// mods/), or Import a .bnp file (a BCML mod: BOTWRecompAndroidActivity.importBnp unpacks it with runtime/bnp.c; its
// changes are merged with the game's files at the game's start, runtime/mods.c). On or off applies when the game starts again.
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <string>

#include "i18n.h"
#include "imgui.h"
#include "option_rows.h"
#include "ui_theme.h"

extern "C" {
#include "../cheatvm.h"
#include "../mods.h"
#include "../paths.h"
#include "../settings.h"
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_msg;  // the last import's outcome (set from the activity's thread)
static bool g_busy;

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeModImportDone(JNIEnv *env, jclass,
                                                                                                          jstring message) {
    const char *text = env->GetStringUTFChars(message, NULL);
    pthread_mutex_lock(&g_lock);
    g_msg = text ? text : "";
    g_busy = false;
    pthread_mutex_unlock(&g_lock);
    if (text) env->ReleaseStringUTFChars(message, text);
}

// The activity's .bnp import (its thread): the file at bnp unpacked into dir (runtime/bnp.h). "" done, else why not.
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeBnpUnpack(JNIEnv *env, jclass,
                                                                                                       jstring bnp, jstring dir) {
    const char *b = env->GetStringUTFChars(bnp, NULL), *d = env->GetStringUTFChars(dir, NULL);
    char why[400] = "";
    if (b && d && !bnp_unpack(b, d, why, sizeof why) && !why[0]) snprintf(why, sizeof why, "The .bnp could not be unpacked.");
    if (b) env->ReleaseStringUTFChars(bnp, b);
    if (d) env->ReleaseStringUTFChars(dir, d);
    return env->NewStringUTF(why);
}

static void import_mod(bool bnp) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = env->GetObjectClass(act);
    // (Game Files > Game files: Use them in place - the mod read where it is too, mods/<name>.link: runtime/mods.c;
    // a .bnp is always unpacked into the app)
    jmethodID m = env->GetStaticMethodID(c, bnp ? "importBnp" : g_settings.files_in_place ? "importModInPlace" : "importMod",
                                         "(Ljava/lang/String;)V");
    bool called = false;
    if (m) {
        char dir[1200];  // (this game version's data folder: each version reads its own mods)
        snprintf(dir, sizeof dir, "%s/mods", rt_data_root());
        jstring d = env->NewStringUTF(dir);
        env->CallStaticVoidMethod(c, m, d);
        env->DeleteLocalRef(d);
        called = true;
    }
    if (env->ExceptionCheck()) env->ExceptionClear(), called = false;
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(act);
    pthread_mutex_lock(&g_lock);
    g_busy = called;
    g_msg = called ? "" : bnp ? "0|Could not open the file picker." : "0|Could not open the folder picker.";
    pthread_mutex_unlock(&g_lock);
}

// ---- Import cheat file, the Cheats tab's button (#735, #728): where the app's folder can't be written to by the user
// (HarmonyOS, some phones), BOTWRecompAndroidActivity.importCheat opens the system file picker and copies the picked
// Atmosphere .txt to the file runtime/cheatvm.c loads. Its answer, nativeCheatImportDone: "1|" imported, "3|<backup>"
// imported over an old file, "0|<why>" failed, "2|" cancelled, "4|<version>" not imported: it is another game version's
// ("4|": a build we don't know). The page reads the file again (on its own thread).
static std::string g_cheat_msg;
static bool g_cheat_busy, g_cheat_reload;

extern "C" JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeCheatImportDone(JNIEnv *env, jclass,
                                                                                                           jstring message) {
    const char *text = env->GetStringUTFChars(message, NULL);
    pthread_mutex_lock(&g_lock);
    g_cheat_msg = text ? text : "";
    g_cheat_busy = false;
    g_cheat_reload = g_cheat_msg[0] == '1' || g_cheat_msg[0] == '3';
    pthread_mutex_unlock(&g_lock);
    if (text) env->ReleaseStringUTFChars(message, text);
}

// The picked file's name, before anything is copied: "" fine (or the name doesn't say), else the answer for the above. The
// file goes in under this version's build ID, so another version's codes would run here and change the wrong places.
extern "C" JNIEXPORT jstring JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeCheatNameCheck(JNIEnv *env, jclass,
                                                                                                             jstring name) {
    const char *n = name ? env->GetStringUTFChars(name, NULL) : NULL;
    int v = n ? cheatvm_other_version(n) : -1;
    char r[24] = "";
    if (v > 0) snprintf(r, sizeof r, "4|%d.%d.%d", v / 100, v / 10 % 10, v % 10);
    else if (!v) snprintf(r, sizeof r, "4|");
    if (n) env->ReleaseStringUTFChars(name, n);
    return env->NewStringUTF(r);
}

static void import_cheat(void) {
    const char *bid = cheatvm_build_id();
    char target[1500] = "";
    // (the file that was loaded is replaced where it is - it may be named with other digits or case; else <build id>.txt)
    if (cheatvm_loaded() && !cheatvm_moved_from()[0] && cheatvm_file()[0]) snprintf(target, sizeof target, "%s", cheatvm_file());
    else if (bid[0]) snprintf(target, sizeof target, "%s/%s.txt", cheatvm_folder(), bid);
    bool called = false;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (target[0] && env && act) {
        jclass c = env->GetObjectClass(act);
        jmethodID m = env->GetStaticMethodID(c, "importCheat", "(Ljava/lang/String;)V");
        if (m) {
            jstring t = env->NewStringUTF(target);
            env->CallStaticVoidMethod(c, m, t);
            env->DeleteLocalRef(t);
            called = true;
        }
        if (env->ExceptionCheck()) env->ExceptionClear(), called = false;
        env->DeleteLocalRef(c);
        env->DeleteLocalRef(act);
    }
    pthread_mutex_lock(&g_lock);
    g_cheat_busy = called;
    g_cheat_msg = called ? "" : !target[0] ? "0|The game's build ID is not known yet." : "0|Could not open the file picker.";
    pthread_mutex_unlock(&g_lock);
}

// The button, its help line and the last import's outcome: under the Cheats tab's list
extern "C" void cheats_import_draw(void) {
    pthread_mutex_lock(&g_lock);
    bool busy = g_cheat_busy, reload = g_cheat_reload;
    std::string msg = g_cheat_msg;
    g_cheat_reload = false;
    pthread_mutex_unlock(&g_lock);
    if (reload) cheatvm_reload();
    opt_group_end();
    ImGui::Dummy(ImVec2(0, 12 * ui::k));
    ui::actions_begin();
    ui::actions_next("Import cheat file", ui::B_SECONDARY);
    if (ui::button("Import cheat file", ui::B_SECONDARY, ui::I_NONE, false, busy)) import_cheat();
    ui::actions_end();
    ImGui::Dummy(ImVec2(0, 12 * ui::k));
    {
        const char *help = tr("Pick a cheat file made for this game version (.txt, the Atmosphere format). It is copied into the "
                              "cheats folder under this game version's build ID, and the list above updates at once. An old "
                              "file is kept as a .bak copy.");
        float w = ImGui::GetContentRegionAvail().x;
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary, help, w, 1.5f);
        ImGui::Dummy(ImVec2(w, h + 18 * ui::k));
    }
    if (busy) ui::notice("Copying the cheat file...");
    else if (msg.size() >= 2) {  // (from the activity, see above)
        char line[500];
        if (msg[0] == '1') snprintf(line, sizeof line, "%s", tr("Cheat file imported. The list is updated, every cheat is off."));
        else if (msg[0] == '3')
            snprintf(line, sizeof line, tr("Cheat file imported. The old file was kept as %s in the cheats folder. The list is "
                                           "updated, every cheat is off."), msg.c_str() + 2);
        else if (msg[0] == '2') snprintf(line, sizeof line, "%s", tr("Import cancelled."));
        else if (msg[0] == '4' && msg.size() > 2) {
            int v = rt_game_version();
            char here[24];
            snprintf(here, sizeof here, "%d.%d.%d", v / 100, v / 10 % 10, v % 10);
            snprintf(line, sizeof line, tr("Not imported: this cheat file is for game version %s and you are playing %s. Its "
                                           "codes would change the wrong places in the game."), msg.c_str() + 2, here);
        } else if (msg[0] == '4')
            snprintf(line, sizeof line, tr("Not imported: this cheat file is named after another build of the game. The one for "
                                           "the version you are playing is named %s.txt."), cheatvm_build_id());
        else snprintf(line, sizeof line, tr("Import failed: %s"), tr(msg.c_str() + 2));
        ui::notice(line, msg[0] == '0' || msg[0] == '4');
    }
}

extern "C" const char *fs_aoc_image(void);  // (runtime/services/fs.c: the DLC image, NULL when not set up)

extern "C" void mods_tab_draw(float scale) {
    opt_begin("##mods", scale);
    opt_page("Mods", "Your installed mods.");
    // what mods are, as a help line under the title (the page's own text is only its subtitle)
    {
        float w = ImGui::GetContentRegionAvail().x;
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary,
                           tr("Mods replace the game's files: each is a folder with a romfs folder inside, laid out as for "
                              "Yuzu, Eden or Ryujinx (made for this game version). Turning one on or off applies when the "
                              "game starts again: Quit -> Return to start, then Play. Only files the game has are "
                              "replaced."), w, 1.5f);
        ImGui::Dummy(ImVec2(w, h + 20 * ui::k));
    }
    static ModInfo mods[MODS_MAX];
    static int n = -1;
    static double at;
    double now = SDL_GetTicks() / 1000.0;
    if (n < 0 || now - at > 1) n = mods_list(mods, MODS_MAX), at = now;  // (once a second: a copy can land meanwhile)
    opt_section("Installed mods");
    if (n > 1) {  // the order's rule, once, under the section's title (the panel opens again with the first row)
        opt_group_end();
        float w = ImGui::GetContentRegionAvail().x;
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary,
                           tr("Where two mods have the same file, the higher one wins. The number is each mod's place in "
                              "the order: change it with the arrows. New mods go to the bottom."), w, 1.5f);
        ImGui::Dummy(ImVec2(w, h + 12 * ui::k));
    }
    if (!n) {   // the empty state: centred in the panel
        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float w = ImGui::GetContentRegionAvail().x, pad = 34 * ui::k;
        const char *a = tr("No mods installed yet."), *b = tr("Import a mod folder below.");
        ImVec2 sa = ui::text_size(ui::F_OPTION, a, w - 2 * pad, 1.35f), sb = ui::text_size(ui::F_HELP, b, w - 2 * pad, 1.5f);
        float y = p.y + pad;
        ui::text(dl, ui::F_OPTION, ImVec2(p.x + (w - sa.x) * 0.5f, y), ui::col::empty_text, a, w - 2 * pad, 1.35f);
        y += sa.y + 6 * ui::k;
        ui::text(dl, ui::F_HELP, ImVec2(p.x + (w - sb.x) * 0.5f, y), ui::col::text_secondary, b, w - 2 * pad, 1.5f);
        ImGui::Dummy(ImVec2(w, 2 * pad + sa.y + 6 * ui::k + sb.y));
    }
    for (int i = 0; i < n; i++) {
        static char notes[MODS_MAX][1600];
        static char note_of[MODS_MAX][96];
        if (strcmp(note_of[i], mods[i].name)) {  // (read once per mod)
            mods_note(mods[i].name, notes[i], sizeof notes[i]);
            snprintf(note_of[i], sizeof note_of[i], "%s", mods[i].name);
        }
        bool on = mods[i].on;
        int dir = 0;  // its place in the order (the top wins where two mods have the same file): the row's arrows
        if (opt_toggle_ordered(mods[i].name, &on, notes[i], i + 1, n, &dir)) {
            mods_set(mods[i].name, on);
            mods[i].on = on;
            settings_save();
        }
        if (dir && mods_move(mods[i].name, dir)) {
            settings_save();
            n = -1;  // (listed again next frame, in the new order)
            break;
        }
        if (mods[i].modules && mods[i].on) {  // (its exefs/subsdkN: off until turned on here - runtime/mods.h, #602)
            char label[160];
            snprintf(label, sizeof label, "%s: %s", mods[i].name, tr("its own code (exefs modules)"));
            bool code = mods[i].code;
            if (opt_toggle(label, &code, false,
                           "This mod brings code of its own (exefs subsdk modules) made for the Switch's game code. Most "
                           "of those, like performance mods (BOTW Optimizer), don't work with the recompiled game and stop "
                           "it after Play. Turn it on only for a mod made to work here. While it is off, the mod's exefs "
                           "patches are left out too. Applies when the game starts again (the game code may be built again).")) {
                mods_set_code(mods[i].name, code);
                mods[i].code = code;
                settings_save();
            }
        }
    }
    opt_group_end();
    for (int i = 0; i < n; i++) {  // files made for the Wii U, left out at the game's start (runtime/mods.h)
        int wu = mods[i].on ? mods_wiiu_files(mods[i].name) : 0;
        if (!wu) continue;
        char line[600];
        snprintf(line, sizeof line,
                 tr("%s: %d of its files are made for the Wii U (Cemu) and were left out - they close the game with the "
                    "Switch's files. Look for the mod's Switch version."), mods[i].name, wu);
        ImGui::Dummy(ImVec2(0, 18 * ui::k));
        ui::notice(line, true);
    }
    {   // A mod made for the DLC (its folder for the DLC's title, as Relics of the Past ships) with no DLC set up: the
        // game closes at the title screen (#65 - reproduced on 1.6.0, fine with the DLC)
        bool dlc_mod = false;
        for (int i = 0; i < n; i++) dlc_mod |= mods[i].on && strcasestr(mods[i].name, "01007EF00011F001") != NULL;
        if (dlc_mod && !fs_aoc_image()) {
            ImGui::Dummy(ImVec2(0, 18 * ui::k));
            ui::notice("A mod for the DLC is on, but the DLC isn't set up (Settings > Files > DLC). Mods made "
                       "with it, like Relics of the Past, close the game at the title screen without it.");
        }
    }
    {   // BCML mods (.bnp): their merge at the last start failed (they were left out), or what they change that isn't merged
        const char *err = mods_bnp_error();
        if (err[0]) {
            char line[700];
            snprintf(line, sizeof line, tr("BCML mods (.bnp) could not be merged with your game files, so they were left "
                                           "out: %s"), tr(err));
            ImGui::Dummy(ImVec2(0, 18 * ui::k));
            ui::notice(line, true);
        }
        static char missing[MODS_MAX][300];
        static char missing_of[MODS_MAX][96];
        for (int i = 0; i < n; i++) {
            if (!mods[i].bnp || !mods[i].on) continue;
            if (strcmp(missing_of[i], mods[i].name)) {  // (read once per mod)
                char base[1200];
                missing[i][0] = 0;
                if (mods_base(mods[i].name, base, sizeof base)) bnp_unsupported(base, missing[i], sizeof missing[i]);
                snprintf(missing_of[i], sizeof missing_of[i], "%s", mods[i].name);
            }
            if (!missing[i][0]) continue;
            char line[700];
            snprintf(line, sizeof line, tr("%s: this BCML mod also changes things this app doesn't merge yet (%s), so "
                                           "parts of it may be missing."), mods[i].name, missing[i]);
            ImGui::Dummy(ImVec2(0, 18 * ui::k));
            ui::notice(line, true);
        }
    }
    pthread_mutex_lock(&g_lock);
    bool busy = g_busy;
    std::string msg = g_msg;
    pthread_mutex_unlock(&g_lock);
    ui::actions_begin();
    ui::actions_next("Import a mod folder", ui::B_PRIMARY);
    if (ui::button("Import a mod folder", ui::B_PRIMARY, ui::I_NONE, false, busy)) import_mod(false);
    ui::actions_next("Import a .bnp file (BCML)", ui::B_SECONDARY);
    if (ui::button("Import a .bnp file (BCML)", ui::B_SECONDARY, ui::I_NONE, false, busy)) import_mod(true);
    ui::actions_end();
    // its explanation, a short help line under the button
    ImGui::Dummy(ImVec2(0, 12 * ui::k));
    {
        const char *help = tr("Pick the mod's folder (the one with romfs inside, already extracted from its "
                              "ZIP / RAR): it is copied into the app, for the game version running now.");
        float w = ImGui::GetContentRegionAvail().x;
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary, help, w, 1.5f);
        ImGui::Dummy(ImVec2(w, h + 8 * ui::k));
        help = tr("BCML mods (.bnp files, made for the Switch): pick the .bnp file. Its changes are merged with your game "
                  "files when the game starts; the first start after importing takes a few seconds more.");
        h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary, help, w, 1.5f);
        ImGui::Dummy(ImVec2(w, h + 18 * ui::k));
    }
    if (busy) ui::notice("Copying the mod...");
    else if (msg.size() > 1) {  // (from the activity: "1|<name>" imported, "0|<reason>" failed, "2|" cancelled)
        char line[400];
        if (msg[0] == '1') snprintf(line, sizeof line, tr("Imported %s. It is on, from the next start of the game."), msg.c_str() + 2);
        else if (msg[0] == '2') snprintf(line, sizeof line, "%s", tr("Import cancelled."));
        else snprintf(line, sizeof line, tr("Import failed: %s"), tr(msg.c_str() + 2));
        ui::notice(line, msg[0] == '0');
    }
    opt_end();
}
#endif
