// Recovery journal of a save folder: see save_journal.h.
#include "save_journal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define SJ_MKDIR(p) _mkdir(p)
#define SJ_O_BIN O_BINARY
#else
#define SJ_MKDIR(p) mkdir((p), 0755)
#define SJ_O_BIN 0
#endif

#define SJ_PATH 2048

// What a path was at the window's start: B = a file whose content is in data/, D = a folder that existed, N = made in the
// window (removed on rollback)
typedef struct { char kind; char *rel; } Entry;

struct SaveJournal {
    char root[1024];
    char jdir[1100], done[1110], manifest[1120];
    SaveJournal *next;
    bool active;
    int mfd;
    uint32_t epoch;
    Entry *e;
    size_t n, cap;
};

static pthread_mutex_t list_lock = PTHREAD_MUTEX_INITIALIZER;
static SaveJournal *list;

static void sj_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[save] journal: ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

// ------------------------------------------------------------------ files
static bool is_dir(const char *p) { struct stat sb; return !stat(p, &sb) && S_ISDIR(sb.st_mode); }
static bool exists(const char *p) { struct stat sb; return !stat(p, &sb); }

static void sync_path(const char *p) {  // (a file or a folder; a folder can't be opened this way on every host: ignored)
    int fd = open(p, O_RDONLY | SJ_O_BIN);
    if (fd < 0) return;
    fsync(fd);
    close(fd);
}
static void sync_parent(const char *p) {
    char d[SJ_PATH];
    snprintf(d, sizeof d, "%s", p);
    char *s = strrchr(d, '/');
    if (s && s != d) { *s = 0; sync_path(d); }
}

static void mkdir_p(const char *p) {
    char d[SJ_PATH];
    snprintf(d, sizeof d, "%s", p);
    for (char *q = d + 1; *q; q++)
        if (*q == '/') { *q = 0; SJ_MKDIR(d); *q = '/'; }
    SJ_MKDIR(d);
}
static void mkdir_parent(const char *p) {
    char d[SJ_PATH];
    snprintf(d, sizeof d, "%s", p);
    char *s = strrchr(d, '/');
    if (s && s != d) { *s = 0; mkdir_p(d); }
}

static void rm_all(const char *p) {
    DIR *d = opendir(p);
    if (!d) { unlink(p); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[SJ_PATH];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        rm_all(c);
    }
    closedir(d);
    rmdir(p);
}

// A copy of file src at dst, made durable (the destination's folder is made if needed)
static bool copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY | SJ_O_BIN);
    if (in < 0) return false;
    mkdir_parent(dst);
    int out = open(dst, O_CREAT | O_TRUNC | O_WRONLY | SJ_O_BIN, 0644);
    bool ok = out >= 0;
    static __thread char buf[65536];
    ssize_t n;
    while (ok && (n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n) ok = false;
    if (n < 0) ok = false;
    close(in);
    if (out >= 0) {
        if (ok && fsync(out)) ok = false;
        close(out);
    }
    return ok;
}

// ------------------------------------------------------------------ the journal
SaveJournal *sj_open(const char *root) {
    pthread_mutex_lock(&list_lock);
    SaveJournal *j;
    for (j = list; j; j = j->next)
        if (!strcmp(j->root, root)) break;
    if (!j) {
        j = calloc(1, sizeof *j);
        snprintf(j->root, sizeof j->root, "%s", root);
        snprintf(j->jdir, sizeof j->jdir, "%s.journal", j->root);
        snprintf(j->done, sizeof j->done, "%s.done", j->jdir);
        snprintf(j->manifest, sizeof j->manifest, "%s/manifest", j->jdir);
        j->mfd = -1;
        j->epoch = 1;
        j->next = list;
        list = j;
    }
    pthread_mutex_unlock(&list_lock);
    return j;
}
uint32_t sj_epoch(const SaveJournal *j) { return j->epoch; }
bool sj_active(const SaveJournal *j) { return j->active; }

// The path under the save folder, without a trailing slash ("" for the folder itself); false: not under it
static bool rel_of(const SaveJournal *j, const char *path, char *out, size_t size) {
    size_t n = strlen(j->root);
    if (strncmp(path, j->root, n) || (path[n] && path[n] != '/')) return false;
    path += n;
    while (*path == '/') path++;
    snprintf(out, size, "%s", path);
    size_t len = strlen(out);
    while (len && out[len - 1] == '/') out[--len] = 0;
    return true;
}
static void join(const SaveJournal *j, const char *rel, char *out, size_t size) {
    if (*rel) snprintf(out, size, "%s/%s", j->root, rel);
    else snprintf(out, size, "%s", j->root);
}

