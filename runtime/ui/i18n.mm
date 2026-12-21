// See i18n.h.
#include "i18n.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <utility>

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <jni.h>
#endif

#include "imgui.h"
#include "imgui_internal.h"  // (ImTextCharFromUtf8)
#ifdef __ANDROID__
#include <vector>
// (ImGui's own TrueType reader, a private copy: a phone font it can't read leaves the whole atlas empty - HyperOS's
// NotoSansCJK did, and the start screen crashed uploading it)
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"
#endif

extern "C" {
#include "../settings.h"
}

#ifdef __ANDROID__
typedef const char *const Pair[2];
static const char *const kAr[][2] = {
#include "i18n_ar.inc"
};
static const char *const kPt[][2] = {
#include "i18n_pt.inc"
};
static const char *const kEs[][2] = {
#include "i18n_es.inc"
};
static const char *const kFr[][2] = {
#include "i18n_fr.inc"
};
static const char *const kDe[][2] = {
#include "i18n_de.inc"
};
static const char *const kIt[][2] = {
#include "i18n_it.inc"
};
static const char *const kNl[][2] = {
#include "i18n_nl.inc"
};
static const char *const kRu[][2] = {
#include "i18n_ru.inc"
};
static const char *const kJa[][2] = {
#include "i18n_ja.inc"
};
static const char *const kKo[][2] = {
#include "i18n_ko.inc"
};
static const char *const kZhHans[][2] = {
#include "i18n_zh_hans.inc"
};
static const char *const kZhHant[][2] = {
#include "i18n_zh_hant.inc"
};

// The menu language's table (settings_menu_language), NULL for English
struct Table { const char *code; Pair *rows; size_t n; };
#define TABLE(code, t) {code, t, sizeof t / sizeof *t}
static const Table kTables[] = {TABLE("ar", kAr), TABLE("pt", kPt), TABLE("es", kEs), TABLE("fr", kFr), TABLE("de", kDe), TABLE("it", kIt),
                                TABLE("nl", kNl), TABLE("ru", kRu), TABLE("ja", kJa), TABLE("ko", kKo),
                                TABLE("zh-Hans", kZhHans), TABLE("zh-Hant", kZhHant)};
static const Table *menu_table(void) {
    static const Table *t = [] {
        const char *code = settings_menu_language();
        for (const Table &k : kTables)
            if (!strcmp(k.code, code)) return &k;
        return (const Table *)NULL;
    }();
    return t;
}
#endif

#ifdef __ANDROID__
// Android ICU performs contextual Arabic letter shaping and the Unicode bidirectional algorithm.
// Keep the result cached: tr() is called repeatedly while menus are drawn.
static std::string arabic_shape_bidi(const char *text) {
    if (!text || !*text) return text ? text : "";
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env) return text;
    jclass shaping = env->FindClass("android/icu/text/ArabicShaping");
    if (!shaping || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return text;
    }
    jclass bidi = env->FindClass("android/icu/text/Bidi");
    if (!bidi || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(shaping);
        return text;
    }
    jmethodID ctor = env->GetMethodID(shaping, "<init>", "(I)V");
    jmethodID shape = env->GetMethodID(shaping, "shape", "(Ljava/lang/String;)Ljava/lang/String;");
    jmethodID bctor = env->GetMethodID(bidi, "<init>", "()V");
    jmethodID set_para = env->GetMethodID(bidi, "setPara", "(Ljava/lang/String;B[B)V");
    jmethodID reorder = env->GetMethodID(bidi, "writeReordered", "(I)Ljava/lang/String;");
    if (!ctor || !shape || !bctor || !set_para || !reorder || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
        return text;
    }
    jstring input = env->NewStringUTF(text);
    if (!input || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
        return text;
    }
    jobject shaper = env->NewObject(shaping, ctor, (jint)8); // ArabicShaping.LETTERS_SHAPE
    if (!shaper || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(input); env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
        return text;
    }
    jstring shaped = (jstring)env->CallObjectMethod(shaper, shape, input);
    if (!shaped || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(input); env->DeleteLocalRef(shaper);
        env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
        return text;
    }
    jobject bi = env->NewObject(bidi, bctor);
    if (!bi || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(input); env->DeleteLocalRef(shaper); env->DeleteLocalRef(shaped);
        env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
        return text;
    }
    env->CallVoidMethod(bi, set_para, shaped, (jbyte)1, NULL); // base level: RTL
    jstring visual = shaped && bi && !env->ExceptionCheck()
        ? (jstring)env->CallObjectMethod(bi, reorder, (jint)2) // Bidi.DO_MIRRORING
        : NULL;
    std::string result = text;
    if (visual && !env->ExceptionCheck()) {
        const char *utf = env->GetStringUTFChars(visual, NULL);
        if (utf) { result.assign(utf); env->ReleaseStringUTFChars(visual, utf); }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    for (jobject o : {(jobject)input, (jobject)shaper, (jobject)shaped, bi, (jobject)visual})
        if (o) env->DeleteLocalRef(o);
    env->DeleteLocalRef(shaping); env->DeleteLocalRef(bidi);
    return result;
}
#endif

