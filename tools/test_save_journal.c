// runtime/save_journal.c: what a save looks like after a crash in the middle of a commit window. The "game" is a child
// process that changes a save through the journal (the way services/fs.c does) and dies without a Commit (or after one,
// or in the middle of a Commit's last step); the parent mounts the save again (sj_recover) and compares it with what the
// last Commit left. POSIX only (fork); tools/test_save_journal.sh.
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../runtime/save_journal.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char base[512], root[600];

static void put(const char *rel, size_t size, unsigned seed, bool create) {  // (a file written the way the game does: create, open, write)
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    int fd = open(p, O_RDWR | (create ? O_CREAT : 0), 0644);
    if (fd < 0) { perror(p); exit(3); }
    unsigned char *b = malloc(size);
    for (size_t i = 0; i < size; i++) b[i] = (unsigned char)((seed = seed * 1103515245u + 12345u) >> 16);
    if (pwrite(fd, b, size, 0) != (ssize_t)size) exit(3);
    free(b);
    close(fd);
}

// A listing of the tree: every path with its size and a checksum, in name order
static int cmp(const struct dirent **a, const struct dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }
static void dump(const char *dir, const char *rel, char *out, size_t cap) {
    struct dirent **list = NULL;  // (a missing folder: left as it is)
    int n = scandir(dir, &list, NULL, (int (*)(const struct dirent **, const struct dirent **))cmp);
    for (int i = 0; i < n; i++) {
        const char *nm = list[i]->d_name;
        if (strcmp(nm, ".") && strcmp(nm, "..")) {
            char p[1024], r[1024], line[1200];
            snprintf(p, sizeof p, "%s/%s", dir, nm);
            snprintf(r, sizeof r, "%s/%s", rel, nm);
            struct stat sb;
            stat(p, &sb);
            if (S_ISDIR(sb.st_mode)) {
                snprintf(line, sizeof line, "D %s\n", r);
                strncat(out, line, cap - strlen(out) - 1);
                dump(p, r, out, cap);
            } else {
                unsigned long long h = 1469598103934665603ull;
                FILE *f = fopen(p, "rb");
                int c;
                while ((c = fgetc(f)) != EOF) h = (h ^ (unsigned)c) * 1099511628211ull;
                fclose(f);
                snprintf(line, sizeof line, "F %s %lld %llx\n", r, (long long)sb.st_size, h);
                strncat(out, line, cap - strlen(out) - 1);
            }
        }
        free(list[i]);
    }
    free(list);
}
static char snap[1 << 16];
static const char *state(void) { snap[0] = 0; dump(root, "", snap, sizeof snap); return snap; }
static char *keep_state(void) { return strdup(state()); }

static void reset(void) {
    char cmd[1400];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s.journal' '%s.journal.done'", root, root, root);
    if (system(cmd)) exit(3);
    mkdir(base, 0755);
    mkdir(root, 0755);
    char p[700];
    snprintf(p, sizeof p, "%s/sub", root); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/empty", root); mkdir(p, 0755);
    put("game_data.sav", 300000, 1, true);
    put("caption.sav", 50000, 2, true);
    put("sub/b.txt", 1000, 3, true);
    put("sub/c.txt", 1000, 4, true);
}

// The window's hooks, as fs.c calls them
static void j_write(SaveJournal *j, const char *rel, size_t size, unsigned seed) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    sj_before_write(j, p);
    put(rel, size, seed, false);
}
static void j_create(SaveJournal *j, const char *rel, size_t size, unsigned seed) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    sj_before_create(j, p);
    put(rel, size, seed, true);
}
static void j_mkdir(SaveJournal *j, const char *rel) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    sj_before_create(j, p);
    mkdir(p, 0755);
}
static void j_remove(SaveJournal *j, const char *rel) {
    char p[1024], cmd[1100];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    sj_before_remove(j, p);
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    if (system(cmd)) exit(3);
}
static void j_rename(SaveJournal *j, const char *from, const char *to) {
    char a[1024], b[1024];
    snprintf(a, sizeof a, "%s/%s", root, from);
    snprintf(b, sizeof b, "%s/%s", root, to);
    sj_before_rename(j, a, b);
    if (rename(a, b)) exit(3);
}

