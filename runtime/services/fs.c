// fsp-srv: RomFS as a raw storage image, save data and SD card backed by host directories.
#include <dirent.h>
#include <errno.h>
#if defined(__ANDROID__) || defined(__linux__)
#include <malloc.h>
#endif
#include <pthread.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../benchmark.h"
#include "../benchmark_perf.h"
#include "../mods.h"
#include "../hle.h"
#include "../ipc.h"
#include "../paths.h"
#include "../romfs_build.h"
#include "../botw_formats.h"
#include "../coop_overlay.h"
#include "../coop_session.h"
#include "../platform.h"
#include "../save_journal.h"
#include "../settings.h"

#define COOP_OVERLAY_DIR "coop/overlay"  // (relative to the version folder, the data root)
bool rt_coop_wanted(void);          // (coop.c: co-op asked for in this run)

#define FS_PATH_NOT_FOUND MAKE_RESULT(2, 1)
#define FS_PATH_EXISTS MAKE_RESULT(2, 2)
#define FS_TARGET_LOCKED MAKE_RESULT(2, 7)
#define FS_NOT_EMPTY MAKE_RESULT(2, 8)

const char *g_save_dir = "save";
static int romfs_fd = -1;

// The app's own reads of the game's RomFS (fs_romfs_read: the touch controls' icons, on the thread that draws the
// overlay) against the game's thread making the index (rom_index, at the first open) or dropping it (a reboot): the
// index is theirs only between the two, under rom_ui_lock. rom_gen: which mount it is (0: none yet) - a new one each
// time the index is made, the game's files or mods possibly others.
static pthread_mutex_t rom_ui_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t rom_gen, rom_gens;

static size_t fs_heap_used(void) {
#if defined(__ANDROID__) || defined(__linux__)
    return (size_t)mallinfo().uordblks;
#else
    return 0;
#endif
}

// The game files used in place (main.c g_romfs_link: extracted/romfs.link names the player's own romfs/ folder): no
// romfs.bin, its image made up from that folder (romfs_build.h romfs_virtual) - romfs_fd is then VIRT_FD, and every
// read of the image goes through img_pread. Kept over a reboot (the same files).
#define VIRT_FD (-2)
static RomfsVirtual *romfs_virt;
static ssize_t img_pread_once(int fd, void *dst, size_t n, uint64_t off) {
    if (fd == VIRT_FD) return romfs_virt ? (ssize_t)romfs_virtual_read(romfs_virt, dst, n, off) : -1;
    return pread(fd, dst, n, (off_t)off);
}
// A read by the kernel into the game's memory (pread) can't fault: a page that write tracking made read-only (the copy
// mode, Mali) fails it with EFAULT, or cuts it short. Even after plat_write_prepare, the render thread may close pages
// again before pread gets there. On EFAULT, what's left goes through a bounce buffer + memcpy so write tracking's fault
// handler opens the page normally and the read cannot come back short. LARECOMP_FS_BOUNCE=1: every read through buffer.
static uint64_t fs_read_bounced;
static ssize_t pread_bounced(int fd, uint8_t *dst, size_t n, uint64_t off) {
    enum { CHUNK = 1 << 20 };
    uint8_t *buf = malloc(n < CHUNK ? n : CHUNK);
    if (!buf) return -1;
    size_t done = 0;
    while (done < n) {
        size_t want = n - done < CHUNK ? n - done : CHUNK;
        ssize_t r = img_pread_once(fd, buf, want, off + done);
        if (r <= 0) break;
        memcpy(dst + done, buf, (size_t)r);
        done += (size_t)r;
    }
    free(buf);
    return (ssize_t)done;
}
static ssize_t pread_guest(int fd, void *dst, size_t n, uint64_t off) {
    static int always = -1;
    if (always < 0) {
        always = getenv("LARECOMP_FS_BOUNCE") && atoi(getenv("LARECOMP_FS_BOUNCE")) > 0;
        if (always) LOG("[fs] LARECOMP_FS_BOUNCE: every read into the game's memory through a buffer\n");
    }
    if (always) return pread_bounced(fd, dst, n, off);
    size_t done = 0;
    while (done < n) {
        errno = 0;
        ssize_t r = img_pread_once(fd, (uint8_t *)dst + done, n - done, off + done);
        if (r > 0) { done += (size_t)r; continue; }
        if (r == 0) break;
        if (errno != EFAULT) return done ? (ssize_t)done : -1;
        uint64_t k = __atomic_add_fetch(&fs_read_bounced, 1, __ATOMIC_RELAXED);
        ssize_t b = pread_bounced(fd, (uint8_t *)dst + done, n - done, off + done);
        if ((k & (k - 1)) == 0 || b < (ssize_t)(n - done))
            LOG("[fs] a read into the game's memory found its pages read-only: read through a buffer (%llu times)%s\n",
                (unsigned long long)k, b < (ssize_t)(n - done) ? " - and it still came back short" : "");
        if (b > 0) done += (size_t)b;
        break;
    }
    return (ssize_t)done;
}
static ssize_t img_pread(int fd, void *dst, size_t n, uint64_t off) { return pread_guest(fd, dst, n, off); }
static uint64_t img_size(int fd) {
    if (fd == VIRT_FD) return romfs_virt ? romfs_virtual_size(romfs_virt) : 0;
    struct stat sb;
    return fstat(fd, &sb) ? 0 : (uint64_t)sb.st_size;
}

// ------------------------------------------------------------------ RomFS file index (offset -> path)
#include "romfs_overlay.h"  // (Overlay)

// A mod with the uncompressed form of a Yaz0 file the game reads (X.bfres for X.sbfres, #353: the tools extract them so,
// and the game never asked for that name): served as Yaz0 without compression - the 16-byte header, then groups of a
// flag byte 0xFF (eight literals) and 8 bytes. Its size for n bytes, and the bytes at an offset of it.
static uint64_t yaz0_size(uint64_t n) { return 16 + n + (n + 7) / 8; }
static ssize_t yaz0_read(int fd, uint64_t raw, uint8_t *dst, uint64_t n, uint64_t in) {
    uint64_t total = yaz0_size(raw), done = 0;
    if (in >= total) return 0;
    if (n > total - in) n = total - in;
    while (done < n) {
        uint64_t o = in + done;
        if (o < 16) {
            uint8_t h[16] = {'Y', 'a', 'z', '0', (uint8_t)(raw >> 24), (uint8_t)(raw >> 16), (uint8_t)(raw >> 8), (uint8_t)raw};
            uint64_t k = 16 - o < n - done ? 16 - o : n - done;
            memcpy(dst + done, h + o, (size_t)k);
            done += k;
            continue;
        }
        uint64_t g = (o - 16) / 9, w = (o - 16) % 9;
        if (w == 0) { dst[done++] = 0xFF; continue; }
        uint64_t src = g * 8 + (w - 1), k = 9 - w;  // (the rest of this group's literals)
        if (k > n - done) k = n - done;
        if (src + k > raw) k = raw > src ? raw - src : 0;
        if (!k) { dst[done++] = 0; continue; }
        ssize_t r = pread_guest(fd, dst + done, (size_t)k, src);
        if (r <= 0) { memset(dst + done, 0, (size_t)(n - done)); return (ssize_t)n; }
        done += (uint64_t)r;
    }
    return (ssize_t)n;
}
// in-image patches (copies of RomFS tables with changes): header, dir meta, file hash, file meta
typedef struct { uint64_t off, size; uint8_t *data; } Patch;
// Lets the runtime see which game files are being streamed (e.g. which level is loading).
typedef struct { uint64_t off, size; char *path; uint32_t meta; } RomFile;
// One image's mods: the patched tables, what's appended past its end, its file index. Two: the game's and the DLC's
// (a mod folder named for the DLC's title changes the DLC's own files - Relics of the Past's Map/MainField units: the
// game reads those from the DLC's image when it's installed, and the mod's events looped without them, #65). R: the
// image this thread works on (rom_index and the reads set it); the names below are its fields.
typedef struct {
    Patch patches_[8];
    Patch audio_groups;
    int npatches_;
    Overlay *ov_;
    int ov_n_, ov_cap_;
    uint8_t *ov_meta_;
    uint64_t ov_meta_off_, ov_meta_size_, ov_end_;
    RomFile *rom_files_;
    int rom_nfiles_;
    uint64_t rom_data_off_;
    bool dlc;
    char **arena_;       // (the paths' blocks: rom_strcat; arena_paths_ false: each path malloc'd)
    int narena_;
    char *arena_cur_;
    size_t arena_left_;
    bool arena_paths_;
    int *icon_idx_;      // (fs_romfs_read_ex: the UI/StockItem/ files' indexes, by path; NULL: not made yet)
    int nicon_idx_;
} RomImage;
static RomImage img_game, img_dlc = {.dlc = true};
static __thread RomImage *R = &img_game;
#define patches (R->patches_)
#define npatches (R->npatches_)
#define ov (R->ov_)
#define ov_n (R->ov_n_)
#define ov_cap (R->ov_cap_)
#define ov_meta (R->ov_meta_)
#define ov_meta_off (R->ov_meta_off_)
#define ov_meta_size (R->ov_meta_size_)
#define ov_end (R->ov_end_)
#define rom_files (R->rom_files_)
#define rom_nfiles (R->rom_nfiles_)
#define rom_data_off (R->rom_data_off_)

static void image_reset(RomImage *img) {
    RomImage *was = R;
    R = img;
    free(R->audio_groups.data);
    R->audio_groups = (Patch){0};
    for (int i = 0; i < ov_n; i++) {
        if (ov[i].fd >= 0) close(ov[i].fd);
        free(ov[i].path);
    }
    for (int i = 0; i < npatches; i++) free(patches[i].data);  // (ov_meta and the extended table are among these)
    if (!R->arena_paths_)
        for (int i = 0; i < rom_nfiles; i++) free(rom_files[i].path);
    for (int i = 0; i < R->narena_; i++) free(R->arena_[i]);
    free(R->arena_), R->arena_ = NULL, R->narena_ = 0, R->arena_cur_ = NULL, R->arena_left_ = 0, R->arena_paths_ = false;
    free(R->icon_idx_), R->icon_idx_ = NULL, R->nicon_idx_ = 0;
    free(ov), free(rom_files);
    ov = NULL, ov_n = ov_cap = 0;
    ov_meta = NULL, ov_meta_off = ov_meta_size = ov_end = 0;
    npatches = 0;
    rom_files = NULL, rom_nfiles = 0, rom_data_off = 0;
    R = was;
}

static int aoc_fd = -1;