const char *tr(const char *en) {
#ifdef __ANDROID__
    const Table *t = en && *en ? menu_table() : NULL;
    if (!t) return en;
    static std::unordered_map<std::string, std::string> map;
    static pthread_mutex_t map_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&map_lock);
    auto it = map.find(en);
    if (it == map.end()) {
        for (size_t i = 0; i < t->n; i++) {
            if (strcmp(t->rows[i][0], en)) continue;
            std::string value = t->rows[i][1];
            if (!strcmp(t->code, "ar")) value = arabic_shape_bidi(value.c_str());
            it = map.emplace(en, std::move(value)).first;
            break;
        }
    }
    const char *result = it == map.end() ? en : it->second.c_str();
    pthread_mutex_unlock(&map_lock);
    return result;
#else
    return en;
#endif
}

bool i18n_is_rtl(void) {
#ifdef __ANDROID__
    const Table *t = menu_table();
    return t && !strcmp(t->code, "ar");
#else
    return false;
#endif
}

std::string ui_upper(const char *s) {
    std::string t = s ? s : "";
    for (size_t i = 0; i < t.size(); i++) {
        unsigned char c = (unsigned char)t[i];
        if (c < 0x80) t[i] = (char)toupper(c);
#ifdef __ANDROID__  // (the desktop's menus are English: bytes as before)
        else if (c == 0xC3 && i + 1 < t.size()) {  // U+00E0..U+00FE: the lowercase accented letters (but ÷, U+00F7)
            unsigned char d = (unsigned char)t[i + 1];
            if (d >= 0xA0 && d <= 0xBE && d != 0xB7) t[i + 1] = (char)(d - 0x20);
            i++;
        } else if ((c == 0xD0 || c == 0xD1) && i + 1 < t.size()) {  // Cyrillic: а..п (D0 B0-BF), р..я (D1 80-8F), ё
            unsigned char d = (unsigned char)t[i + 1];
            if (c == 0xD0 && d >= 0xB0 && d <= 0xBF) t[i + 1] = (char)(d - 0x20);
            else if (c == 0xD1 && d >= 0x80 && d <= 0x8F) t[i] = (char)0xD0, t[i + 1] = (char)(d + 0x20);
            else if (c == 0xD1 && d == 0x91) t[i] = (char)0xD0, t[i + 1] = (char)0x81;
            i++;
        } else if (c >= 0xC0) {  // (other letters as they are: skip the rest of the sequence)
            while (i + 1 < t.size() && ((unsigned char)t[i + 1] & 0xC0) == 0x80) i++;
        }
#endif
    }
    return t;
}

