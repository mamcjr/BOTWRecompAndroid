// See mods.h. Android only (this fork's scope): elsewhere there are none.
#include "mods.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>

bool mods_module_file(const char *f) {
    return !strncmp(f, "subsdk", 6) && f[6] >= '1' && f[6] <= '9' && !f[7];
}

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] << 8 | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// Decode up to cap bytes of raw (Yaz0 undone when prefixed with "Yaz0").
static inline size_t yaz0_head_mem(const uint8_t *raw, size_t n, uint8_t *out, size_t cap) {
    if (n < 16 || memcmp(raw, "Yaz0", 4)) {
        if (n > cap) n = cap;
        memcpy(out, raw, n);
        return n;
    }
    size_t o = 0, i = 16;
    while (o < cap && i < n) {
        uint8_t flags = raw[i++];
        for (int b = 7; b >= 0 && o < cap && i < n; b--) {
            if (flags >> b & 1) { out[o++] = raw[i++]; continue; }
            if (i + 1 >= n) return o;
            uint32_t dist = ((raw[i] & 0xF) << 8 | raw[i + 1]) + 1, len = raw[i] >> 4;
            i += 2;
            if (!len) {
                if (i >= n) return o;
                len = raw[i++] + 0x12;
            } else len += 2;
            if (dist > o) return o;  // (not a valid stream)
            for (uint32_t k = 0; k < len && o < cap; k++, o++) out[o] = out[o - dist];
        }
    }
    return o;
}

// The file's first bytes (up to cap), Yaz0 undone: only the stream's start is decoded (a header is all that's needed)
static inline size_t file_head(const char *host, uint8_t *out, size_t cap) {
    uint8_t raw[1024];
    FILE *f = fopen(host, "rb");
    if (!f) return 0;
    size_t n = fread(raw, 1, sizeof raw, f);
    fclose(f);
    return yaz0_head_mem(raw, n, out, cap);
}

// Switch BOTW's sead::SarcArchive handles big-endian SARC headers natively, so cross-platform parameter mods
// (e.g. Infinite Durability's Weapon_*.sbactorpack, #793) work fine on Switch if every entry inside the BE SARC
// is endian-neutral (AAMP parameter files, XML, or empty). Real Wii U packs holding BYML/FRES/Gfx2/Havok stay rejected.
static bool be_sarc_all_portable(const uint8_t *h, size_t n) {
    if (n < 32) return false;
    uint16_t hdr_sz = be16(h + 4);
    uint32_t data_off = be32(h + 12);
    if (hdr_sz < 20 || (size_t)hdr_sz + 12 > n || memcmp(h + hdr_sz, "SFAT", 4)) return false;
    uint16_t count = be16(h + hdr_sz + 6);
    if (!count || (size_t)hdr_sz + 12 + (size_t)count * 16 > n) return false;
    const uint8_t *nodes = h + hdr_sz + 12;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t start = be32(nodes + (size_t)i * 16 + 8);
        uint32_t end = be32(nodes + (size_t)i * 16 + 12);
        if (end < start) return false;
        if (end == start) continue;
        size_t off = (size_t)data_off + start;
        size_t len = end - start;
        if (off > n || len > n - off) return false;
        if (len >= 4 && !memcmp(h + off, "AAMP", 4)) continue;
        if (len >= 5 && !memcmp(h + off, "<?xml", 5)) continue;
        return false;
    }
    return true;
}

bool mods_wiiu_file(const char *rel, const uint8_t *h, size_t n) {
    size_t l = strlen(rel);
    if (l > 12 && (!strcasecmp(rel + l - 12, ".Tex1.sbfres") || !strcasecmp(rel + l - 12, ".Tex2.sbfres"))) return true;
    if (n >= 8 && !memcmp(h, "SARC", 4)) {
        if (h[6] == 0xFE && h[7] == 0xFF) return !be_sarc_all_portable(h, n);  // (BOM: the Switch's FF FE)
        return false;
    }
    if (n >= 10 && !memcmp(h, "FRES", 4)) return memcmp(h + 4, "    ", 4) && h[8] == 0xFE && h[9] == 0xFF;
    if (n >= 4 && h[0] == 'B' && h[1] == 'Y' && h[2] == 0 && h[3] >= 1 && h[3] <= 4) return true;  // (BYML: the Switch's "YB")
    if (n >= 10 && (!memcmp(h, "MsgStdBn", 8) || !memcmp(h, "MsgPrjBn", 8))) return h[8] == 0xFE && h[9] == 0xFF;
    if (n >= 6 && h[0] == 'F' && (!memcmp(h, "FSTM", 4) || !memcmp(h, "FWAV", 4) || !memcmp(h, "FSTP", 4)))
        return h[4] == 0xFE && h[5] == 0xFF;
    if (n >= 4 && !memcmp(h, "Gfx2", 4)) return true;  // (a Wii U texture)
    if (n >= 8 && !memcmp(h, "RSTB", 4)) return le32(h + 4) > 0x100000 && be32(h + 4) <= 0x100000;  // (its table's count)
    return false;
}

