// Tests for runtime/bench_save.c against the player's own game files (only read, never copied into the repo):
//   cc -std=gnu11 -g -fsanitize=address,undefined -o t tools/test_bench_save.c runtime/bench_save.c runtime/coop_save.c runtime/botw_formats.c -lm
//   ./t <romfs with Pack/Bootup.pack of 1.9.0> <empty scratch folder> assets/benchmark/save.txt
#include "../runtime/bench_save.h"
#include "../runtime/coop_save.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad;
#define CHECK(x) do { if (!(x)) printf("FAIL %d: %s (%s)\n", __LINE__, #x, why), bad++; } while (0)
static char why[200];

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long z = ftell(f);
    rewind(f);
    uint8_t *d = malloc((size_t)z + 1);
    *n = fread(d, 1, (size_t)z, f);
    d[*n] = 0;
    fclose(f);
    return d;
}
static uint8_t *rom(void *ud, const char *rel, size_t *n) {
    char p[1000];
    snprintf(p, sizeof p, "%s/%s", (const char *)ud, rel);
    return slurp(p, n);
}
static uint32_t get(const CoopSaveFormat *f, const uint8_t *d, const char *name, uint32_t at) {
    const CoopSaveFlag *k = coop_save_flag(f, name);
    uint32_t v = 0xdeadbeef;
    if (k && at < k->count) memcpy(&v, d + 16 + 8 * (size_t)(k->first + at), 4);
    return v;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    char dir[900], p[1000];
    size_t n = 0, nl = 0;
    char *list = (char *)slurp(argv[3], &nl);
    CoopSaveTable t;
    CHECK(list);
    CHECK(coop_save_table_build(rom, argv[1], &t, NULL, NULL, why, sizeof why));
    if (bad) return 1;

    // the shipped list: files the co-op's own reader takes as 1.9.0 saves, with the list's values in
    snprintf(dir, sizeof dir, "%s/a", argv[2]);
    CHECK(bench_save_make(list, rom, argv[1], dir, 1800000000, why, sizeof why));
    snprintf(p, sizeof p, "%s/save_0/0/game_data.sav", dir);
    uint8_t *d = slurp(p, &n);
    CHECK(d && coop_save_check(&t.game, d, n, why, sizeof why));
    if (d) {
        CHECK(get(&t.game, d, "IsGet_PlayerStole2", 0) == 1);
        CHECK(get(&t.game, d, "TreasureHunt_Aoc1_RunAutoOrder", 0) == 1);
        CHECK(get(&t.game, d, "MaxHartValue", 0) == 120);
        CHECK(get(&t.game, d, "PorchItem", 3 * 16) == 0x79616c50);  // "Play"
        CHECK(get(&t.game, d, "Item_VelRate", 0) == 1);             // (a new game's own value)
    }
    free(d);
    snprintf(p, sizeof p, "%s/save_0/0/caption.sav", dir);
    d = slurp(p, &n);
    CHECK(d && coop_save_check(&t.caption, d, n, why, sizeof why));
    if (d) CHECK(get(&t.caption, d, "LastSaveTime_Lower", 0) == 1800000000);
    free(d);
    snprintf(p, sizeof p, "%s/save_0", dir);
    CHECK(coop_save_newest_slot(&t, p, 0) == 0);
    snprintf(p, sizeof p, "%s/save_0/option.sav", dir);
    d = slurp(p, &n);
    CHECK(d && n == 920);
    free(d);
    CHECK(!bench_save_make(list, rom, argv[1], dir, 0, why, sizeof why));  // (never over a save that is there)

    // what the list may not say
    static const char *const wrong[] = {"IsGet_PlayerStole2 = 1\n", "[game_data.sav]\nNoSuchFlag = 1\n", "[game_data.sav]\nIsGet_PlayerStole2 = 2\n",
        "[game_data.sav]\nMaxHartValue = x\n", "[game_data.sav]\nPorchItem[420] = \"a\"\n", "[game_data.sav]\nPorchItem[0] = a\n",
        "[game_data.sav]\nMaxHartValue[1] = 1\n", "[game_data.sav]\nMaxHartValue\n", "[no.sav]\n"};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        snprintf(dir, sizeof dir, "%s/w%zu", argv[2], i);
        why[0] = 0;
        bool made = bench_save_make(wrong[i], rom, argv[1], dir, 0, why, sizeof why);
        if (made || !why[0]) printf("FAIL: taken: %s", wrong[i]), bad++;
    }
    CHECK(!bench_save_make("", rom, "/nowhere", argv[2], 0, why, sizeof why) && why[0]);
    coop_save_table_free(&t);
    free(list);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