// Reboot: the next boot builds its own index / overlay when the game opens the RomFS again.
RT_ON_RESET(fs_reset) {
    pthread_mutex_lock(&rom_ui_lock);
    __atomic_store_n(&rom_gen, 0, __ATOMIC_RELEASE);
    image_reset(&img_game);
    pthread_mutex_unlock(&rom_ui_lock);
    image_reset(&img_dlc);
    if (aoc_fd >= 0) close(aoc_fd);
    aoc_fd = -1;
    if (romfs_fd >= 0) close(romfs_fd);
    romfs_fd = -1;  // (romfs_virt stays: the same files next boot)
    g_save_dir = "save";
}

// RomFS mods: LARECOMP_MODS=<folder> with a romfs/ laid out like the game's; its files replace the game's files of the
// same path, and files the game doesn't have are added (in directories it has).
static const char *mods_dir(void) {
    const char *e = getenv("LARECOMP_MODS");
    return e && *e ? e : NULL;
}

// Co-op (runtime/coop_overlay.c): the other player's Link is an actor built from the player's own files at boot into
// coop/overlay/romfs (the version folder's), served like a mod and before every other one (it adds Dm_CoopLinkE and
// edits ActorInfo and the ResourceSizeTable, which those mods' own copies would otherwise hide).
static bool coop_on;
static const char *coop_dir(void) { return coop_on ? COOP_OVERLAY_DIR : NULL; }

static bool dir_override(const char *d, const char *path, char *out, size_t cap) {
    if (!d) return false;
    snprintf(out, cap, "%s/romfs/%s", d, path);
    struct stat sb;
    return stat(out, &sb) == 0 && S_ISREG(sb.st_mode);
}

static bool mods_override(const char *path, char *out, size_t cap) {
    return dir_override(coop_dir(), path, out, cap) || dir_override(mods_dir(), path, out, cap);
}

// The game's files by path while the image is indexed (the builder reads them before any mod is applied)
static int rom_index_fd = -1;
static uint8_t *coop_rom_read(void *ud, const char *path, size_t *n) {
    (void)ud;
    for (int i = 0; i < rom_nfiles; i++) {
        if (strcmp(rom_files[i].path, path)) continue;
        uint8_t *d = malloc(rom_files[i].size ? rom_files[i].size : 1);
        if (d && img_pread(rom_index_fd, d, rom_files[i].size, rom_files[i].off) == (ssize_t)rom_files[i].size) {
            *n = rom_files[i].size;
            return d;
        }
        free(d);
        return NULL;
    }
    return NULL;
}

// Builds the overlay when co-op is on (1.9.0 only) and it is missing or from another builder version
static void coop_overlay_prepare(int fd) {
    if (!rt_coop_wanted() || rt_game_version() != 190) return;
    if (!coop_overlay_ready(COOP_OVERLAY_DIR)) {
        char why[256] = "";
        uint64_t t0 = plat_now_ns();
        rom_index_fd = fd;
        bool ok = coop_overlay_build(coop_rom_read, NULL, COOP_OVERLAY_DIR, why, sizeof why);
        rom_index_fd = -1;
        LOG("[coop] overlay %s in %.1f s%s%s\n", ok ? "built" : "NOT built", (plat_now_ns() - t0) / 1e9, ok ? "" : ": ",
            ok ? "" : why);
        if (!ok) return;
    }
    coop_on = true;
}

// (2026-12-11) BCML mods (.bnp) merge their ActorInfo and ResourceSizeTable into copies that are served before the
// co-op overlay's (the merged file has the game's compressed name, the overlay's the plain one). Merged from the game's
// own, those copies had no Dm_CoopLinkE and no sizes for its resources: with any BCML mod on, the game crashed when the
// other player's avatar was created (main+14ab9b8). With co-op on, the merge starts from the overlay's two files instead.
static bool bnp_from_overlay(const char *path, char *plain, size_t cap) {
    static const char *const k[] = {"Actor/ActorInfo.product.sbyml", "System/Resource/ResourceSizeTable.product.srsizetable"};
    if (!coop_on) return false;
    for (int i = 0; i < 2; i++) {
        if (strcmp(path, k[i])) continue;
        const char *dot = strrchr(path, '.');
        snprintf(plain, cap, "%s/romfs/%.*s.%s", COOP_OVERLAY_DIR, (int)(dot - path), path, dot + 2);
        struct stat sb;
        return stat(plain, &sb) == 0 && S_ISREG(sb.st_mode);
    }
    return false;
}
static uint8_t *bnp_base_read(void *ud, const char *path, size_t *n) {
    char plain[1024];
    if (!ud && bnp_from_overlay(path, plain, sizeof plain)) {  // (ud: the DLC's image, which has neither)
        FILE *f = fopen(plain, "rb");
        uint8_t *d = NULL;
        if (f && !fseek(f, 0, SEEK_END)) {
            long len = ftell(f);
            if (len > 0 && !fseek(f, 0, SEEK_SET) && (d = malloc((size_t)len)) && fread(d, 1, (size_t)len, f) == (size_t)len)
                *n = (size_t)len;
            else
                free(d), d = NULL;
        }
        if (f) fclose(f);
        if (d) return d;
        LOG("[mods] BCML: cannot read the co-op overlay's %s: the game's is merged\n", plain);
    }
    return coop_rom_read(NULL, path, n);
}

static int rom_cmp(const void *a, const void *b) {
    const RomFile *x = a, *y = b;
    return x->off < y->off ? -1 : x->off > y->off;
}

// A path for the index (a + b): from blocks of 1 MB that live as long as the index - tens of thousands of paths
// otherwise take one malloc each, with its own header and rounding (LARECOMP_ROM_INDEX_OLD=1: a malloc each)
static char *rom_strcat(const char *a, size_t la, const char *b, size_t lb) {
    size_t n = la + lb + 1;
    char *p;
    if (!R->arena_paths_) p = malloc(n);
    else {
        enum { BLOCK = 1 << 20 };
        if (n > R->arena_left_) {
            size_t sz = n > BLOCK ? n : BLOCK;
            char **a2 = realloc(R->arena_, sizeof *a2 * (R->narena_ + 1));
            char *blk = a2 ? malloc(sz) : NULL;
            if (a2) R->arena_ = a2;
            if (!blk) FATAL("[fs] out of memory for the RomFS index\n");
            R->arena_[R->narena_++] = blk;
            R->arena_cur_ = blk, R->arena_left_ = sz;
        }
        p = R->arena_cur_;
        R->arena_cur_ += n, R->arena_left_ -= n;
    }
    if (!p) FATAL("[fs] out of memory for the RomFS index\n");
    memcpy(p, a, la);
    memcpy(p + la, b, lb);
    p[la + lb] = 0;
    return p;
}

static void rom_dir_path(const uint8_t *dmeta, uint32_t dsize, uint32_t dir, char *out, size_t cap) {
    char parts[16][256];
    int n = 0;
    while (dir != 0 && dir < dsize && n < 16) {  // root (offset 0) has an empty name
        uint32_t parent, namelen;
        memcpy(&parent, dmeta + dir, 4);
        memcpy(&namelen, dmeta + dir + 0x14, 4);
        if (namelen > 255) namelen = 255;
        memcpy(parts[n], dmeta + dir + 0x18, namelen);
        parts[n][namelen] = 0;
        n++;
        dir = parent;
    }
    out[0] = 0;
    for (int i = n - 1; i >= 0; i--) { strlcat(out, parts[i], cap); strlcat(out, "/", cap); }
}

// ---- files a mod ADDS (names the game's RomFS doesn't have). The game parses the
// RomFS tables itself, so they're extended: a copy of the file-meta table with the new entries appended (linked
// into their directory's file list and the name hash buckets) is placed past the end of the image, the header,
// directory table and hash tables are patched to match. Directories the game doesn't have are added the same way
// (the directory table then goes past the end too): Relics of the Past adds 138 files to 1.6.0, 20 of them in a new
// Model/Giant_Dark (issue #65 - the menu's mods replaced files only, and the game crashed looking up an added one).
static uint32_t romfs_hash(uint32_t parent, const char *name, uint32_t len) {
    uint32_t hash = parent ^ 123456789;
    for (uint32_t i = 0; i < len; i++) { hash = (hash >> 5) | (hash << 27); hash ^= (uint8_t)name[i]; }
    return hash;
}

static int path_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

typedef struct { char rel[1024]; char host[1200]; uint64_t size; } NewFile;

static void walk_new(const char *root, const char *rel, char **known, int nknown, NewFile **out, int *n, int *cap) {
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
        if (S_ISDIR(sb.st_mode)) { walk_new(root, r2, known, nknown, out, n, cap); continue; }
        const char *key = r2;
        if (bsearch(&key, known, nknown, sizeof *known, path_cmp)) continue;  // replaces an existing file
        const char *dot = strrchr(r2, '.');
        if (dot && !strchr(dot, '/')) {  // X.<ext> of the game's X.s<ext>: served wrapped in its place, not a new file
            char sv[1100];
            snprintf(sv, sizeof sv, "%.*s.s%s", (int)(dot - r2), r2, dot + 1);
            const char *skey = sv;
            if (bsearch(&skey, known, nknown, sizeof *known, path_cmp)) continue;
        }
        if (*n == *cap) { *cap = *cap ? *cap * 2 : 64; *out = realloc(*out, sizeof **out * *cap); }
        strlcpy((*out)[*n].rel, r2, sizeof (*out)[*n].rel);
        strlcpy((*out)[*n].host, h2, sizeof (*out)[*n].host);
        (*out)[*n].size = (uint64_t)sb.st_size;
        (*n)++;
    }
    closedir(d);
}

// A growing copy of the directory table
typedef struct { uint8_t *p; uint64_t n, cap; } DirTab;

// directory entry offset for "a/b/c" (a walk from the root, offset 0). A missing one is -1, or made when hb is given:
// appended, first in its parent's children and in its name's bucket of the directory hash table hb (nb buckets)
static int64_t dir_lookup(DirTab *t, const char *path, uint8_t *hb, uint32_t nb) {
    uint32_t cur = 0;
    char buf[1024];
    strlcpy(buf, path, sizeof buf);
    for (char *tok = strtok(buf, "/"); tok; tok = strtok(NULL, "/")) {
        uint32_t child, nl = (uint32_t)strlen(tok);
        memcpy(&child, t->p + cur + 8, 4);
        while (child != 0xFFFFFFFFu && child + 0x18 <= t->n) {
            uint32_t cl;
            memcpy(&cl, t->p + child + 0x14, 4);
            if (cl == nl && !memcmp(t->p + child + 0x18, tok, nl)) break;
            memcpy(&child, t->p + child + 4, 4);
        }
        if (child == 0xFFFFFFFFu || child + 0x18 > t->n) {
            if (!hb || !nb) return -1;
            uint64_t sz = 0x18 + ((nl + 3) & ~3u);
            if (t->n + sz > t->cap) { t->cap = (t->n + sz) * 2; t->p = realloc(t->p, t->cap); }
            // parent, sibling (the parent's first child until now), first child dir, first file, next in its hash
            // bucket, name length, name
            uint32_t at = (uint32_t)t->n, none = 0xFFFFFFFFu, sib, bucket = romfs_hash(cur, tok, nl) % nb, next;
            memcpy(&sib, t->p + cur + 8, 4);
            memcpy(&next, hb + 4 * bucket, 4);
            uint8_t *e = t->p + at;
            memset(e, 0, sz);
            memcpy(e, &cur, 4), memcpy(e + 4, &sib, 4), memcpy(e + 8, &none, 4), memcpy(e + 0xC, &none, 4);
            memcpy(e + 0x10, &next, 4), memcpy(e + 0x14, &nl, 4), memcpy(e + 0x18, tok, nl);
            memcpy(t->p + cur + 8, &at, 4);
            memcpy(hb + 4 * bucket, &at, 4);
            t->n += sz;
            child = at;
        }
        cur = child;
    }
    return cur;
}