#ifdef __ANDROID__
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

#include "hle.h"
#include "settings.h"

// mods_off, mods_code: folder names separated by '|'
static bool in_list(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *s = list; *s;) {
        const char *e = strchr(s, '|');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == n && !strncmp(s, name, n)) return true;
        if (!e) break;
        s = e + 1;
    }
    return false;
}

static void list_set(char *dst, size_t cap, const char *name, bool in) {
    char list[512] = "";
    for (const char *s = dst; *s;) {  // the others as they were
        const char *e = strchr(s, '|');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l && !(l == strlen(name) && !strncmp(s, name, l))) {
            size_t k = strlen(list);
            if (k + l + 2 < sizeof list) snprintf(list + k, sizeof list - k, "%s%.*s", k ? "|" : "", (int)l, s);
        }
        if (!e) break;
        s = e + 1;
    }
    size_t k = strlen(list);
    if (in && k + strlen(name) + 2 < sizeof list) snprintf(list + k, sizeof list - k, "%s%s", k ? "|" : "", name);
    snprintf(dst, cap, "%s", list);
}

// The mod's exefs/ has an extra module (subsdk1-9)
static bool has_modules(const char *base) {
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/exefs", base);
    DIR *d = opendir(dir);
    if (!d) return false;
    bool any = false;
    struct dirent *e;
    while (!any && (e = readdir(d))) any = mods_module_file(e->d_name);
    closedir(d);
    return any;
}

// The player's order (mods_order: names separated by '|', first = on top = wins): a mod's place in it, or a big number
// for a mod that isn't there (a new one: it goes below the ordered ones, by name - so it never overrides a mod the
// player already placed)
static int order_pos(const char *name) {
    size_t n = strlen(name);
    int i = 0;
    for (const char *s = g_settings.mods_order; *s; i++) {
        const char *e = strchr(s, '|');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == n && !strncmp(s, name, n)) return i;
        if (!e) break;
        s = e + 1;
    }
    return 1 << 20;
}

static int by_order(const void *a, const void *b) {
    const ModInfo *x = a, *y = b;
    int px = order_pos(x->name), py = order_pos(y->name);
    return px != py ? (px < py ? -1 : 1) : strcmp(x->name, y->name);
}

// A mod's folder: mods/<name>, or the folder mods/<name>.link names (a mod used in place - Mods > Import a mod folder
// with Game Files > Game files: Use them in place; BOTWRecompAndroidActivity.importMod). false: neither is there.
// (a mod is a folder with romfs/ or exefs/ - code mods, runtime/codemods.c - or both)
static bool has_dir(const char *base, const char *sub) {
    struct stat sb;
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", base, sub);
    return !stat(p, &sb) && S_ISDIR(sb.st_mode);
}

bool mods_base(const char *name, char *out, size_t cap) {
    snprintf(out, cap, "mods/%s", name);
    char p[1200];
    if (has_dir(out, "romfs") || has_dir(out, "exefs") || has_dir(out, "bnp")) return true;
    snprintf(p, sizeof p, "mods/%s.link", name);
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    return n && (has_dir(out, "romfs") || has_dir(out, "exefs"));
}

int mods_list(ModInfo *out, int max) {
    DIR *d = opendir("mods");
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        char name[sizeof out->name], base[1024];
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l >= sizeof name) continue;
        snprintf(name, sizeof name, "%s", e->d_name);
        if (l > 5 && !strcmp(name + l - 5, ".link")) name[l - 5] = 0;  // (in place)
        if (!mods_base(name, base, sizeof base)) continue;
        bool dup = false;  // (a folder and a .link of one name: once)
        for (int k = 0; k < n && !dup; k++) dup = !strcmp(out[k].name, name);
        if (dup) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", name);
        out[n].on = !in_list(g_settings.mods_off, name);  // (by the mod's name: a .link's file name stayed on for good - #167, #190)
        out[n].modules = has_modules(base);
        out[n].code = out[n].modules && in_list(g_settings.mods_code, name);
        out[n].bnp = bnp_is_mod(base);
        n++;
    }
    closedir(d);
    qsort(out, n, sizeof *out, by_order);
    return n;
}