static void forget(SaveJournal *j) {
    for (size_t i = 0; i < j->n; i++) free(j->e[i].rel);
    free(j->e);
    j->e = NULL;
    j->n = j->cap = 0;
    if (j->mfd >= 0) close(j->mfd);
    j->mfd = -1;
    j->active = false;
    j->epoch++;
}

// The window's last step, shared by Commit and rollback: the journal's name changes (durably) and it is deleted
static bool drop(SaveJournal *j) {
    rm_all(j->done);
    if (rename(j->jdir, j->done)) { sj_log("can't rename %s: errno %d\n", j->jdir, errno); return false; }
    sync_parent(j->jdir);
    rm_all(j->done);
    return true;
}

static bool opened(SaveJournal *j) {  // (the journal folder and its manifest, made on the first change)
    if (j->active) return true;
    rm_all(j->done);
    rm_all(j->jdir);  // (never recovered: it would have been at the mount)
    char data[1200];
    snprintf(data, sizeof data, "%s/data", j->jdir);
    mkdir_parent(j->jdir);
    if (SJ_MKDIR(j->jdir) || SJ_MKDIR(data)) { sj_log("can't make %s: errno %d\n", j->jdir, errno); return false; }
    j->mfd = open(j->manifest, O_CREAT | O_TRUNC | O_WRONLY | O_APPEND | SJ_O_BIN, 0644);
    if (j->mfd < 0) { sj_log("can't make %s: errno %d\n", j->manifest, errno); return false; }
    fsync(j->mfd);
    sync_path(j->jdir);
    sync_parent(j->jdir);
    j->active = true;
    return true;
}

static bool known(const SaveJournal *j, const char *rel) {  // already in this window (or inside a folder made in it)
    for (size_t i = 0; i < j->n; i++) {
        size_t n = strlen(j->e[i].rel);
        if (!strcmp(j->e[i].rel, rel)) return true;
        if (j->e[i].kind == 'N' && !strncmp(j->e[i].rel, rel, n) && rel[n] == '/') return true;
    }
    return false;
}

// The entry is kept in memory and its line synced to the manifest: after this the change may be made
static bool record(SaveJournal *j, char kind, const char *rel) {
    if (strchr(rel, '\n')) { sj_log("a name with a line break: %s\n", rel); return false; }
    char line[SJ_PATH + 4];
    int len = snprintf(line, sizeof line, "%c %s\n", kind, rel);
    if (write(j->mfd, line, (size_t)len) != len || fsync(j->mfd)) { sj_log("can't write the manifest: errno %d\n", errno); return false; }
    if (j->n == j->cap) {
        j->cap = j->cap ? j->cap * 2 : 64;
        j->e = realloc(j->e, j->cap * sizeof *j->e);
    }
    j->e[j->n].kind = kind;
    j->e[j->n].rel = strdup(rel);
    j->n++;
    return true;
}

// What exists at rel (a file or a folder with everything in it) goes into the journal, but what is there already
static bool keep(SaveJournal *j, const char *rel) {
    char path[SJ_PATH];
    join(j, rel, path, sizeof path);
    struct stat sb;
    if (stat(path, &sb)) return true;  // (nothing: nothing to keep)
    if (*rel && known(j, rel)) return true;
    if (!S_ISDIR(sb.st_mode)) {
        char dst[SJ_PATH];
        snprintf(dst, sizeof dst, "%s/data/%s", j->jdir, rel);
        if (!copy_file(path, dst)) { sj_log("can't copy %s: errno %d\n", path, errno); return false; }
        sync_parent(dst);
        return record(j, 'B', rel);
    }
    if (*rel && !record(j, 'D', rel)) return false;
    DIR *d = opendir(path);
    if (!d) return false;
    bool ok = true;
    struct dirent *e;
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[SJ_PATH];
        snprintf(c, sizeof c, "%s%s%s", rel, *rel ? "/" : "", e->d_name);
        ok = keep(j, c);
    }
    closedir(d);
    return ok;
}