// LARECOMP_ROM_INDEX_OLD=1 (an A/B's control): the index made as before - each file's directory walked up,
// a malloc per path, every path sorted for the mods even with none
static int rom_index_old(void) {
    static int old = -1;
    if (old < 0) old = getenv("LARECOMP_ROM_INDEX_OLD") && atoi(getenv("LARECOMP_ROM_INDEX_OLD")) > 0;
    return old;
}

static void add_new_files(int fd, const uint64_t *h, const uint8_t *dmeta, uint64_t dsz, uint64_t fsz) {
    if (!rom_index_old() && !(R->dlc ? NULL : coop_dir()) && !(R->dlc ? NULL : mods_dir()) && !mods_file_count()) return;
    char **known = malloc(sizeof *known * rom_nfiles);
    for (int i = 0; i < rom_nfiles; i++) known[i] = rom_files[i].path;
    qsort(known, rom_nfiles, sizeof *known, path_cmp);
    NewFile *nf = NULL;
    int n = 0, cap = 0;
    const char *dirs[2] = {R->dlc ? NULL : coop_dir(), R->dlc ? NULL : mods_dir()};  // (co-op's, LARECOMP_MODS)
    for (int k = 0; k < 2; k++) {
        if (!dirs[k]) continue;
        char root[1100];
        snprintf(root, sizeof root, "%s/romfs", dirs[k]);
        walk_new(root, "", known, rom_nfiles, &nf, &n, &cap);
    }
    int from_dir = n;
    for (int i = 0; i < mods_file_count(); i++) {  // the menu's mods (LARECOMP_MODS's file first, as for replacements)
        const char *rel, *host;
        struct stat sb;
        if (!mods_file(i, &rel, &host) || !rel || bsearch(&rel, known, rom_nfiles, sizeof *known, path_cmp)) continue;
        bool dup = false;
        for (int k = 0; k < from_dir && !dup; k++) dup = !strcmp(nf[k].rel, rel);
        if (dup || stat(host, &sb) || !S_ISREG(sb.st_mode)) continue;
        if (n == cap) { cap = cap ? cap * 2 : 64; nf = realloc(nf, sizeof *nf * cap); }
        strlcpy(nf[n].rel, rel, sizeof nf[n].rel);
        strlcpy(nf[n].host, host, sizeof nf[n].host);
        nf[n].size = (uint64_t)sb.st_size;
        n++;
    }
    free(known);
    if (!n) return;
    rom_files = realloc(rom_files, sizeof(RomFile) * (rom_nfiles + n));
    uint64_t hoff = h[5], hsz = h[6], dhoff = h[1], dhsz = h[2];
    uint8_t *hcopy = malloc(hsz), *dhcopy = malloc(dhsz), *head = malloc(0x50);
    if (img_pread(fd, hcopy, hsz, (off_t)hoff) != (ssize_t)hsz || img_pread(fd, dhcopy, dhsz, (off_t)dhoff) != (ssize_t)dhsz ||
        img_pread(fd, head, 0x50, 0) != 0x50)
        return;
    DirTab dt = {malloc(dsz), dsz, dsz};
    memcpy(dt.p, dmeta, dsz);
    int new_dirs = 0;
    for (int i = 0; i < n; i++) {  // the directories first: the table's size places what follows it
        char dirp[1024];
        strlcpy(dirp, nf[i].rel, sizeof dirp);
        char *slash = strrchr(dirp, '/');
        if (slash) *slash = 0; else dirp[0] = 0;
        uint64_t before = dt.n;
        dir_lookup(&dt, dirp, dhcopy, (uint32_t)(dhsz / 4));
        if (dt.n != before) new_dirs++;
    }
    uint8_t *dcopy = dt.p;
    // the file-meta table to extend: the override-patched copy if there is one
    const uint8_t *base_meta = ov_meta;
    uint8_t *tmp = NULL;
    if (!base_meta) { tmp = malloc(fsz); img_pread(fd, tmp, fsz, (off_t)h[7]); base_meta = tmp; }
    uint64_t extra = 0;
    for (int i = 0; i < n; i++) {
        const char *name = strrchr(nf[i].rel, '/');
        name = name ? name + 1 : nf[i].rel;
        extra += 0x20 + ((strlen(name) + 3) & ~3u);
    }
    uint64_t nsz = fsz + extra;
    uint8_t *meta = calloc(1, nsz);
    memcpy(meta, base_meta, fsz);
    free(tmp);
    if (!ov_end) ov_end = (img_size(fd) + 0xF) & ~0xFull;
    // past the end: the directory table when it grew, the file table, then the new files' data
    bool dirs_moved = dt.n > dsz;
    uint64_t dir_at = ov_end, meta_at = dirs_moved ? (dir_at + dt.n + 0xF) & ~0xFull : ov_end;
    uint64_t data_at = (meta_at + nsz + 0xF) & ~0xFull;
    uint32_t nb = (uint32_t)(hsz / 4);
    uint64_t o = fsz;
    int added = 0;
    for (int i = 0; i < n; i++) {
        char dirp[1024];
        strlcpy(dirp, nf[i].rel, sizeof dirp);
        char *slash = strrchr(dirp, '/');
        const char *name = slash ? slash + 1 : nf[i].rel;
        if (slash) *slash = 0; else dirp[0] = 0;
        int64_t dir = dir_lookup(&dt, dirp, NULL, 0);
        if (dir < 0) { LOG("[fs] mod file %s: its directory couldn't be added, skipped\n", nf[i].rel); continue; }
        uint32_t nl = (uint32_t)strlen(name), d32 = (uint32_t)dir, entry = (uint32_t)o, child;
        memcpy(&child, dcopy + dir + 0xC, 4);  // dir's first file -> becomes our sibling
        uint64_t rel = data_at - rom_data_off, size = nf[i].size;
        uint32_t bucket = romfs_hash(d32, name, nl) % nb, prev;
        memcpy(&prev, hcopy + 4 * bucket, 4);
        memcpy(meta + o, &d32, 4);
        memcpy(meta + o + 4, &child, 4);
        memcpy(meta + o + 8, &rel, 8);
        memcpy(meta + o + 0x10, &size, 8);
        memcpy(meta + o + 0x18, &prev, 4);
        memcpy(meta + o + 0x1C, &nl, 4);
        memcpy(meta + o + 0x20, name, nl);
        memcpy(dcopy + dir + 0xC, &entry, 4);
        memcpy(hcopy + 4 * bucket, &entry, 4);
        o += 0x20 + ((nl + 3) & ~3u);
        if (ov_n == ov_cap) { ov_cap = ov_cap ? ov_cap * 2 : 256; ov = realloc(ov, sizeof *ov * ov_cap); }
        ov[ov_n++] = (Overlay){data_at, size, strdup(nf[i].host), -1, NULL, 0};
        rom_files[rom_nfiles++] = (RomFile){data_at, size, rom_strcat(nf[i].rel, strlen(nf[i].rel), "", 0), entry};
        data_at = (data_at + size + 0xF) & ~0xFull;
        added++;
    }
    // the new tables go before the new data (keep the overlay list sorted by start)
    int blobs = dirs_moved ? 2 : 1;
    while (ov_n + blobs > ov_cap) { ov_cap = ov_cap ? ov_cap * 2 : 256; ov = realloc(ov, sizeof *ov * ov_cap); }
    memmove(ov + (ov_n - added) + blobs, ov + (ov_n - added), sizeof *ov * added);
    if (dirs_moved) ov[ov_n - added] = (Overlay){dir_at, dt.n, NULL, -1, dt.p};
    ov[ov_n - added + blobs - 1] = (Overlay){meta_at, nsz, NULL, -1, meta};
    ov_n += blobs;
    ov_end = data_at;
    uint64_t fmeta_off = meta_at, fmeta_size = o, dmeta_off = dir_at, dmeta_size = dt.n;
    memcpy(head + 7 * 8, &fmeta_off, 8);
    memcpy(head + 8 * 8, &fmeta_size, 8);
    if (dirs_moved) memcpy(head + 3 * 8, &dmeta_off, 8), memcpy(head + 4 * 8, &dmeta_size, 8);
    patches[npatches++] = (Patch){0, 0x50, head};
    if (!dirs_moved) patches[npatches++] = (Patch){h[3], dsz, dcopy};
    patches[npatches++] = (Patch){hoff, hsz, hcopy};
    patches[npatches++] = (Patch){dhoff, dhsz, dhcopy};
    LOG("[fs] mods: %d new romfs files%s\n", added, new_dirs ? " (and new directories)" : "");
}

static ssize_t romfs_read(int fd, uint8_t *dst, uint64_t size, uint64_t off);
#include "audio_groups.inc"

// (#725) Folder mods (mods/<name>/romfs) replace files with bigger ones (Zelda's Ballad: 1045 files, armor packs 2-20x the
// game's) while the game's ResourceSizeTable still lists the old sizes: the game can't load such a resource (it waits or
// crashes - runtime/bnp.c does the same for .bnp mods). The table that is served - the game's, a BCML merge's, the co-op
// overlay's, or one a mod ships - gets its too-small entries raised, in a copy served in its place (as the plain file the
// co-op overlay uses too: yaz0_read wraps it). A mod's own table wins: only entries still too small for the mod's files
// are raised, none lowered or taken out. Files of the BCML merge (mods/.bnp-*) were sized by it and are left out.
#define RSTB_PATH "System/Resource/ResourceSizeTable.product.srsizetable"
#define FOLDER_RSTB "mods/.folder-rstb/ResourceSizeTable.product.rsizetable"
static bool folder_rstb_on;

static uint64_t yaz0_decomp_size(const uint8_t *h, size_t n, uint64_t file_size) {  // (Yaz0 header: size at 4, big endian)
    if (n >= 16 && !memcmp(h, "Yaz0", 4)) return ((uint64_t)h[4] << 24) | ((uint64_t)h[5] << 16) | ((uint64_t)h[6] << 8) | h[7];
    return file_size;
}