// Runs fn in a child that is killed (here: _exit) without any cleanup; it gets the journal of the root
static void crash(void (*fn)(SaveJournal *)) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { fn(sj_open(root)); _exit(0); }
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void messy(SaveJournal *j) {
    j_write(j, "game_data.sav", 310000, 10);
    j_write(j, "game_data.sav", 320000, 11);  // (the same file again)
    j_create(j, "new.sav", 5000, 12);
    j_remove(j, "caption.sav");
    j_rename(j, "sub/b.txt", "sub/moved.txt");
    j_mkdir(j, "fresh");
    j_create(j, "fresh/x", 10, 13);
    j_remove(j, "sub");
    j_remove(j, "empty");
    j_create(j, "caption.sav", 77, 14);  // (a deleted file made again)
}
static void commit_then_more(SaveJournal *j) {
    j_write(j, "game_data.sav", 310000, 20);
    j_create(j, "second.sav", 4000, 21);
    j_remove(j, "sub/c.txt");
    CHECK(sj_commit(j));
    j_write(j, "game_data.sav", 1000, 22);  // (the next window: not committed)
    j_remove(j, "second.sav");
    j_create(j, "third.sav", 3, 23);
    j_rename(j, "caption.sav", "cap2.sav");
}
static void only_commit(SaveJournal *j) {
    j_write(j, "game_data.sav", 310000, 30);
    j_create(j, "new.sav", 5000, 31);
    j_remove(j, "sub/b.txt");
    CHECK(sj_commit(j));
}
static void clean_root(SaveJournal *j) {
    j_remove(j, "");  // (CleanDirectoryRecursively of the save's root: the children go)
    (void)j;
}
static void many_windows(SaveJournal *j) {
    for (int w = 0; w < 5; w++) {
        j_write(j, "game_data.sav", 300000 + w, 40 + w);
        j_create(j, w ? "w.sav" : "w0.sav", 100 + w, 50 + w);
        CHECK(sj_commit(j));
    }
    j_write(j, "game_data.sav", 5, 60);
}