#ifdef __ANDROID__
// Letters drawn beyond the menu table's: a cheat file's names (#791: 耐久, 御, 矢 showed as "??"), added as the menu
// sees them (i18n_want_glyphs), and their script's phone font merged even where the menu language has none. Each set is
// kept: an atlas still to be built reads it (old ones are a few KB, left as they are)
static pthread_mutex_t g_gl_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_gl_extra;               // the letters seen, UTF-8
static std::vector<bool> g_gl_have(0x10000);  // in the set: the table's letters and g_gl_extra's
static bool g_gl_cjk, g_gl_cyr;              // g_gl_extra has Chinese / Japanese / Korean, Cyrillic
static int g_gl_gen;                         // g_gl_extra's changes (the set built for g_gl_built)
static int g_gl_built = -1;
static ImVector<ImWchar> *g_gl_ranges;

static bool cp_cjk(unsigned c) {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF);
}
static bool cp_cyr(unsigned c) { return c >= 0x400 && c <= 0x52F; }
static bool cp_ar(unsigned c) { return (c >= 0x0600 && c <= 0x06FF) || (c >= 0x0750 && c <= 0x077F) || (c >= 0x08A0 && c <= 0x08FF) || (c >= 0xFB50 && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF); }
// (the shipped Baloo 2 and Karla have these: ui_theme.mm's ranges)
static bool cp_shipped(unsigned c) { return c < 0x180 || (c >= 0x2010 && c <= 0x203A) || (c >= 0x2190 && c <= 0x2193) || c == 0x2713; }

static const char *utf8_next(const char *s, unsigned *out) {
    int n = ImTextCharFromUtf8(out, s, NULL);
    return s + (n > 0 ? n : 1);
}

// The set for the menu language's table and the letters seen; with g_gl_lock
static const ImWchar *ranges_now(const Table *t) {
    if (g_gl_built == g_gl_gen && g_gl_ranges) return g_gl_ranges->Data;
    ImFontGlyphRangesBuilder b;
    if (t)
        for (size_t i = 0; i < t->n; i++) b.AddText(t->rows[i][1]);
    if (t && !strcmp(t->code, "ar")) {
        // ArabicShaping maps base letters into these contextual presentation forms. Add their glyph range once,
        // instead of running ICU over every translation while the font atlas is being built.
        for (unsigned c = 0xFB50; c <= 0xFEFF; c++) b.AddChar((ImWchar)c);
    }
    b.AddText("0123456789 %.,:;!?()[]/-+x");
    b.AddText(g_gl_extra.c_str());
    g_gl_ranges = new ImVector<ImWchar>();
    b.BuildRanges(g_gl_ranges);
    for (int i = 0; i + 1 < g_gl_ranges->Size && (*g_gl_ranges)[i]; i += 2)
        for (unsigned c = (*g_gl_ranges)[i]; c <= (*g_gl_ranges)[i + 1] && c < 0x10000; c++) g_gl_have[c] = true;
    g_gl_built = g_gl_gen;
    return g_gl_ranges->Data;
}
#endif

bool i18n_want_glyphs(const char *text) {
#ifdef __ANDROID__
    if (!text) return false;
    // (a letter a phone font is merged for: any where the menu language has one, else Chinese, Japanese, Korean and
    // Cyrillic - another script's would build the atlas again for nothing)
    const Table *t = menu_table();
    bool sys = t && (!strcmp(t->code, "ru") || !strcmp(t->code, "ja") || !strcmp(t->code, "ko") || !strcmp(t->code, "ar") || !strncmp(t->code, "zh", 2));
    bool added = false;
    pthread_mutex_lock(&g_gl_lock);
    for (const char *s = text; *s;) {
        unsigned c;
        const char *e = utf8_next(s, &c);
        if (c && c < 0x10000 && !cp_shipped(c) && (sys || cp_cjk(c) || cp_cyr(c) || cp_ar(c)) && !g_gl_have[c]) {
            g_gl_extra.append(s, (size_t)(e - s));
            g_gl_have[c] = true;
            g_gl_cjk |= cp_cjk(c), g_gl_cyr |= cp_cyr(c);
            added = true;
        }
        s = e;
    }
    if (added) g_gl_gen++;
    pthread_mutex_unlock(&g_gl_lock);
    return added;
#else
    (void)text;
    return false;
#endif
}