static void folder_rstb_prepare(int fd, const uint8_t *fmeta) {
    folder_rstb_on = false;
    if (R->dlc) return;
    remove(FOLDER_RSTB);  // (made again below when still needed: a mod taken out leaves no old table behind)
    if (!rom_index_old() && !coop_dir() && !mods_dir() && !mods_file_count()) return;
    typedef struct { int i; uint64_t now, was; } Grown;
    Grown *g = NULL;
    int ng = 0, cap = 0, rstb_i = -1;
    for (int i = 0; i < rom_nfiles; i++) {  // (headers only: nothing is decompressed)
        char host[1200];
        if (!strcmp(rom_files[i].path, RSTB_PATH)) rstb_i = i;
        if (!(!R->dlc && mods_override(rom_files[i].path, host, sizeof host)) && !mods_romfs_override(rom_files[i].path, host, sizeof host)) continue;
        struct stat sb;
        uint64_t was_raw;
        memcpy(&was_raw, fmeta + rom_files[i].meta + 0x10, 8);
        if (strstr(host, "/.bnp-") || stat(host, &sb) || (uint64_t)sb.st_size <= was_raw) continue;
        uint8_t hd[16] = {0}, gd[16] = {0};
        FILE *f = fopen(host, "rb");
        size_t hn = f ? fread(hd, 1, sizeof hd, f) : 0;
        if (f) fclose(f);
        size_t gn = was_raw >= sizeof gd && img_pread(fd, gd, sizeof gd, rom_files[i].off) == (ssize_t)sizeof gd ? sizeof gd : 0;
        uint64_t now = yaz0_decomp_size(hd, hn, (uint64_t)sb.st_size), was = yaz0_decomp_size(gd, gn, was_raw);
        if (now <= was) continue;
        if (ng == cap) { cap = cap ? cap * 2 : 256; g = realloc(g, sizeof *g * (size_t)cap); }
        g[ng++] = (Grown){i, now, was};
    }
    if (!ng || rstb_i < 0) { free(g); return; }
    // the table that is served now (same order as the scan below: a file, else the plain one the co-op overlay writes)
    uint8_t *src = NULL, *dec = NULL;
    size_t sn = 0, dn = 0;
    char host[1200];
    bool found = (mods_override(RSTB_PATH, host, sizeof host) || mods_romfs_override(RSTB_PATH, host, sizeof host));
    if (!found) {
        static const char plain[] = "System/Resource/ResourceSizeTable.product.rsizetable";
        found = mods_override(plain, host, sizeof host) || mods_romfs_override(plain, host, sizeof host);
    }
    if (found) {
        FILE *f = fopen(host, "rb");
        long len = f && !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
        if (len > 0 && !fseek(f, 0, SEEK_SET) && (src = malloc((size_t)len)) && fread(src, 1, (size_t)len, f) == (size_t)len) sn = (size_t)len;
        else free(src), src = NULL;
        if (f) fclose(f);
    } else if ((src = malloc(rom_files[rstb_i].size ? rom_files[rstb_i].size : 1)) &&
               img_pread(fd, src, rom_files[rstb_i].size, rom_files[rstb_i].off) == (ssize_t)rom_files[rstb_i].size) {
        sn = rom_files[rstb_i].size;
    } else {
        free(src), src = NULL;
    }
    Rstb t;
    bool have = false;
    if (src) {
        dec = sn >= 16 && !memcmp(src, "Yaz0", 4) ? yaz0_decompress(src, sn, &dn) : (dn = sn, src);
        have = dec && rstb_read(dec, dn, &t);
    }
    int raised = 0;
    char names[3][96] = {{0}};
    for (int k = 0; have && k < ng; k++) {
        const char *path = rom_files[g[k].i].path;
        char name[1100];
        uint32_t cur;
        rstb_name_from_path(path, name, sizeof name);
        if (!rstb_get(&t, name, &cur)) continue;  // (no entry: the game sizes that file itself)
        const char *dot = strrchr(name, '.');
        bool pack = dot && !strcmp(dot, ".bactorpack"), archive = dot && (strstr(dot, "sarc") || strstr(dot, "pack"));
        // as bnp.c's merge: the new size and some room for actor packs; anything but an archive also by four times its growth
        uint64_t need = ((g[k].now + 0xFF) & ~0xFFull) + (pack ? 0x1000 : 0);
        if (!archive) {
            uint64_t grown = (uint64_t)cur + ((g[k].now - g[k].was) * 4 + 0xFF) / 0x100 * 0x100;
            if (grown > need) need = grown;
        }
        if (need > 0xFFFFFFFFull) need = 0xFFFFFFFFull;
        if (need <= cur || !rstb_set(&t, name, (uint32_t)need)) continue;
        if (raised < 3) snprintf(names[raised], sizeof names[0], "%s", name);
        raised++;
    }
    if (raised) {
        size_t on;
        uint8_t *o = rstb_write(&t, &on);
        mkdir("mods", 0755), mkdir("mods/.folder-rstb", 0755);
        FILE *f = o ? fopen(FOLDER_RSTB, "wb") : NULL;
        bool ok = f && fwrite(o, 1, on, f) == on;
        if (f) fclose(f);
        folder_rstb_on = ok;
        LOG("[fs] mods: size table raised for %d files (folder mods)%s: %s%s%s%s%s%s\n", raised, ok ? "" : " but NOT written",
            names[0], names[1][0] ? ", " : "", names[1], names[2][0] ? ", " : "", names[2], raised > 3 ? ", ..." : "");
        free(o);
    }
    if (have) rstb_free(&t);
    if (dec != src) free(dec);
    free(src);
    free(g);
}

static void rom_index(int fd) {
    uint64_t h[10];
    if (img_pread(fd, h, sizeof h, 0) != (ssize_t)sizeof h) return;
    // header: size, dir hash (off,size), dir meta (off,size), file hash (off,size), file meta (off,size), data off
    uint64_t doff = h[3], dsz = h[4], foff = h[7], fsz = h[8];
    rom_data_off = h[9];
    uint8_t *dmeta = malloc(dsz), *fmeta = malloc(fsz);
    if (img_pread(fd, dmeta, dsz, (off_t)doff) != (ssize_t)dsz || img_pread(fd, fmeta, fsz, (off_t)foff) != (ssize_t)fsz) return;
    uint64_t t0 = plat_now_ns();
    size_t heap0 = fs_heap_used();  // (the index's own memory, for the log)
    R->arena_paths_ = !rom_index_old();
    int cap = 4096;
    rom_files = malloc(sizeof(RomFile) * cap);
    // (a directory's files come one after another: its path made once for them, not walked up again for each)
    uint32_t last_parent = 0xFFFFFFFF;
    char dir[1024];
    size_t dirlen = 0;
    uint64_t path_bytes = 0;
    for (uint64_t o = 0; o + 0x20 <= fsz;) {
        uint32_t parent, namelen;
        uint64_t data, size;
        memcpy(&parent, fmeta + o, 4);
        memcpy(&data, fmeta + o + 8, 8);
        memcpy(&size, fmeta + o + 0x10, 8);
        memcpy(&namelen, fmeta + o + 0x1C, 4);
        if (parent != last_parent || rom_index_old()) {
            rom_dir_path(dmeta, (uint32_t)dsz, parent, dir, sizeof dir);
            dirlen = strlen(dir);
            last_parent = parent;
        }
        uint32_t nl = namelen > 255 ? 255 : namelen;
        if (o + 0x20 + nl > fsz) break;  // (a name past the table's end: a damaged table)
        if (rom_nfiles == cap) { cap *= 2; rom_files = realloc(rom_files, sizeof(RomFile) * cap); }
        char *path = rom_strcat(dir, dirlen, (const char *)fmeta + o + 0x20, strnlen((const char *)fmeta + o + 0x20, nl));
        path_bytes += dirlen + nl + 1;
        rom_files[rom_nfiles++] = (RomFile){rom_data_off + data, size, path, (uint32_t)o};
        o += 0x20 + ((namelen + 3) & ~3u);
    }
    uint64_t t_paths = plat_now_ns();
    for (int i = 0; i < rom_nfiles && !R->dlc; i++)
        if (romfs_path_is_dlc(rom_files[i].path))  // (#615 #617: 47749 files, a white screen after the intro)
            LOG("[fs] the DLC's files are mixed into the game's (%d files, with %s)\n", rom_nfiles, rom_files[i].path);
    // Mods: replacement files are served from the mods folder (LARECOMP_MODS), then from the game mods turned on in
    // the menu's Mods page (runtime/mods.c: mods/<mod>/romfs, Android). The file-meta table is patched (in a copy) to
    // point them at data appended past the end of the image; reads there go to host files.
    if (!R->dlc) coop_overlay_prepare(fd);
    {   // BCML mods (.bnp): their files merged with this image's own (runtime/mods.h mods_bnp_prepare), before the scan
        char game_id[128], coop_rstb[1024];
        int gl = snprintf(game_id, sizeof game_id, "v%d-%d-%llu", rt_game_version(), rom_nfiles, (unsigned long long)img_size(fd));
        struct stat cs;  // (the merge's cache is redone when co-op is turned on or off, or its overlay rebuilt)
        if (!R->dlc && bnp_from_overlay("System/Resource/ResourceSizeTable.product.srsizetable", coop_rstb, sizeof coop_rstb) && !stat(coop_rstb, &cs))
            snprintf(game_id + gl, sizeof game_id - (size_t)gl, " coop %lld-%lld", (long long)cs.st_size, (long long)cs.st_mtime);
        rom_index_fd = fd;
        mods_bnp_prepare(R->dlc, bnp_base_read, R->dlc ? (void *)1 : NULL, game_id);
        rom_index_fd = -1;
    }
    mods_scan();
    mods_select_dlc(R->dlc);  // (the DLC's image: the mods of its title)
    folder_rstb_prepare(fd, fmeta);
    bool mods_env = !R->dlc && (coop_dir() || mods_dir());
    int mods_walk = rom_index_old() || mods_env || mods_file_count() || folder_rstb_on ? rom_nfiles : 0;
    for (int i = 0; i < mods_walk; i++) {
        char host[1200];
        uint64_t raw = 0;
        if (folder_rstb_on && !R->dlc && !strcmp(rom_files[i].path, RSTB_PATH)) {  // (#725: the raised copy, served as Yaz0)
            struct stat rs;
            if (stat(FOLDER_RSTB, &rs) || !rs.st_size) continue;
            snprintf(host, sizeof host, "%s", FOLDER_RSTB);
            raw = (uint64_t)rs.st_size;
        } else if (!(!R->dlc && mods_override(rom_files[i].path, host, sizeof host)) && !mods_romfs_override(rom_files[i].path, host, sizeof host)) {
            // X.s<ext> (Yaz0) asked for, the mod has X.<ext>: wrapped (yaz0_read)
            const char *dot = strrchr(rom_files[i].path, '.');
            if (!dot || dot[1] != 's' || !dot[2] || strchr(dot, '/')) continue;
            char plain[1024];
            snprintf(plain, sizeof plain, "%.*s.%s", (int)(dot - rom_files[i].path), rom_files[i].path, dot + 2);
            if (!(!R->dlc && mods_override(plain, host, sizeof host)) && !mods_romfs_override(plain, host, sizeof host)) continue;
            struct stat ps;
            if (stat(host, &ps) || !ps.st_size || ps.st_size > 0xFFFFFFFFLL) continue;
            raw = (uint64_t)ps.st_size;
            static int nlog;
            if (nlog++ < 20) LOG("[fs] mods: %s served from its uncompressed %s\n", rom_files[i].path, plain);
        }
        struct stat sb;
        if (stat(host, &sb)) continue;
        if (!ov_meta) {
            ov_meta = malloc(fsz);
            memcpy(ov_meta, fmeta, fsz);
            ov_meta_off = foff;
            ov_meta_size = fsz;
            ov_end = (img_size(fd) + 0xF) & ~0xFull;
        }
        uint64_t rel = ov_end - rom_data_off, size = raw ? yaz0_size(raw) : (uint64_t)sb.st_size;
        {   // (#703: a mod of 4 files crashed the game at boot, the log said only "4 romfs files replaced" - each one named,
            //  with the game's size: a file bigger than the game's may outgrow its ResourceSizeTable entry)
            uint64_t was;
            memcpy(&was, fmeta + rom_files[i].meta + 0x10, 8);
            static int nlog;
            if (nlog++ < 40)
                LOG("[fs] mods: %s replaced (%llu bytes, the game's %llu%s)\n", rom_files[i].path, (unsigned long long)size,
                    (unsigned long long)was, size > was ? ": bigger" : "");
        }
        memcpy(ov_meta + rom_files[i].meta + 8, &rel, 8);
        memcpy(ov_meta + rom_files[i].meta + 0x10, &size, 8);
        if (ov_n == ov_cap) { ov_cap = ov_cap ? ov_cap * 2 : 256; ov = realloc(ov, sizeof *ov * ov_cap); }
        ov[ov_n].start = ov_end;
        ov[ov_n].size = size;
        ov[ov_n].path = strdup(host);
        ov[ov_n].fd = -1;
        ov[ov_n].mem = NULL;
        ov[ov_n].raw = raw;
        ov_n++;
        ov_end = (ov_end + size + 0xF) & ~0xFull;
    }
    if (ov_n) LOG("[fs] mods: %d romfs files replaced\n", ov_n);
    if (ov_meta) { patches[npatches++] = (Patch){ov_meta_off, ov_meta_size, ov_meta}; }
    uint64_t t_mods = plat_now_ns();
    add_new_files(fd, h, dmeta, dsz, fsz);
    uint64_t t_added = plat_now_ns();
    bool in_order = !rom_index_old();  // (already by offset - as the game's own table may be - no sort needed)
    for (int i = 1; in_order && i < rom_nfiles; i++) in_order = rom_files[i - 1].off <= rom_files[i].off;
    if (!in_order) qsort(rom_files, rom_nfiles, sizeof *rom_files, rom_cmp);
    free(dmeta);
    free(fmeta);
    LOG("[fs] %s index: %d files in %.1f ms (paths %.1f, mods %.1f, added files %.1f, sort %.1f; %.1f MB of paths, %s; "
        "heap %+.1f MB)\n", R->dlc ? "the DLC's romfs" : "romfs", rom_nfiles, (plat_now_ns() - t0) / 1e6, (t_paths - t0) / 1e6,
        (t_mods - t_paths) / 1e6, (t_added - t_mods) / 1e6, (plat_now_ns() - t_added) / 1e6, path_bytes / 1e6,
        R->arena_paths_ ? "in 1 MB blocks" : "a malloc each, as before", ((double)fs_heap_used() - (double)heap0) / 1e6);
    mods_select_dlc(false);
    if (!R->dlc) audio_group_prepare(fd);
}