bool mods_move(const char *name, int delta) {
    ModInfo m[MODS_MAX];
    int n = mods_list(m, MODS_MAX), at = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(m[i].name, name)) at = i;
    int to = at + delta;
    if (at < 0 || to < 0 || to >= n) return false;
    ModInfo t = m[at];
    m[at] = m[to];
    m[to] = t;
    char list[sizeof g_settings.mods_order] = "";  // (every mod's place is written down: the list is the whole order)
    for (int i = 0; i < n; i++) {
        size_t k = strlen(list);
        if (k + strlen(m[i].name) + 2 >= sizeof list) break;  // (the ones that don't fit stay below, by name)
        snprintf(list + k, sizeof list - k, "%s%s", k ? "|" : "", m[i].name);
    }
    snprintf(g_settings.mods_order, sizeof g_settings.mods_order, "%s", list);
    return true;
}

void mods_set(const char *name, bool on) { list_set(g_settings.mods_off, sizeof g_settings.mods_off, name, !on); }

void mods_set_code(const char *name, bool on) { list_set(g_settings.mods_code, sizeof g_settings.mods_code, name, on); }

// ---- the files of the mods that are on: (path in the RomFS, host path), sorted by path; the top mod wins
typedef struct { char *rel, *host; int rank; } ModFile;  // (rank: the mod's place in the player's order)
// two lists: the game's image and the DLC's (folders named for the DLC's title, 01007EF00011F001); `cur` picks the one
// the lookups below use (mods_select_dlc)
static struct { ModFile *f; int n, cap; } lists[2];
static int cur;
#define files (lists[cur].f)
#define nfiles (lists[cur].n)
#define capfiles (lists[cur].cap)

void mods_select_dlc(bool dlc) { cur = dlc ? 1 : 0; }

// ---- files made for the Wii U (Cemu's mods: most of GameBanana's and Nexus's BOTW mods). The Wii U's game files are
// big-endian and its textures a format of their own (Model/*.Tex1/Tex2.sbfres, the Switch's being *.Tex.sbfres); served
// in place of the Switch's they close the game when it loads them (an outfit: when it is put on), so they're left out.
static int wiiu_count[MODS_MAX];  // (per mod, by its place in the last mods_scan)
static char wiiu_name[MODS_MAX][96];

static bool wiiu_host(const char *rel, const char *host) {
    uint8_t h[64];
    size_t n = file_head(host, h, sizeof h);
    if (n >= 8 && !memcmp(h, "SARC", 4) && h[6] == 0xFE && h[7] == 0xFF) {
        // Inspect full BE SARC (up to 256 KB) to distinguish portable AAMP-only actor packs (#793) from Wii U packs
        enum { MAX_RAW = 131072, MAX_DEC = 262144 };
        FILE *f = fopen(host, "rb");
        if (f) {
            uint8_t *raw = malloc(MAX_RAW);
            uint8_t *dec = raw ? malloc(MAX_DEC) : NULL;
            if (dec) {
                size_t rn = fread(raw, 1, MAX_RAW, f);
                size_t dn = yaz0_head_mem(raw, rn, dec, MAX_DEC);
                bool wiiu = mods_wiiu_file(rel, dec, dn);
                free(dec), free(raw), fclose(f);
                return wiiu;
            }
            free(raw), fclose(f);
        }
    }
    return mods_wiiu_file(rel, h, n);
}

int mods_wiiu_files(const char *name) {
    for (int i = 0; i < MODS_MAX; i++)
        if (wiiu_count[i] && !strcmp(wiiu_name[i], name)) return wiiu_count[i];
    return 0;
}

// ---- BCML mods (.bnp): the merged files (runtime/bnp.h), built before each image's scan
#define BNP_GAME_DIR "mods/.bnp-game"
#define BNP_DLC_DIR "mods/.bnp-dlc"
static bool bnp_failed[2];  // (the game's image, the DLC's)
static char bnp_err[2][300];

static void bnp_line(const char *s) { LOG("%s\n", s); }