int main(int argc, char **argv) {
    snprintf(base, sizeof base, "%s", argc > 1 ? argv[1] : "/tmp/test_save_journal");
    snprintf(root, sizeof root, "%s/save_0", base);
    char *before;

    printf("== 1. a window of every kind of change, then a crash: the last Commit's save is back\n");
    reset();
    before = keep_state();
    crash(messy);
    CHECK(strcmp(state(), before));  // (the child did change it)
    SaveJournal *j = sj_open(root);
    CHECK(sj_recover(j) == 1);
    CHECK(!strcmp(state(), before));
    CHECK(sj_recover(j) == 0);
    char jd[700];
    snprintf(jd, sizeof jd, "%s.journal", root);
    struct stat sb;
    CHECK(stat(jd, &sb) != 0);
    free(before);

    printf("== 2. a Commit, more changes, a crash: the Commit's save\n");
    reset();
    crash(commit_then_more);
    CHECK(sj_recover(j) == 1);
    {   // (what the first window left, made by a child with no crash after the Commit)
        reset();
        pid_t pid = fork();
        if (pid == 0) {
            SaveJournal *c = sj_open(root);
            j_write(c, "game_data.sav", 310000, 20);
            j_create(c, "second.sav", 4000, 21);
            j_remove(c, "sub/c.txt");
            _exit(sj_commit(c) ? 0 : 1);
        }
        int st;
        waitpid(pid, &st, 0);
        CHECK(WEXITSTATUS(st) == 0);
        char *committed = keep_state();
        reset();
        crash(commit_then_more);
        CHECK(sj_recover(j) == 1);
        CHECK(!strcmp(state(), committed));
        free(committed);
    }

    printf("== 3. a Commit and nothing after: nothing to recover, the new save stays\n");
    reset();
    crash(only_commit);
    char *after = keep_state();
    CHECK(sj_recover(j) == 0);
    CHECK(!strcmp(state(), after));
    CHECK(stat(jd, &sb) != 0);
    free(after);

    printf("== 4. killed after the journal was renamed, before it was deleted: the new save stays\n");
    reset();
    before = keep_state();
    crash(messy);
    char done[800];
    snprintf(done, sizeof done, "%s.done", jd);
    CHECK(!rename(jd, done));
    after = keep_state();
    CHECK(strcmp(before, after));
    CHECK(sj_recover(j) == 2);
    CHECK(!strcmp(state(), after));
    CHECK(stat(done, &sb) != 0);
    free(before);
    free(after);

    printf("== 5. a manifest line cut short at the end (killed while writing it): the others are undone\n");
    reset();
    before = keep_state();
    crash(messy);
    {
        char m[900];
        snprintf(m, sizeof m, "%s/manifest", jd);
        FILE *f = fopen(m, "ab");
        fputs("B sub/half-written-na", f);
        fclose(f);
    }
    CHECK(sj_recover(j) == 1);
    CHECK(!strcmp(state(), before));
    free(before);

    printf("== 6. a journal folder with nothing in it (killed as it was made)\n");
    reset();
    before = keep_state();
    mkdir(jd, 0755);
    CHECK(sj_recover(j) == 1 || sj_recover(j) == 0);
    CHECK(!strcmp(state(), before));
    CHECK(stat(jd, &sb) != 0);
    free(before);

    printf("== 7. CleanDirectoryRecursively of the root, then a crash\n");
    reset();
    before = keep_state();
    crash(clean_root);
    CHECK(strcmp(state(), before));
    CHECK(sj_recover(j) == 1);
    CHECK(!strcmp(state(), before));
    free(before);

    printf("== 8. five windows, each committed, then a sixth that crashes\n");
    reset();
    pid_t pid = fork();
    if (pid == 0) {  // (the same five windows, no crash: the state to come back to)
        SaveJournal *c = sj_open(root);
        for (int w = 0; w < 5; w++) {
            j_write(c, "game_data.sav", 300000 + w, 40 + w);
            j_create(c, w ? "w.sav" : "w0.sav", 100 + w, 50 + w);
            if (!sj_commit(c)) _exit(1);
        }
        _exit(0);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(WEXITSTATUS(st) == 0);
    before = keep_state();
    reset();
    crash(many_windows);
    CHECK(sj_recover(j) == 1);
    CHECK(!strcmp(state(), before));
    free(before);

    printf("== 9. a file written again in the window is copied once (the manifest has one line for it)\n");
    reset();
    {
        SaveJournal *c = sj_open(root);
        for (int i = 0; i < 20; i++) j_write(c, "game_data.sav", 1000 + i, 70 + i);
        char m[900], buf[4096] = "";
        snprintf(m, sizeof m, "%s/manifest", jd);
        FILE *f = fopen(m, "rb");
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = 0;
        int lines = 0;
        for (char *q = buf; *q; q++) lines += *q == '\n';
        CHECK(lines == 1);
        CHECK(sj_commit(c));
        CHECK(!sj_active(c));
        CHECK(stat(jd, &sb) != 0);
    }

    printf("== 10. the game stopped inside the process in the middle of a save (a reboot): the next mount undoes it\n");
    reset();
    before = keep_state();
    {
        SaveJournal *c = sj_open(root);
        uint32_t epoch = sj_epoch(c);
        j_write(c, "game_data.sav", 200000, 90);
        j_create(c, "half.sav", 100, 91);
        CHECK(sj_active(c));
        CHECK(sj_recover(c) == 0);  // (still the game's window)
        sj_abandon_all();
        CHECK(!sj_active(c));
        CHECK(sj_epoch(c) != epoch);
        CHECK(sj_open(root) == c && sj_recover(c) == 1);
        CHECK(!strcmp(state(), before));
        CHECK(stat(jd, &sb) != 0);
        j_write(c, "game_data.sav", 1000, 92);  // (and the next save is an ordinary one)
        CHECK(sj_commit(c));
        sj_abandon_all();
        CHECK(sj_recover(c) == 0);
        CHECK(strcmp(state(), before));
    }
    free(before);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