// Virtual RomFS image read: original bytes, with the patched file table and appended replacement files.
static ssize_t romfs_read_base(int fd, uint8_t *dst, uint64_t size, uint64_t off) {
    if (!ov_n) return img_pread(fd, dst, size, (off_t)off);
    uint64_t done = 0;
    while (done < size) {
        uint64_t o = off + done, n = size - done;
        if (o >= ov[0].start) {  // appended region
            int i = romfs_overlay_at(ov, ov_n, o);
            if (i < 0) { memset(dst + done, 0, n); done += n; break; }
            uint64_t in = o - ov[i].start, avail = ((ov[i].size + 0xF) & ~0xFull) - in;
            if (n > avail) n = avail;
            ssize_t r;
            if (ov[i].mem) {  // in-memory blob (the extended file table)
                r = in < ov[i].size ? (ssize_t)(n < ov[i].size - in ? n : ov[i].size - in) : 0;
                memcpy(dst + done, ov[i].mem + in, (size_t)r);
            } else {
                int ofd = __atomic_load_n(&ov[i].fd, __ATOMIC_ACQUIRE);
                if (ofd < 0) {
                    int nfd = open(ov[i].path, O_RDONLY);
                    if (nfd >= 0) {
                        int expected = -1;
                        if (__atomic_compare_exchange_n(&ov[i].fd, &expected, nfd, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                            ofd = nfd;
                        else { close(nfd); ofd = expected; }
                    }
                }
                if (ov[i].raw) r = ofd >= 0 && in < ov[i].size ? yaz0_read(ofd, ov[i].raw, dst + done, n, in) : 0;
                else r = ofd >= 0 && in < ov[i].size ? pread_guest(ofd, dst + done, n < ov[i].size - in ? n : ov[i].size - in, in) : 0;
            }
            if (r < 0) r = 0;
            if ((uint64_t)r < n) memset(dst + done + r, 0, n - r);
        } else {
            if (o + n > ov[0].start) n = ov[0].start - o;
            ssize_t r = img_pread(fd, dst + done, n, (off_t)o);
            if (r < 0) r = 0;
            if ((uint64_t)r < n) memset(dst + done + r, 0, n - r);
            // overlay the patched tables (file meta, and with added files: header, dir meta, file hash)
            for (int k = 0; k < npatches; k++) {
                uint64_t a = o > patches[k].off ? o : patches[k].off;
                uint64_t b = o + n < patches[k].off + patches[k].size ? o + n : patches[k].off + patches[k].size;
                if (a < b) memcpy(dst + done + (a - o), patches[k].data + (a - patches[k].off), b - a);
            }
        }
        done += n;
    }
    return (ssize_t)done;
}

static ssize_t romfs_read(int fd, uint8_t *dst, uint64_t size, uint64_t off) {
    ssize_t n = romfs_read_base(fd, dst, size, off);
    const Patch *patch = &R->audio_groups;
    if (n > 0 && patch->data) {
        uint64_t start = off > patch->off ? off : patch->off;
        uint64_t end = off + (uint64_t)n < patch->off + patch->size ? off + (uint64_t)n : patch->off + patch->size;
        if (start < end) memcpy(dst + (start - off), patch->data + (start - patch->off), end - start);
    }
    return n;
}

// Path of the RomFS file containing image offset `off` (NULL if none).
const char *romfs_file_at(uint64_t off) {
    int lo = 0, hi = rom_nfiles - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (off < rom_files[mid].off) hi = mid - 1;
        else if (off >= rom_files[mid].off + rom_files[mid].size) lo = mid + 1;
        else return rom_files[mid].path;
    }
    return NULL;
}

// A file of the game's RomFS (its path as the index has it: "UI/StockItem/Weapon_Sword_070.sbitemico"), whole, in a
// malloc'd buffer - mods included. For the app's own use (ui/touch_controls.mm: the touch controls' item icons). NULL
// until the game has opened its RomFS, or when the path isn't there; why (may be NULL) says which: FS_ROMFS_NOT_READY
// (not open yet, or being indexed or dropped right now: try again later), FS_ROMFS_ABSENT (not in this mount),
// FS_ROMFS_IO (the read failed).
enum { FS_ROMFS_OK, FS_ROMFS_NOT_READY, FS_ROMFS_ABSENT, FS_ROMFS_IO };
// The index of a file by path, for the app's reads: the UI/StockItem/ files (the item icons) by binary search in a
// list of their own made at the first one (the index itself stays in offset order, the game's reads need it so);
// any other path, walked (-1: not there)
static int icon_path_cmp(const void *a, const void *b) {
    return strcmp(rom_files[*(const int *)a].path, rom_files[*(const int *)b].path);
}
static int rom_find_ui(const char *path) {
    static const char prefix[] = "UI/StockItem/";
    if (strncmp(path, prefix, sizeof prefix - 1)) {
        for (int i = 0; i < rom_nfiles; i++)
            if (!strcmp(rom_files[i].path, path)) return i;
        return -1;
    }
    if (!R->icon_idx_) {
        uint64_t t0 = plat_now_ns();
        int n = 0, cap = 1024;
        int *idx = malloc(sizeof *idx * cap);
        for (int i = 0; idx && i < rom_nfiles; i++) {
            if (strncmp(rom_files[i].path, prefix, sizeof prefix - 1)) continue;
            if (n == cap) { int *t = realloc(idx, sizeof *idx * (cap *= 2)); if (!t) { free(idx); idx = NULL; break; } idx = t; }
            idx[n++] = i;
        }
        if (!idx) return -1;
        qsort(idx, n, sizeof *idx, icon_path_cmp);
        R->icon_idx_ = idx, R->nicon_idx_ = n;
        LOG("[fs] the UI's icon index: %d files in %.1f ms\n", n, (plat_now_ns() - t0) / 1e6);
    }
    int lo = 0, hi = R->nicon_idx_ - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2, c = strcmp(rom_files[R->icon_idx_[mid]].path, path);
        if (!c) return R->icon_idx_[mid];
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}
uint8_t *fs_romfs_read_ex(const char *path, size_t *size, int *why) {
    int dummy;
    if (!why) why = &dummy;
    *why = FS_ROMFS_NOT_READY;
    if (pthread_mutex_trylock(&rom_ui_lock)) return NULL;  // (the game's thread is on the index: not now)
    if (romfs_fd == -1 || !rom_gen) { pthread_mutex_unlock(&rom_ui_lock); return NULL; }
    RomImage *was = R;
    R = &img_game;
    uint8_t *out = NULL;
    *why = FS_ROMFS_ABSENT;
    int i = rom_find_ui(path);
    if (i >= 0) {
        out = malloc(rom_files[i].size ? rom_files[i].size : 1);
        if (!out || romfs_read(romfs_fd, out, rom_files[i].size, rom_files[i].off) != (ssize_t)rom_files[i].size)
            free(out), out = NULL, *why = FS_ROMFS_IO;
        else *size = rom_files[i].size, *why = FS_ROMFS_OK;
    }
    R = was;
    pthread_mutex_unlock(&rom_ui_lock);
    return out;
}
uint8_t *fs_romfs_read(const char *path, size_t *size) { return fs_romfs_read_ex(path, size, NULL); }

// The game's RomFS mount the reads above come from: 0 before the first, then a new number each time it is indexed
uint32_t fs_romfs_generation(void) { return __atomic_load_n(&rom_gen, __ATOMIC_ACQUIRE); }

// A file of the game's own RomFS (no mods, no overlay), whole, malloc'd: from the player's files themselves, so from any
// thread, with the game running or not (coop_session.c: the save's format, read once). NULL: not there.
typedef struct { const char *path; uint64_t off, size; bool found; } RomFind;
static void rom_find_one(void *ud, const char *path, uint64_t off, uint64_t size) {
    RomFind *f = ud;
    if (!strcmp(path, f->path)) f->off = off, f->size = size, f->found = true;
}
uint8_t *fs_romfs_original(const char *path, size_t *size) {
    char p[1300], why[256];
    struct stat sb;
    bool link = g_romfs_link != NULL, link_dir = link && stat(g_romfs_link, &sb) == 0 && S_ISDIR(sb.st_mode);
    RomFind f = {.path = path};
    if (link_dir) snprintf(p, sizeof p, "%s/%s", g_romfs_link, path);  // (the player's own romfs/ folder, in place)
    else if (link) snprintf(p, sizeof p, "%s", g_romfs_link);
    else snprintf(p, sizeof p, "%s.bin", g_romfs_dir ? g_romfs_dir : "extracted/romfs");
    int fd = open(p, O_RDONLY);
    if (fd < 0) return NULL;
    uint8_t *d = NULL;
    if (link_dir) f.found = fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode), f.size = (uint64_t)sb.st_size;
    else if (!romfs_image_files(fd, rom_find_one, &f, why, sizeof why)) f.found = false;
    if (f.found && f.size < (1u << 30) && (d = malloc(f.size ? f.size : 1)))
        for (uint64_t got = 0; got < f.size;) {
            ssize_t k = pread(fd, d + got, f.size - got, (off_t)(f.off + got));
            if (k <= 0) { free(d), d = NULL; break; }
            got += (uint64_t)k;
        }
    close(fd);
    if (d) *size = f.size;
    return d;
}

