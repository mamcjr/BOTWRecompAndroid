// The scene file's reader (runtime/hle/benchmark.c), without the game: Link's laps ("run", "route") and what it refuses.
//   echo '#define BENCHMARK_COMMIT "test"' > /tmp/benchmark_commit.h
//   clang -std=gnu11 -ffunction-sections -Iruntime -I/tmp tools/test_benchmark_scenes.c -Wl,--gc-sections -lm -o /tmp/scenes && /tmp/scenes
#include <assert.h>
#include "../runtime/hle/benchmark.c"

static char err[256];
static bool parse(const char *path) {
    memset(scenes, 0, sizeof scenes);
    nscenes = 0;
    err[0] = 0;
    return parse_scenes(path, err, sizeof err);
}
static bool scene(const char *extra) {  // one scene around (100, 300) with these lines at its end
    char path[512];
    snprintf(path, sizeof path, "%s/benchmark-scene-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    int fd = mkstemp(path);
    assert(fd >= 0);
    dprintf(fd, "format = 1\n[scene]\nname = t\npos = 100 200 300\ntime = 180\nweather = 0\nyaw = 0\npitch = 0\n%s", extra);
    close(fd);
    bool ok = parse(path);
    unlink(path);
    return ok;
}
static bool refused(const char *extra, const char *why) { return !scene(extra) && strstr(err, why); }

int main(void) {
    // The project's own scenes: read as before, Link standing still.
    assert(parse("tools/benchmark-scenes.txt") && nscenes == 3);
    for (int i = 0; i < nscenes; i++) assert(!scenes[i].nroute && !scenes[i].run && !scenes[i].reach);
    assert(parse("tools/benchmark-scenes-extended.txt") && nscenes == 12);
    for (int i = 0; i < nscenes; i++) assert(!scenes[i].nroute && !scenes[i].run && !scenes[i].reach);

    assert(parse("tools/benchmark-scenes-moving.txt") && nscenes == 4);
    for (int i = 0; i < nscenes; i++) assert(scenes[i].nroute == 12 && scenes[i].reach > 5 && scenes[i].reach < 13);

    assert(scene("run = 20\n") && scenes[0].nroute == 12 && fabsf(scenes[0].reach - 20) < 0.001f);
    for (int i = 0; i < 12; i++) assert(fabs(hypot(scenes[0].route[i][0] - 100, scenes[0].route[i][1] - 300) - 20) < 0.001);
    assert(refused("run = 2\n", "bad run") && refused("run = 201\n", "bad run") && refused("run = nan\n", "bad run"));

    assert(scene("route = 100 310, 120 320\nroute = 90 -330.5\n") && scenes[0].nroute == 3 && scenes[0].route[2][1] == -330.5f);
    assert(fabs(scenes[0].reach - hypot(10, 630.5)) < 0.001);
    assert(refused("route = 100 310, 120\n", "bad route") && refused("route = 100 inf, 1 2\n", "bad route"));
    assert(refused("route = 100 310\n", "two points") && refused("run = 20\nroute = 100 310, 120 320\n", "no run"));
    assert(scene("turn = 360\n") && scenes[0].turn == 360 && !scenes[0].nroute);
    assert(refused("run = 20\nturn = 360\n", "turn is for") && refused("route = 100 310, 120 320\nturn = 360\n", "turn is for"));

    char many[1024] = "";
    for (int i = 0; i < 32; i++) snprintf(many + strlen(many), sizeof many - strlen(many), "route = %d 1\n", i);
    assert(scene(many) && scenes[0].nroute == 32);
    strcat(many, "route = 32 1\n");
    assert(refused(many, "bad route"));
    strcpy(many, "route = 0 1");  // (one line past what the reader keeps of it: not a shorter route)
    for (int i = 1; i < 30; i++) snprintf(many + strlen(many), sizeof many - strlen(many), ", %d 1", i);
    strcat(many, "\n");
    assert(refused(many, "bad route"));
    puts("benchmark scenes PASS");
}
