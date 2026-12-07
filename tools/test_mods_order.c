// Host test of the mods' order (runtime/mods.c: mods_list order, mods_move, which mod wins a file). Run: tools/test_mods_order.sh
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mods.h"
#include "settings.h"

Settings g_settings;
bool bnp_is_mod(const char *base) { (void)base; return false; }
bool bnp_merge(const char *const *d, int n, bool dlc, BnpRead r, void *ud, const char *id, const char *out, char *why, size_t cap) {
    (void)d, (void)n, (void)dlc, (void)r, (void)ud, (void)id, (void)out, (void)why, (void)cap;
    return true;
}
void (*bnp_log)(const char *line) = NULL;

static void mk(const char *mod, const char *file, const char *text) {
    char p[300];
    snprintf(p, sizeof p, "mods/%s/romfs/%s", mod, file);
    for (char *c = strchr(p, '/'); c; c = strchr(c + 1, '/')) {
        *c = 0;
        mkdir(p, 0755);
        *c = '/';
    }
    FILE *f = fopen(p, "wb");
    fputs(text, f);
    fclose(f);
}

static void names(char *out) {
    ModInfo m[MODS_MAX];
    int n = mods_list(m, MODS_MAX);
    out[0] = 0;
    for (int i = 0; i < n; i++) strcat(out, i ? "," : ""), strcat(out, m[i].name);
}

static char winner(void) {
    char host[300], text[8] = "";
    mods_scan();
    assert(mods_romfs_override("a.txt", host, sizeof host));
    FILE *f = fopen(host, "rb");
    fread(text, 1, 7, f);
    fclose(f);
    return text[0];
}

int main(void) {
    char tmp[] = "/tmp/modsorderXXXXXX", n[200];
    assert(mkdtemp(tmp));
    assert(!chdir(tmp));
    mk("alpha", "a.txt", "A");
    mk("beta", "a.txt", "B");
    mk("gamma", "a.txt", "G");
    names(n);
    assert(!strcmp(n, "alpha,beta,gamma"));  // (no order yet: by name)
    assert(winner() == 'A');
    assert(mods_move("gamma", -1) && (names(n), !strcmp(n, "alpha,gamma,beta")));
    assert(mods_move("gamma", -1) && (names(n), !strcmp(n, "gamma,alpha,beta")));
    assert(!mods_move("gamma", -1));  // (the top)
    assert(winner() == 'G');          // (the top mod wins)
    assert(!mods_move("beta", 1));    // (the bottom)
    mk("delta", "a.txt", "D");        // (a new mod: below the ordered ones)
    names(n);
    assert(!strcmp(n, "gamma,alpha,beta,delta"));
    assert(winner() == 'G');
    mods_set("gamma", false);  // (off: the next one wins)
    assert(winner() == 'A');
    mods_set("gamma", true);
    // the list as the ini keeps it comes back the same
    assert(!strcmp(g_settings.mods_order, "gamma|alpha|beta"));  // (delta not written down until a move)
    for (int i = 0; i < 3; i++) assert(mods_move("delta", -1));
    names(n);
    assert(!strcmp(n, "delta,gamma,alpha,beta"));
    assert(winner() == 'D');
    printf("mods order: ok (%s)\n", g_settings.mods_order);
    return 0;
}