// ------------------------------------------------------------------ IStorage (raw RomFS image)
typedef struct { int fd; uint64_t size; bool plain; RomImage *img; } Storage;  // plain: no mod overlay; img: the game's or the DLC's

static void storage(Service *s, IpcReq *req, IpcResp *resp) {
    Storage *st = s->state;
    if (st->img) R = st->img;  // (this thread's image: the reads and GetSize below)
    switch (req->cmd) {
    case 0: {  // Read(offset, size) -> B buffer
        uint64_t off = IN(uint64_t, 0), size = IN(uint64_t, 8);
        IpcBuf *b = out_buf(req, 0);
        if (!b) { resp->result = MAKE_RESULT(2, 6001); break; }
        if (size > b->size) size = b->size;
        plat_write_prepare(b->addr, size);  // (pread into pages write tracking made read-only: EFAULT)
        uint64_t bench_read_t = bench_clock();
        ssize_t n = st->plain ? pread_guest(st->fd, (uint8_t *)(uintptr_t)b->addr, size, off)
                              : romfs_read(st->fd, (uint8_t *)(uintptr_t)b->addr, size, off);
        bench_io_done(BP_FILE_NS, BP_FILE_BYTES, bench_read_t, n > 0 ? (uint64_t)n : 0);
        if (n < 0) LOG("[fs] storage read failed at %llx: %s\n", off, strerror(errno));
        if (st->plain || R->dlc) break;
        {
            const char *path = romfs_file_at(off);
            static const char *last;
            if (path && path != last) {
                last = path;
                if (getenv("LARECOMP_LOG_FILES")) LOG("[fs] read %s\n", path);
            }
        }
        static uint64_t reads, bytes;
        reads++;
        bytes += size;
        if ((reads & (reads - 1)) == 0) LOG("[fs] romfs reads: %llu (%llu KB)\n", reads, bytes >> 10);
        break;
    }
    case 4: OUT(uint64_t, 0) = ov_n && !st->plain ? ov_end : st->size; resp_size(resp, 8); break;  // GetSize
    default: LOG("[fs] IStorage cmd %u (ok)\n", req->cmd);
    }
}

static Service *open_romfs_storage(void) {
    struct stat lst;
    bool link_file = g_romfs_link && stat(g_romfs_link, &lst) == 0 && S_ISREG(lst.st_mode);  // (their own romfs.bin)
    if (romfs_fd == -1 && g_romfs_link && !link_file) {  // the player's own romfs/ folder, in place
        if (!romfs_virt) {
            uint64_t t0 = plat_now_ns();
            char why[256];
            romfs_virt = romfs_virtual_open(g_romfs_link, why, sizeof why);
            if (!romfs_virt)
                FATAL("The game files folder can't be read: %s. If it was moved or deleted, set up the game files again "
                      "(Settings > Files > Set up game files).\n", why);
            LOG("[fs] game data from %s in place: %.1f GB, its index made in %llu ms\n", g_romfs_link,
                romfs_virtual_size(romfs_virt) / 1e9, (unsigned long long)((plat_now_ns() - t0) / 1000000));
        }
        pthread_mutex_lock(&rom_ui_lock);
        romfs_fd = VIRT_FD;
        R = &img_game;
        rom_index(romfs_fd);
        __atomic_store_n(&rom_gen, ++rom_gens, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&rom_ui_lock);
    }
    if (romfs_fd == -1) {  // (not VIRT_FD)
        char path[1024];
        if (link_file) snprintf(path, sizeof path, "%s", g_romfs_link);  // the player's romfs.bin, in place
        else snprintf(path, sizeof path, "%s.bin", g_romfs_dir);  // extracted/romfs.bin
        romfs_fd = open(path, O_RDONLY);
        if (link_file) LOG("[fs] game data from %s in place\n", path);
        if (romfs_fd < 0) FATAL("cannot open %s (set up the game files on the start screen)\n", path);
        char why[128];
        if (!romfs_image_ok(path, why, sizeof why))  // (else the game's SDK aborts on it with an svcBreak, nothing said)
            FATAL("The game data (romfs.bin) is incomplete or damaged: %s. Set up the game files again (Settings > Files > "
                  "Set up game files), or copy romfs.bin again whole.\n", why);
        R = &img_game;
        pthread_mutex_lock(&rom_ui_lock);
        rom_index(romfs_fd);
        __atomic_store_n(&rom_gen, ++rom_gens, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&rom_ui_lock);
    }
    Storage *st = calloc(1, sizeof *st);
    st->fd = romfs_fd;
    st->img = &img_game;
    st->size = img_size(romfs_fd);
    return service_new("IStorage(romfs)", storage, st);
}

// ------------------------------------------------------------------ the DLC (add-on content)
// The Expansion Pass's data: the RomFS of its first add-on content (01007EF00011F001, the Master Trials - the
// Champions' Ballad's own is only its unlock), one image for 1.6.0, 1.8.2 and 1.9.0 alike: <1.0.0's data root>/dlc/aoc.bin
// (LARECOMP_AOC_IMAGE=<path> for tests). The game mounts it as aoc: (nn::fs::MountAddOnContent ->
// OpenDataStorageByDataId) once aoc:u lists both packs (services/misc.c).
#define AOC_DATA_ID 0x01007EF00011F001ull
static const char *aoc_path(void) {
    static char path[1100];
    const char *e = getenv("LARECOMP_AOC_IMAGE");
    char root[1024];
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else if (rt_version_root(100, root, sizeof root)) snprintf(path, sizeof path, "%s/dlc/aoc.bin", root);
    else return NULL;
    struct stat sb;
    return !stat(path, &sb) ? path : NULL;
}

// The DLC's image checked as the main romfs.bin is (its header against its size): a copy that stopped early kept its
// header, and listing the DLC's packs anyway had the game's SDK abort 1 s after OpenDataStorageByDataId failed (#472,
// aoc.bin with 0.00 of its 1.39 GB). Remembered per size and time, as the launcher asks every frame.
static bool aoc_state(const char **path, char *why, size_t why_size) {
    static char seen[1100], reason[128];
    static off_t seen_size = -1;
    static time_t seen_time;
    static bool ok;
    const char *p = aoc_path();
    struct stat sb;
    if (!p || stat(p, &sb)) return false;
    if (strcmp(seen, p) || seen_size != sb.st_size || seen_time != sb.st_mtime) {
        snprintf(seen, sizeof seen, "%s", p);
        seen_size = sb.st_size, seen_time = sb.st_mtime;
        reason[0] = 0;
        ok = romfs_image_ok(p, reason, sizeof reason);
        if (!ok) LOG("[fs] the DLC's data (%s) is incomplete or damaged: %s\n", p, reason);
    }
    *path = p;
    if (why && why_size) snprintf(why, why_size, "%s", reason);
    return ok;
}

const char *fs_aoc_image(void) {  // NULL when not set up, or damaged (fs_aoc_damaged)
    const char *p;
    return aoc_state(&p, NULL, 0) ? p : NULL;
}

// A DLC file there that can't be used: why (for the launcher, which says so and offers Install/Remove).
bool fs_aoc_damaged(char *why, size_t why_size) {
    const char *p;
    return aoc_path() && !aoc_state(&p, why, why_size);
}

static Service *open_aoc_storage(void) {
    const char *path = fs_aoc_image();
    int fd = aoc_fd;
    if (fd < 0 && path) {
        char why[128];
        if (!romfs_image_ok(path, why, sizeof why)) {
            LOG("[fs] the DLC's data (%s) is incomplete or damaged: %s\n", path, why);
            return NULL;
        }
        fd = aoc_fd = open(path, O_RDONLY);
        if (fd >= 0) {
            LOG("[fs] the DLC's data: %s\n", path);
            RomImage *was = R;
            R = &img_dlc;
            rom_index(fd);  // (its mods: the folders named for its title)
            R = was;
        }
    }
    if (fd < 0) return NULL;
    Storage *st = calloc(1, sizeof *st);
    st->fd = fd;
    st->img = &img_dlc;
    st->size = img_size(fd);
    return service_new("IStorage(aoc)", storage, st);
}

// ------------------------------------------------------------------ host-directory filesystem
// sj: a save's recovery journal (save_journal.h): before the game changes something for the first time since the last
// Commit, what is needed to put it back is kept; Commit syncs the files and drops it; a mount finishes an unfinished one.
typedef struct { char root[1024]; bool save; SaveJournal *sj; } HostFs;  // save: a save data's (not the SD card's)
typedef struct { int fd; char path[1100]; bool save; SaveJournal *sj; uint32_t jepoch; } HostFile;
// (under save_mutex) a file's first change in a commit window: its content goes into the journal
static void save_journal_file(HostFile *f) {
    if (!f->sj || f->jepoch == sj_epoch(f->sj)) return;
    sj_before_write(f->sj, f->path);
    f->jepoch = sj_epoch(f->sj);
}

