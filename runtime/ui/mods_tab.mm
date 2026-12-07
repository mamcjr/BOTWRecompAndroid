// The menu's Mods page (Android; LASRecompAndroid's): the game mods in mods/ (runtime/mods.c), each on or off, its own
// note (its .txt: the authors, the credits) as the description, and Import a mod folder
// (BOTWRecompAndroidActivity.importMod: the Android folder picker; the folder is copied into this game version's
// mods/). On or off applies when the game starts again.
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

static void import_mod(void) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = env->GetObjectClass(act);
    // (Game Files > Game files: Use them in place - the mod read where it is too, mods/<name>.link: runtime/mods.c)
    jmethodID m = env->GetStaticMethodID(c, g_settings.files_in_place ? "importModInPlace" : "importMod", "(Ljava/lang/String;)V");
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
    g_msg = called ? "" : "0|Could not open the folder picker.";
    pthread_mutex_unlock(&g_lock);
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
        if (opt_toggle(mods[i].name, &on, true, notes[i])) {
            mods_set(mods[i].name, on);
            mods[i].on = on;
            settings_save();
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
    pthread_mutex_lock(&g_lock);
    bool busy = g_busy;
    std::string msg = g_msg;
    pthread_mutex_unlock(&g_lock);
    ui::actions_begin();
    ui::actions_next("Import a mod folder", ui::B_PRIMARY);
    if (ui::button("Import a mod folder", ui::B_PRIMARY, ui::I_NONE, false, busy)) import_mod();
    ui::actions_end();
    // its explanation, a short help line under the button
    ImGui::Dummy(ImVec2(0, 12 * ui::k));
    {
        const char *help = tr("Pick the mod's folder (the one with romfs inside, already extracted from its "
                              "ZIP / RAR): it is copied into the app, for the game version running now.");
        float w = ImGui::GetContentRegionAvail().x;
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, ImGui::GetCursorScreenPos(), ui::col::text_secondary, help, w, 1.5f);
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