bool sj_before_write(SaveJournal *j, const char *path) {
    char rel[SJ_PATH];
    if (!rel_of(j, path, rel, sizeof rel)) return false;
    return exists(path) ? opened(j) && keep(j, rel) : true;
}
bool sj_before_remove(SaveJournal *j, const char *path) { return sj_before_write(j, path); }
bool sj_before_create(SaveJournal *j, const char *path) {
    char rel[SJ_PATH];
    if (!rel_of(j, path, rel, sizeof rel) || !*rel) return false;
    if (exists(path)) return true;  // (it exists: the create fails, nothing changes)
    if (!opened(j)) return false;
    return known(j, rel) || record(j, 'N', rel);
}
bool sj_before_rename(SaveJournal *j, const char *from, const char *to) {
    bool ok = sj_before_write(j, from);
    return (exists(to) ? sj_before_write(j, to) : sj_before_create(j, to)) && ok;
}

bool sj_commit(SaveJournal *j) {
    if (!j->active) return true;
    char last[SJ_PATH] = "", path[SJ_PATH];
    for (size_t i = 0; i < j->n; i++) {
        snprintf(path, sizeof path, "%s/%s", j->root, j->e[i].rel);
        if (!exists(path)) continue;  // (made and removed in the window)
        sync_path(path);
        char par[SJ_PATH];
        snprintf(par, sizeof par, "%s", path);
        char *s = strrchr(par, '/');
        if (s) *s = 0;
        if (strcmp(par, last)) { sync_path(par); snprintf(last, sizeof last, "%s", par); }
    }
    sync_path(j->root);
    sync_parent(j->root);
    if (!drop(j)) return false;
    forget(j);
    return true;
}

// ------------------------------------------------------------------ recovery
void sj_abandon_all(void) {
    pthread_mutex_lock(&list_lock);
    for (SaveJournal *j = list; j; j = j->next)
        if (j->active) { sj_log("%s: the game was stopped before its Commit\n", j->root); forget(j); }
    pthread_mutex_unlock(&list_lock);
}

int sj_recover(SaveJournal *j) {
    if (j->active) return 0;
    int result = 0;
    if (exists(j->done)) { rm_all(j->done); result = 2; }  // (the commit finished: its data was synced before the rename)
    if (!is_dir(j->jdir)) return result;

    FILE *f = fopen(j->manifest, "rb");
    size_t cap = 64, n = 0, undone = 0, kept = 0;
    Entry *e = malloc(cap * sizeof *e);
    char line[SJ_PATH + 8];
    while (f && fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        if (len < 3 || line[len - 1] != '\n' || line[1] != ' ') continue;  // (the last line, cut short: its change wasn't made)
        line[len - 1] = 0;
        if (n == cap) e = realloc(e, (cap *= 2) * sizeof *e);
        e[n].kind = line[0];
        e[n].rel = strdup(line + 2);
        n++;
    }
    if (f) fclose(f);
    char path[SJ_PATH], src[SJ_PATH + 100];
    bool ok = true;
    for (size_t i = n; i-- > 0;)  // (what the window made, last first)
        if (e[i].kind == 'N') {
            snprintf(path, sizeof path, "%s/%s", j->root, e[i].rel);
            rm_all(path);
            sync_parent(path);
            undone++;
        }
    for (size_t i = 0; i < n; i++) {
        snprintf(path, sizeof path, "%s/%s", j->root, e[i].rel);
        if (e[i].kind == 'D') {
            if (!is_dir(path)) { rm_all(path); mkdir_p(path); }
        } else if (e[i].kind == 'B') {
            snprintf(src, sizeof src, "%s/data/%s", j->jdir, e[i].rel);
            mkdir_parent(path);
            if (copy_file(src, path)) { sync_parent(path); kept++; }
            else { ok = false; sj_log("can't restore %s: errno %d\n", path, errno); }
        }
    }
    for (size_t i = 0; i < n; i++) free(e[i].rel);
    free(e);
    if (!ok) return -1;  // (the journal stays: the next mount tries again)
    sync_path(j->root);
    if (!drop(j)) return -1;
    if (n) sj_log("the last save didn't finish (killed or power lost before its Commit): %s is back at the last Commit "
           "(%zu files restored, %zu made since removed)\n", j->root, kept, undone);
    return 1;
}