// A save being written: the game's changes to a save since its last Commit (0: none). The app in the background holds
// the game at its next present only once that save is committed (nvn/objects.c nvn_background), so Android killing
// the app in the background doesn't cut a save in half. A save not committed within 20 s doesn't hold it up longer.
static uint64_t save_dirty_ns;  // (__atomic_*)
// How many times the game has read a save's game_data.sav: a save load (the co-op's shared progress, coop_share.inc)
static uint32_t save_loads;  // (__atomic_*)
uint32_t fs_save_loads(void) { return __atomic_load_n(&save_loads, __ATOMIC_RELAXED); }
// Co-op sessions (coop_session.c reads the save): every change of a save and its Commit happen under save_mutex; which
// slot's game_data.sav the game read or wrote last, and the Commits that had one.
static pthread_mutex_t save_mutex = PTHREAD_MUTEX_INITIALIZER;
static int save_slot = -1;         // (__atomic_*)
static bool save_game_written;     // (save_mutex) since the last Commit
static uint32_t save_commits;      // (save_mutex)
static uint64_t save_commit_ns;    // (save_mutex)
static bool save_game_path(const char *p) {  // <root>/<slot>/game_data.sav: the slot is noted
    size_t n = strlen(p);
    if (n < 16 || strcmp(p + n - 14, "/game_data.sav")) return false;
    if (p[n - 16] == '/' && p[n - 15] >= '0' && p[n - 15] <= '9') __atomic_store_n(&save_slot, p[n - 15] - '0', __ATOMIC_RELAXED);
    return true;
}
bool fs_save_pending(void);
int fs_save_slot(void) { return __atomic_load_n(&save_slot, __ATOMIC_RELAXED); }
bool fs_save_lock(void) {
    pthread_mutex_lock(&save_mutex);
    if (!fs_save_pending()) return true;
    pthread_mutex_unlock(&save_mutex);
    return false;
}
void fs_save_unlock(void) { pthread_mutex_unlock(&save_mutex); }
static void fs_save_reset(void) {  // (a reboot: no game thread writes any more; what wasn't committed isn't waited for)
    pthread_mutex_lock(&save_mutex);
    __atomic_store_n(&save_slot, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&save_dirty_ns, 0, __ATOMIC_RELAXED);
    save_game_written = false;
    pthread_mutex_unlock(&save_mutex);
}
RT_ON_RESET(fs_save_on_reset) { fs_save_reset(); sj_abandon_all(); }  // (a save cut short is undone at the next mount)
uint32_t fs_save_commits(uint64_t *ns) {
    pthread_mutex_lock(&save_mutex);
    uint32_t n = save_commits;
    if (ns) *ns = save_commit_ns;
    pthread_mutex_unlock(&save_mutex);
    return n;
}
static void save_read(const HostFile *f, int64_t off, int64_t size) {
    if (!f->save || off || !save_game_path(f->path)) return;
    LOG("[save] the game reads %s, %lld bytes (load %u)\n", f->path, (long long)size, __atomic_add_fetch(&save_loads, 1, __ATOMIC_RELAXED));
}
static void save_dirty(bool save) { if (save) __atomic_store_n(&save_dirty_ns, plat_now_ns() | 1, __ATOMIC_RELAXED); }
bool fs_save_pending(void) {
    uint64_t t = __atomic_load_n(&save_dirty_ns, __ATOMIC_RELAXED);
    return t && plat_now_ns() - t < 20000000000ull;
}
typedef struct { DIR *d; char path[1024]; int mode; } HostDir;

static const char *in_path(IpcReq *req, int i) {
    if (i < req->nx) return (const char *)(uintptr_t)req->x[i].addr;
    if (i < req->na) return (const char *)(uintptr_t)req->a[i].addr;
    return "";
}

static void host_path(HostFs *fs, const char *p, char *out, size_t n) {
    snprintf(out, n, "%s%s%s", fs->root, p[0] == '/' ? "" : "/", p);
}

static uint32_t errno_result(void) {
    if (errno == ENOENT || errno == ENOTDIR) return FS_PATH_NOT_FOUND;
    if (errno == EEXIST) return FS_PATH_EXISTS;
    if (errno == ENOTEMPTY) return FS_NOT_EMPTY;
    return MAKE_RESULT(2, 4000);
}

static void file(Service *s, IpcReq *req, IpcResp *resp) {
    HostFile *f = s->state;
    switch (req->cmd) {
    case 0: {  // Read(option, offset, size) -> B
        int64_t off = IN(int64_t, 8), size = IN(int64_t, 16);
        IpcBuf *b = out_buf(req, 0);
        if ((uint64_t)size > b->size) size = (int64_t)b->size;
        plat_write_prepare(b->addr, size);
        uint64_t bench_read_t = bench_clock();
        ssize_t n = pread_guest(f->fd, (void *)(uintptr_t)b->addr, (size_t)size, (uint64_t)off);
        bench_io_done(BP_FILE_NS, BP_FILE_BYTES, bench_read_t, n > 0 ? (uint64_t)n : 0);
        save_read(f, off, size);
        if (strstr(f->path, "savedata")) {
            LOG("[save] read %s off %lld size %lld -> guest %llx\n", f->path, (long long)off, (long long)size, (unsigned long long)b->addr);
        }
        OUT(int64_t, 0) = n < 0 ? 0 : n;
        resp_size(resp, 8);
        break;
    }
    case 1: {  // Write(option, offset, size) <- A
        int64_t off = IN(int64_t, 8), size = IN(int64_t, 16);
        IpcBuf *a = in_buf(req, 0);
        if (strstr(f->path, "savedata"))
            LOG("[save] write %s off %lld size %lld <- guest %llx\n", f->path, (long long)off, (long long)size, (unsigned long long)a->addr);
        if (f->save) pthread_mutex_lock(&save_mutex);
        save_dirty(f->save);
        save_journal_file(f);
        if (f->save && save_game_path(f->path)) save_game_written = true;
        if (pwrite(f->fd, (void *)(uintptr_t)a->addr, (size_t)size, off) < 0) resp->result = errno_result();
        if (f->save) pthread_mutex_unlock(&save_mutex);
        break;
    }
    case 2: fsync(f->fd); break;
    case 3:
        if (f->save) pthread_mutex_lock(&save_mutex);
        save_dirty(f->save);
        save_journal_file(f);
        if (ftruncate(f->fd, IN(int64_t, 0))) resp->result = errno_result();
        if (f->save) pthread_mutex_unlock(&save_mutex);
        break;
    case 4: {
        struct stat sb;
        fstat(f->fd, &sb);
        OUT(int64_t, 0) = sb.st_size;
        resp_size(resp, 8);
        break;
    }
    default: LOG("[fs] IFile cmd %u (ok)\n", req->cmd);
    }
}