#ifdef __ANDROID__
enum { SCRIPT_CJK, SCRIPT_CYR };
// The phone font for a script (checked once with ImGui's reader: variable CFF2 fonts it can't read): its path and its
// face in a collection; false: none
static bool script_font(int script, const char *code, const char **path, int *fno) {
    static int chosen[2] = {-2, -2};
    static const char *chosen_path[2];
    if (chosen[script] == -2) {
        chosen[script] = -1;
        bool cjk = script == SCRIPT_CJK;
        // Candidates, the language's own first: Xiaomi's MiSans (HyperOS), then Google's NotoSansCJK collection
        // (Japanese, Korean, Simplified, Traditional Chinese faces in that order: Android's fonts.xml). A menu in
        // another language (a cheat file's names): the Simplified Chinese face
        int face = !strcmp(code, "ja") ? 0 : !strcmp(code, "ko") ? 1 : !strcmp(code, "zh-Hant") ? 3 : 2;
        static const char *const own[] = {"/system/fonts/MiSansJapaneseVF.ttf", "/system/fonts/MiSansKoreanVF.ttf",
                                          "/system/fonts/MiSansVF.ttf", "/system/fonts/MiSansTCVF.ttf"};
        const char *cjk_fonts[] = {own[face], "/system/fonts/NotoSansCJK-Regular.ttc",
                                   "/system/fonts/NotoSansCJK-Medium.ttc", "/system/fonts/NotoSerifCJK-Regular.ttc",
                                   "/system/fonts/DroidSansFallbackFull.ttf", "/system/fonts/DroidSansFallback.ttf"};
        static const char *const cyr_fonts[] = {"/system/fonts/RobotoStatic-Medium.ttf", "/system/fonts/Roboto-Medium.ttf",
                                                "/system/fonts/RobotoStatic-Regular.ttf", "/system/fonts/Roboto-Regular.ttf",
                                                "/system/fonts/NotoSans-Regular.ttf"};
        const char *const *list = cjk ? cjk_fonts : cyr_fonts;
        size_t n = cjk ? sizeof cjk_fonts / sizeof *cjk_fonts : sizeof cyr_fonts / sizeof *cyr_fonts;
        // a letter of the script the font must have (あ, 한, 中, Я)
        int probe = !cjk ? 0x042F : !strcmp(code, "ja") ? 0x3042 : !strcmp(code, "ko") ? 0xD55C : 0x4E2D;
        for (size_t i = 0; i < n && chosen[script] < 0; i++) {
            FILE *f = fopen(list[i], "rb");  // (a missing file is an assertion in ImGui)
            if (!f) continue;
            std::vector<unsigned char> data;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size > 0) data.resize((size_t)size);
            bool read = size > 0 && fread(data.data(), 1, data.size(), f) == data.size();
            fclose(f);
            int fn = strstr(list[i], ".ttc") ? face : 0, off = read ? stbtt_GetFontOffsetForIndex(data.data(), fn) : -1;
            stbtt_fontinfo info;
            if (off >= 0 && stbtt_InitFont(&info, data.data(), off) && stbtt_FindGlyphIndex(&info, probe) != 0) {
                chosen[script] = fn;
                chosen_path[script] = list[i];
            } else {
                fprintf(stderr, "[ui] menus in %s: %s can't be used\n", code, list[i]);
            }
        }
        if (chosen[script] >= 0) fprintf(stderr, "[ui] menus in %s: glyphs from %s\n", code, chosen_path[script]);
        else fprintf(stderr, "[ui] menus in %s: no system font with its letters\n", code);
    }
    *path = chosen_path[script];
    *fno = chosen[script];
    return chosen[script] >= 0;
}
#endif