void mods_bnp_prepare(bool dlc, BnpRead read, void *ud, const char *game_id) {
    ModInfo m[MODS_MAX];
    static char bases[MODS_MAX][1024];
    const char *dirs[MODS_MAX];
    int n = mods_list(m, MODS_MAX), k = 0;
    for (int i = 0; i < n; i++)
        if (m[i].on && m[i].bnp && mods_base(m[i].name, bases[k], sizeof bases[k])) dirs[k] = bases[k], k++;
    bnp_log = bnp_line;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    char why[300] = "";
    bool ok = bnp_merge(dirs, k, dlc, read, ud, game_id, dlc ? BNP_DLC_DIR : BNP_GAME_DIR, why, sizeof why);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    bnp_failed[dlc] = !ok;
    snprintf(bnp_err[dlc], sizeof bnp_err[dlc], "%s", ok ? "" : why);
    if (k) LOG("[mods] %d BCML mod(s)%s: %s (%.1f s)%s%s\n", k, dlc ? " (the DLC's files)" : "", ok ? "ready" : "NOT merged",
               (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9, ok ? "" : ": ", ok ? "" : why);
}

const char *mods_bnp_error(void) { return bnp_err[0][0] ? bnp_err[0] : bnp_err[1]; }

static void walk(const char *root, const char *rel, int rank) {
    char dirp[1200];
    snprintf(dirp, sizeof dirp, "%s/%s", root, rel);
    DIR *d = opendir(dirp);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char r2[1024], h2[1200];
        snprintf(r2, sizeof r2, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        snprintf(h2, sizeof h2, "%s/%s", root, r2);
        struct stat sb;
        if (stat(h2, &sb)) continue;
        if (S_ISDIR(sb.st_mode)) { walk(root, r2, rank); continue; }
        if (rank >= 0 && rank < MODS_MAX && wiiu_host(r2, h2)) {
            if (wiiu_count[rank]++ < 5) LOG("[mods] %s: made for the Wii U, left out\n", r2);
            continue;
        }
        if (nfiles == capfiles) { capfiles = capfiles ? capfiles * 2 : 64; files = realloc(files, sizeof *files * capfiles); }
        files[nfiles++] = (ModFile){strdup(r2), strdup(h2), rank};
    }
    closedir(d);
}

static int by_rel(const void *a, const void *b) {
    int c = strcmp(((const ModFile *)a)->rel, ((const ModFile *)b)->rel);
    return c ? c : ((const ModFile *)a)->rank - ((const ModFile *)b)->rank;
}

void mods_scan(void) {
    int was = cur;
    for (cur = 0; cur < 2; cur++) {
        for (int i = 0; i < nfiles; i++) free(files[i].rel), free(files[i].host);
        nfiles = 0;
    }
    ModInfo m[MODS_MAX];
    int n = mods_list(m, MODS_MAX);
    memset(wiiu_count, 0, sizeof wiiu_count);
    // the .bnp mods' merged files first (rank -1: before every mod's own copy - their partial packs above all)
    for (cur = 0; cur < 2; cur++) {
        int before = nfiles;
        walk(cur ? BNP_DLC_DIR "/romfs" : BNP_GAME_DIR "/romfs", "", -1);
        if (nfiles > before) LOG("[mods] BCML mods: %d merged files%s\n", nfiles - before, cur ? " (the DLC's)" : "");
    }
    for (int i = 0; i < n; i++) {
        snprintf(wiiu_name[i], sizeof wiiu_name[i], "%s", m[i].name);
        if (!m[i].on) { LOG("[mods] %s: off\n", m[i].name); continue; }
        if (m[i].bnp && bnp_failed[0]) { LOG("[mods] %s: left out (BCML mods not merged: %s)\n", m[i].name, bnp_err[0]); continue; }
        // (a folder named for the DLC's title is a mod of the DLC's own files - Map/MainField's units, its packs -
        // which go into the DLC's image, not over the game's files of the same paths. Relics of the Past ships one
        // beside the game's, issue #65)
        cur = strcasestr(m[i].name, "01007EF00011F001") ? 1 : 0;
        int before = nfiles;
        char base[1024], root[1100];
        if (!mods_base(m[i].name, base, sizeof base)) continue;
        snprintf(root, sizeof root, "%s/romfs", base);
        walk(root, "", i);
        LOG("[mods] %s: %d files%s\n", m[i].name, nfiles - before, cur ? " (the DLC's)" : "");
        if (m[i].bnp && !bnp_failed[1]) {  // (a .bnp's DLC files: dlc/romfs)
            int was_cur = cur, b2;
            cur = 1, b2 = nfiles;
            snprintf(root, sizeof root, "%s/dlc/romfs", base);
            walk(root, "", i);
            if (nfiles > b2) LOG("[mods] %s: %d files (the DLC's)\n", m[i].name, nfiles - b2);
            cur = was_cur;
        }
        if (wiiu_count[i]) LOG("[mods] %s: %d files made for the Wii U (Cemu) left out\n", m[i].name, wiiu_count[i]);
    }
    for (cur = 0; cur < 2; cur++) if (nfiles) qsort(files, nfiles, sizeof *files, by_rel);
    cur = was;
}

bool mods_romfs_override(const char *path, char *out, size_t cap) {
    int lo = 0, hi = nfiles - 1, at = -1;
    while (lo <= hi) {  // (the first entry with this path: the lowest-ranked mod)
        int mid = (lo + hi) / 2, c = strcmp(path, files[mid].rel);
        if (c <= 0) { if (!c) at = mid; hi = mid - 1; }
        else lo = mid + 1;
    }
    if (at < 0) return false;
    snprintf(out, cap, "%s", files[at].host);
    return true;
}

int mods_file_count(void) { return nfiles; }

bool mods_file(int i, const char **path, const char **host) {
    if (i < 0 || i >= nfiles) return false;
    bool repeat = i > 0 && !strcmp(files[i].rel, files[i - 1].rel);  // (a later mod's copy: the first one wins)
    *path = repeat ? NULL : files[i].rel;
    *host = files[i].host;
    return true;
}

const char *mods_note(const char *name, char *buf, size_t cap) {
    buf[0] = 0;
    char dirp[1024], pick[1400] = "";
    if (!mods_base(name, dirp, sizeof dirp)) return buf;
    DIR *d = opendir(dirp);
    if (!d) return buf;
    struct dirent *e;
    int best = -1;
    while ((e = readdir(d))) {  // a .txt; the one that looks like the mod's own note first
        size_t l = strlen(e->d_name);
        if (l < 5 || strcasecmp(e->d_name + l - 4, ".txt")) continue;
        char low[256];
        snprintf(low, sizeof low, "%s", e->d_name);
        for (char *c = low; *c; c++) *c = (char)tolower((unsigned char)*c);
        int score = strstr(low, "sobre") || strstr(low, "about") || strstr(low, "readme") || strstr(low, "credit") ? 1 : 0;
        if (score > best) best = score, snprintf(pick, sizeof pick, "%s/%s", dirp, e->d_name);
    }
    closedir(d);
    if (!pick[0]) return buf;
    FILE *f = fopen(pick, "rb");
    if (!f) return buf;
    char raw[2048];
    size_t n = fread(raw, 1, sizeof raw - 1, f), o = 0;
    fclose(f);
    for (size_t i = 0; i < n && o + 3 < cap;) {  // ASCII and U+0080..U+00FF only (the menu font's)
        unsigned char c = (unsigned char)raw[i];
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        if (i + len > n) break;
        if (c < 0x80) { if (c != '\r') buf[o++] = (char)c; }
        else if (len == 2 && (c == 0xC2 || c == 0xC3)) buf[o++] = (char)c, buf[o++] = raw[i + 1];
        i += len;
    }
    buf[o] = 0;
    // (symbols dropped at a line's start leave a space: trim them)
    char *w = buf;
    for (char *r = buf; *r;) {
        if ((r == buf || r[-1] == '\n') && *r == ' ') { r++; continue; }
        *w++ = *r++;
    }
    *w = 0;
    return buf;
}
#else
int mods_list(ModInfo *out, int max) { (void)out, (void)max; return 0; }
void mods_set(const char *name, bool on) { (void)name, (void)on; }
bool mods_move(const char *name, int delta) { (void)name, (void)delta; return false; }
void mods_set_code(const char *name, bool on) { (void)name, (void)on; }
void mods_scan(void) {}
bool mods_romfs_override(const char *path, char *out, size_t cap) { (void)path, (void)out, (void)cap; return false; }
int mods_file_count(void) { return 0; }
void mods_select_dlc(bool dlc) { (void)dlc; }
bool mods_file(int i, const char **path, const char **host) { (void)i, (void)path, (void)host; return false; }
const char *mods_note(const char *name, char *buf, size_t cap) { (void)name; if (cap) buf[0] = 0; return buf; }
int mods_wiiu_files(const char *name) { (void)name; return 0; }
bool mods_base(const char *name, char *out, size_t cap) { (void)name, (void)out, (void)cap; return false; }
void mods_bnp_prepare(bool dlc, BnpRead read, void *ud, const char *game_id) { (void)dlc, (void)read, (void)ud, (void)game_id; }
const char *mods_bnp_error(void) { return ""; }
#endif