static void directory(Service *s, IpcReq *req, IpcResp *resp) {
    HostDir *d = s->state;
    switch (req->cmd) {
    case 0: {  // Read -> B buffer of 0x310-byte entries
        IpcBuf *b = out_buf(req, 0);
        uint8_t *out = (uint8_t *)(uintptr_t)b->addr;
        int64_t max = (int64_t)(b->size / 0x310), n = 0;
        struct dirent *e;
        while (n < max && (e = readdir(d->d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
#ifdef _WIN32  // no d_type
            char full[2048];
            struct stat es;
            snprintf(full, sizeof full, "%s/%s", d->path, e->d_name);
            bool isdir = !stat(full, &es) && S_ISDIR(es.st_mode);
#else
            bool isdir = e->d_type == DT_DIR;
#endif
            if ((isdir && !(d->mode & 1)) || (!isdir && !(d->mode & 2))) continue;
            uint8_t *ent = out + n * 0x310;
            memset(ent, 0, 0x310);
            strncpy((char *)ent, e->d_name, 0x300);
            ent[0x304] = isdir ? 0 : 1;
            if (!isdir) {
                char p[2048];
                struct stat sb;
                snprintf(p, sizeof p, "%s/%s", d->path, e->d_name);
                if (!stat(p, &sb)) *(int64_t *)(ent + 0x308) = sb.st_size;
            }
            n++;
        }
        OUT(int64_t, 0) = n;
        resp_size(resp, 8);
        break;
    }
    case 1: {  // GetEntryCount
        long pos = telldir(d->d);
        rewinddir(d->d);
        int64_t n = 0;
        struct dirent *e;
        while ((e = readdir(d->d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
        seekdir(d->d, pos);
        OUT(int64_t, 0) = n;
        resp_size(resp, 8);
        break;
    }
    }
}

static int rm_rf(const char *p, bool keep_root) {
    DIR *d = opendir(p);
    if (!d) return unlink(p);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[2048];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        rm_rf(c, false);
    }
    closedir(d);
    return keep_root ? 0 : rmdir(p);
}

static void filesystem(Service *s, IpcReq *req, IpcResp *resp) {
    HostFs *fs = s->state;
    char p[2048], p2[2048];
    host_path(fs, in_path(req, 0), p, sizeof p);
    bool changes = fs->save && (req->cmd <= 6 || req->cmd == 13);  // (create, delete, rename, clean: the save changes)
    bool locked = changes || (fs->save && req->cmd == 10);
    if (locked) pthread_mutex_lock(&save_mutex);
    save_dirty(changes);
    if (changes && fs->sj) {  // (before it happens: what is there now is kept)
        host_path(fs, in_path(req, 1), p2, sizeof p2);
        switch (req->cmd) {
        case 0: case 2: sj_before_create(fs->sj, p); break;
        case 1: case 3: case 4: case 13: sj_before_remove(fs->sj, p); break;
        case 5: case 6: sj_before_rename(fs->sj, p, p2); break;
        }
    }
    switch (req->cmd) {
    case 0: {  // CreateFile(option, size)
        int fd = open(p, O_CREAT | O_EXCL | O_RDWR, 0644);
        if (fd < 0) { resp->result = errno_result(); break; }
        if (ftruncate(fd, IN(int64_t, 8))) resp->result = errno_result();
        close(fd);
        break;
    }
    case 1: if (unlink(p)) resp->result = errno_result(); break;
    case 2: if (mkdir(p, 0755)) resp->result = errno_result(); break;
    case 3: if (rmdir(p)) resp->result = errno_result(); break;
    case 4: if (rm_rf(p, false)) resp->result = errno_result(); break;
    case 5: case 6:
        host_path(fs, in_path(req, 1), p2, sizeof p2);
        if (rename(p, p2)) resp->result = errno_result();
        break;
    case 7: {  // GetEntryType
        struct stat sb;
        if (stat(p, &sb)) { resp->result = FS_PATH_NOT_FOUND; break; }
        OUT(uint32_t, 0) = S_ISDIR(sb.st_mode) ? 0 : 1;
        resp_size(resp, 4);
        break;
    }
    case 8: {  // OpenFile(mode)
        uint32_t mode = IN(uint32_t, 0);
        int fd = open(p, (mode & 2) ? O_RDWR : O_RDONLY);
        if (fd < 0) { resp->result = errno_result(); break; }
        HostFile *f = calloc(1, sizeof *f);
        f->fd = fd;
        f->save = fs->save;
        f->sj = fs->sj;
        strlcpy(f->path, p, sizeof f->path);
        ipc_return_object(resp, service_new("IFile", file, f));
        break;
    }
    case 9: {  // OpenDirectory(mode)
        DIR *d = opendir(p);
        if (!d) { resp->result = errno_result(); break; }
        HostDir *hd = calloc(1, sizeof *hd);
        hd->d = d;
        hd->mode = (int)IN(uint32_t, 0);
        snprintf(hd->path, sizeof hd->path, "%s", p);
        ipc_return_object(resp, service_new("IDirectory", directory, hd));
        break;
    }
    case 10:  // Commit
        if (!fs->save) break;
        if (fs->sj && !sj_commit(fs->sj)) LOG("[save] Commit: the journal couldn't be dropped (the save itself is written)\n");
        __atomic_store_n(&save_dirty_ns, 0, __ATOMIC_RELAXED);
        if (save_game_written) save_game_written = false, save_commits++, save_commit_ns = plat_now_ns();
        break;
    case 11: case 12: OUT(int64_t, 0) = 0x40000000; resp_size(resp, 8); break;
    case 13: rm_rf(p, true); break;
    case 14: memset(resp->data, 0, 0x20); resp_size(resp, 0x20); break;
    default: LOG("[fs] IFileSystem cmd %u (ok)\n", req->cmd);
    }
    if (locked) pthread_mutex_unlock(&save_mutex);
    // (failures logged: newer SDKs abort on a result they don't expect - v1.6.0's SDK 7.3.2 in its save thread)
    if (resp->result) LOG("[fs] IFileSystem cmd %u %s: result %#x\n", req->cmd, p, resp->result);
}

// A copy of folder src at dst (made by this process, so its files are this app's: on Android, files adb copied belong
// to the shell user, and the game couldn't open them for writing - result 2/4000)
void copy_tree(const char *src, const char *dst) {
    DIR *d = opendir(src);
    if (!d) return;
    mkdir(dst, 0755);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[2048], b[2048];
        snprintf(a, sizeof a, "%s/%s", src, e->d_name);
        snprintf(b, sizeof b, "%s/%s", dst, e->d_name);
        struct stat sb;
        if (stat(a, &sb)) continue;
        if (S_ISDIR(sb.st_mode)) { copy_tree(a, b); continue; }
        int in = open(a, O_RDONLY), out = in < 0 ? -1 : open(b, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        char buf[65536];
        ssize_t n;
        while (out >= 0 && (n = read(in, buf, sizeof buf)) > 0) if (write(out, buf, (size_t)n) != n) break;
        if (in >= 0) close(in);
        if (out >= 0) close(out);
    }
    closedir(d);
}

// The save's files this app can't use: another app put them there (a file manager with root, a save editor: issue #77,
// 2026-10-28) and they keep its owner, so open() fails with EACCES and the game stops with svcBreak. Counts the ones
// this app can't read (the first's path in unreadable) and those it reads but can't write.
static void save_access(const char *p, int *bad, int *unread, char *unreadable, size_t n) {
    DIR *d = opendir(p);
    if (!d) {
        if (access(p, R_OK)) { if (!(*unread)++) snprintf(unreadable, n, "%s", p); }
        else if (access(p, W_OK)) (*bad)++;
        return;
    }
    if (access(p, R_OK | W_OK | X_OK)) (*bad)++;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[2048];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        save_access(c, bad, unread, unreadable, n);
    }
    closedir(d);
}

// A save with files of another owner becomes this app's own: a copy made here in its place, the one before kept beside
// it as <save>.before-own[-n]. Files it can't even read: a message saying what to do instead of the game's svcBreak.
static void own_save(const char *root) {
    int bad = 0, unread = 0;
    char unreadable[2048] = "";
    save_access(root, &bad, &unread, unreadable, sizeof unreadable);
    if (unread)
        FATAL("The game's save has %d file%s another app put there, which this app can't read (%s). Use Settings > Files > "
              "Import saves to bring a save in: the folder there now is kept beside it.\n", unread, unread == 1 ? "" : "s",
              unreadable);
    if (!bad) return;
    char tmp[1100], keep[1100];
    struct stat sb;
    snprintf(tmp, sizeof tmp, "%s.owning", root);
    rm_rf(tmp, false);
    copy_tree(root, tmp);
    snprintf(keep, sizeof keep, "%s.before-own", root);
    for (int n = 2; !stat(keep, &sb) && n < 100; n++) snprintf(keep, sizeof keep, "%s.before-own-%d", root, n);
    if (rename(root, keep) || rename(tmp, root))
        FATAL("The game's save has files another app put there, which this app can't write, and it couldn't make its own "
              "copy (errno %d). Use Settings > Files > Import saves to bring the save in.\n", errno);
    LOG("[fs] save %s: %d files or folders of another owner, now a copy of this app's (the one before: %s)\n", root, bad, keep);
}

static Service *open_host_fs(const char *sub) {
    HostFs *fs = calloc(1, sizeof *fs);
    if (getenv("LARECOMP_SAVE_DIR")) g_save_dir = getenv("LARECOMP_SAVE_DIR");  // test runs use a scratch copy
    snprintf(fs->root, sizeof fs->root, "%s/%s", g_save_dir, sub);
    fs->save = strcmp(sub, "sdcard") != 0;
    const char *bench = fs->save ? benchmark_save_dir() : NULL;  // (Video > Benchmark: its own save, never the player's)
    if (bench) snprintf(fs->root, sizeof fs->root, "%s/%s", bench, sub);
    // Co-op: in another player's world the game plays the session's save, not the player's own (coop_session.c)
    const char *session = !bench && !strcmp(sub, "save_0") ? coop_session_save_dir() : NULL;
    if (session) {
        snprintf(fs->root, sizeof fs->root, "%s/%s", session, sub);
        LOG("[fs] co-op session: the game's save is %s\n", fs->root);
    }
    if (fs->save) {   // a save the game left in the middle of a change (killed, power lost before its Commit) is put back first
        fs->sj = sj_open(fs->root);
        pthread_mutex_lock(&save_mutex);
        sj_recover(fs->sj);
        pthread_mutex_unlock(&save_mutex);
    }
    if (!session && !bench) {   // LARECOMP_SAVE_SEED=<save folder>: a save that doesn't exist yet starts as a copy of that one's (another game
        // version's data root starting from the player's saves - android/run_v160.sh)
        const char *seed = getenv("LARECOMP_SAVE_SEED");
        struct stat sb;
        if (seed && *seed && stat(fs->root, &sb)) {
            char from[1200];
            snprintf(from, sizeof from, "%s/%s", seed, sub);
            mkdir(g_save_dir, 0755);
            copy_tree(from, fs->root);
            LOG("[fs] save %s started as a copy of %s\n", fs->root, from);
        }
    }
    if (!session && !bench) {   // LARECOMP_SAVE_REPLACE=<save folder>: this save becomes a copy of that one's, the one it was kept beside it as
        // <save>.before-replace[-n] (a test save made the player's own: adb can't write the app's folders on Android)
        // (once a run: the game opens its save again and again)
        static bool replaced;
        const char *from_dir = getenv("LARECOMP_SAVE_REPLACE");
        char from[1200], keep[1300];
        struct stat sb;
        snprintf(from, sizeof from, "%s/%s", from_dir ? from_dir : "", sub);
        if (from_dir && *from_dir && !replaced && !stat(from, &sb) && S_ISDIR(sb.st_mode)) {
            replaced = true;
            snprintf(keep, sizeof keep, "%s.before-replace", fs->root);
            for (int n = 2; !stat(keep, &sb) && n < 100; n++) snprintf(keep, sizeof keep, "%s.before-replace-%d", fs->root, n);
            if (stat(fs->root, &sb) || !rename(fs->root, keep)) {
                copy_tree(from, fs->root);
                LOG("[fs] save %s replaced by a copy of %s (the one before: %s)\n", fs->root, from, keep);
            } else {
                LOG("[fs] save %s not replaced: can't move it aside (errno %d)\n", fs->root, errno);
            }
        }
    }
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "%s", fs->root);
    for (char *q = cmd + 1; *q; q++)
        if (*q == '/') { *q = 0; mkdir(cmd, 0755); *q = '/'; }
    mkdir(cmd, 0755);
    own_save(fs->root);
    LOG("[fs] mounted host directory %s\n", fs->root);
    return service_new("IFileSystem", filesystem, fs);
}

// ------------------------------------------------------------------ fsp-srv
SERVICE("fsp-srv", fsp_srv) {
    (void)s;
    switch (req->cmd) {
    case 1: break;  // SetCurrentProcess
    case 18: ipc_return_object(resp, open_host_fs("sdcard")); break;
    case 22: break;  // CreateSaveDataFileSystem
    case 51: case 53: {  // OpenSaveDataFileSystem(space, attribute)
        uint8_t type = IN(uint8_t, 0x8 + 0x18);  // attribute.type
        char sub[64];
        snprintf(sub, sizeof sub, "save_%u", type);
        ipc_return_object(resp, open_host_fs(sub));
        break;
    }
    case 200: ipc_return_object(resp, open_romfs_storage()); break;  // OpenDataStorageByCurrentProcess
    case 202: {  // OpenDataStorageByDataId(storage id, data id): the DLC's data (system data archives: none)
        // (the Champions' Ballad's own data, 01007EF00011F002, is System/AocVersion.txt alone - the same file the Master
        // Trials' image holds: that image answers for both)
        uint64_t id = IN(uint64_t, 8);
        Service *aoc = id == AOC_DATA_ID || id == AOC_DATA_ID + 1 ? open_aoc_storage() : NULL;
        if (aoc) { ipc_return_object(resp, aoc); break; }
        LOG("[fs] OpenDataStorageByDataId %llx (not available)\n", IN(uint64_t, 8));
        resp->result = MAKE_RESULT(2, 1001);
        break;
    }
    case 203:  // OpenPatchDataStorageByCurrentProcess: no update installed (BOTW asks at boot) - TargetNotFound
        resp->result = MAKE_RESULT(2, 1002);
        break;
    case 1005: OUT(uint32_t, 0) = 0; resp_size(resp, 4); break;  // GetGlobalAccessLogMode
    case 1003: case 1004: case 1006: break;
    case 1011: memset(resp->data, 0, 0x10); resp_size(resp, 0x10); break;
    default: LOG("[fs] fsp-srv cmd %u (ok)\n", req->cmd);
    }
}