#ifdef __ANDROID__
static bool arabic_font(const char **path) {
    static int chosen = -1;
    static const char *chosen_path = NULL;
    if (chosen == -1) {
        static const char *const candidates[] = {
            "/system/fonts/NotoNaskhArabicUI-Regular.ttf",
            "/system/fonts/NotoNaskhArabic-Regular.ttf",
            "/system/fonts/NotoSansArabic-Regular.ttf",
            "/system/fonts/DroidSansFallback.ttf"
        };
        for (const char *candidate : candidates) {
            FILE *f = fopen(candidate, "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            std::vector<unsigned char> data(size > 0 ? (size_t)size : 0);
            bool read = size > 0 && fread(data.data(), 1, data.size(), f) == data.size();
            fclose(f);
            stbtt_fontinfo info;
            int off = read ? stbtt_GetFontOffsetForIndex(data.data(), 0) : -1;
            // The renderer receives ArabicShaping presentation forms, not only base Arabic letters.
            // Verify both before selecting a font; otherwise shaped text silently becomes tofu.
            if (off >= 0 && stbtt_InitFont(&info, data.data(), off) &&
                stbtt_FindGlyphIndex(&info, 0x0627) != 0 && stbtt_FindGlyphIndex(&info, 0xFE8D) != 0) {
                chosen = 1;
                chosen_path = candidate;
                break;
            }
        }
        if (!chosen) fprintf(stderr, "[ui] Arabic menus: no readable system Arabic font found\n");
        else fprintf(stderr, "[ui] Arabic menus: glyphs from %s\n", chosen_path);
    }
    *path = chosen_path;
    return chosen == 1;
}
#endif

void i18n_merge_fonts(ImFontAtlas *atlas, float size_px) {
#ifdef __ANDROID__
    // The shipped Baloo 2 has Latin only: Russian, Japanese, Korean and Chinese come from the phone's own fonts, merged
    // into the font just added, with the glyphs the menu language's table and the letters seen use (a few hundred, not
    // whole scripts: the atlas stays small)
    const Table *t = menu_table();
    const char *code = t ? t->code : "en";
    bool lang_cjk = !strcmp(code, "ja") || !strcmp(code, "ko") || !strncmp(code, "zh", 2), lang_ru = !strcmp(code, "ru"), lang_ar = !strcmp(code, "ar");
    pthread_mutex_lock(&g_gl_lock);
    bool cjk = lang_cjk || g_gl_cjk, cyr = lang_ru || g_gl_cyr;
    const ImWchar *ranges = cjk || cyr || lang_ar ? ranges_now(t) : NULL;
    pthread_mutex_unlock(&g_gl_lock);
    if (lang_ar) {
        const char *path = NULL;
        if (arabic_font(&path)) {
            ImFontConfig cfg;
            cfg.MergeMode = true;
            cfg.OversampleH = 1;
            cfg.OversampleV = 1;
            cfg.PixelSnapH = true;
            atlas->AddFontFromFileTTF(path, size_px * 0.68f, &cfg, ranges);
        }
    }
    for (int script : {SCRIPT_CJK, SCRIPT_CYR}) {  // (a letter in both: the first font's)
        const char *path;
        int fno;
        if (!(script == SCRIPT_CJK ? cjk : cyr) || !script_font(script, code, &path, &fno)) continue;
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.FontNo = fno;
        cfg.OversampleH = 1;  // (big CJK glyph sets: half the atlas of the default 2)
        cfg.PixelSnapH = true;
        // (Baloo 2 runs small for its size: the system fonts at ~60% of it match its letters' height)
        atlas->AddFontFromFileTTF(path, size_px * 0.6f, &cfg, ranges);
    }
#else
    (void)atlas, (void)size_px;
#endif
}
