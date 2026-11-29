// A stand-in co-op player run on a PC, for tests with more players than there are phones: it joins a co-op room
// like a phone does (runtime/coop_net.c, the same wire format) and plays a copy of another player - by default the
// host - a little to the side and a little later. Each phone then draws it as one more Link (armor, gear and AS
// included), so the phones' 3- and 4-player paths (runtime/coop.c: FIGURES) run with only two phones.
//
//   coop_bot HOST_IP[:PORT] [-c CODE] [-n NAME] [-f PID] [-x DX] [-z DZ] [-d FRAMES] [-t SECONDS]
//     -c  the room code (SAVAGEWIND_COOP_CODE of the host)       -n  the bot's player name (default "Bot")
//     -f  the player id to copy (default 0: the host)             -x/-z  offset in metres (default 1.5 / 0)
//     -d  delay in game frames, 30 a second (default 15)          -t  stop after this many seconds (default: never)
//   coop_bot -H PORT [-c CODE] [-n NAME] [-r ROOM] [-t SECONDS]: hosts a room and walks a 3 m circle around the origin
//     (area 1), state only - the bot's own self-test: a second bot joined to it on 127.0.0.1 copies it; a phone on
//     the same Wi-Fi lists it (under ROOM, else the bot's name) and can join it.
//   coop_bot -D [-t SECONDS]: only listens for LAN room beacons (default 5 s) and prints the rooms it hears (one line a
//     second); exit code 0 when at least one was heard, 1 otherwise.
// A guest whose name another player in the room already uses is refused by the host: the bot prints the reason and
// exits with code 3.
// Build and run (Linux / WSL): sh tools/coop_bot.sh 192.168.1.4 -c P1TESTE
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../runtime/coop_net.h"

#define DELAY_MAX 300
static CoopState hist[DELAY_MAX + 1];
static CoopAsTree hist_t[DELAY_MAX + 1];
static bool hist_tree[DELAY_MAX + 1];
static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s, stop = 1; }

uint64_t plat_now_ns(void);  // (runtime/platform.h: coop_net.c's clock; the runtime's own is not linked in)
uint64_t plat_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
#ifdef __ANDROID__
// (built for a phone with the NDK and run from adb shell: no app, so no Wi-Fi multicast lock to take)
void plat_multicast_lock(bool on);
void plat_multicast_lock(bool on) { (void)on; }
#endif
static double now_s(void) { return plat_now_ns() * 1e-9; }

int main(int argc, char **argv) {
    const char *peer = NULL, *code = "", *name = "Bot", *host_port = NULL, *room = NULL;
    int follow = 0, delay = 15;
    float dx = 1.5f, dz = 0;
    double seconds = 0, hold = 0;
    bool discover = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (a[0] != '-') { peer = a; continue; }
        if (!strcmp(a, "-D")) { discover = true; continue; }
        if (!v) { fprintf(stderr, "coop_bot: %s needs a value\n", a); return 2; }
        i++;
        if (!strcmp(a, "-c")) code = v;
        else if (!strcmp(a, "-n")) name = v;
        else if (!strcmp(a, "-f")) follow = atoi(v);
        else if (!strcmp(a, "-x")) dx = (float)atof(v);
        else if (!strcmp(a, "-z")) dz = (float)atof(v);
        else if (!strcmp(a, "-d")) delay = atoi(v);
        else if (!strcmp(a, "-t")) seconds = atof(v);
        else if (!strcmp(a, "-s")) hold = atof(v);
        else if (!strcmp(a, "-H")) host_port = v;
        else if (!strcmp(a, "-r")) room = v;
        else { fprintf(stderr, "coop_bot: unknown option %s\n", a); return 2; }
    }
    if (discover) {  // (listen for room beacons only: the co-op network itself does not start)
        double span = seconds > 0 ? seconds : 5, t0 = now_s();
        int heard = 0;
        signal(SIGINT, on_signal), signal(SIGTERM, on_signal);
        coop_net_discover(true);
        while (!stop && now_s() - t0 < span) {
            struct timespec ts = {1, 0};
            nanosleep(&ts, NULL);
            CoopRoom rooms[8];
            int n = coop_net_rooms(rooms, 8);
            for (int k = 0; k < n; k++)
                printf("coop_bot: room \"%s\" at %s:%d, %d/%d players, %s, %s, %.1f s ago\n", rooms[k].name, rooms[k].addr,
                       rooms[k].port, rooms[k].players, rooms[k].max_players, rooms[k].needs_code ? "code needed" : "open",
                       rooms[k].same_build ? "same build" : "other build", rooms[k].age_s);
            if (!n) printf("coop_bot: no room heard yet\n");
            if (n) heard = n;
            fflush(stdout);
        }
        coop_net_discover(false);
        return heard ? 0 : 1;
    }
    if ((!peer && !host_port) || follow < 0 || follow >= COOP_MAX_PLAYERS || delay < 0 || delay > DELAY_MAX) {
        fprintf(stderr, "usage: coop_bot HOST_IP[:PORT] [-c CODE] [-n NAME] [-f PID] [-x DX] [-z DZ] [-d FRAMES 0..%d] "
                        "[-t SECONDS] [-s SECONDS: follow that long, then stand still]\n", DELAY_MAX);
        return 2;
    }
    if (host_port) setenv("SAVAGEWIND_COOP_PORT", host_port, 1), unsetenv("SAVAGEWIND_COOP_PEER");
    else {
        char peer_s[80];
        snprintf(peer_s, sizeof peer_s, strchr(peer, ':') ? "%s" : "%s:47000", peer);
        setenv("SAVAGEWIND_COOP_PEER", peer_s, 1);
        unsetenv("SAVAGEWIND_COOP_PORT");
    }
    setenv("SAVAGEWIND_COOP_CODE", code, 1);
    setenv("SAVAGEWIND_COOP_NAME", name, 1);
    if (room) setenv("SAVAGEWIND_COOP_ROOM", room, 1);
    else unsetenv("SAVAGEWIND_COOP_ROOM");
    signal(SIGINT, on_signal), signal(SIGTERM, on_signal);
    coop_net_init();
    if (!coop_net_on()) { fprintf(stderr, "coop_bot: the network did not start\n"); return 1; }

    // 30 frames a second, like the game: the copied player's state goes into a ring, the bot sends the one `delay`
    // frames old (the copied player's AS tree with it, so its animation stays in step with its position)
    const double frame = 1.0 / 30;
    double start = now_s(), next = start, said = start;
    long frames = 0, filled = 0;
    int id_said = -2;
    while (!stop && (seconds <= 0 || now_s() - start < seconds)) {
        CoopState r;
        CoopAsTree t;
        double age = 0, tage = 0;
        if (host_port) {  // (self-test host: a figure walking a circle, a turn every 6 s)
            memset(&r, 0, sizeof r);
            float a = (float)(frames % 180) / 180.0f * 6.2831853f;
            r.pos[0] = 3 * cosf(a), r.pos[2] = 3 * sinf(a), r.yaw = -a * 57.29578f, r.speed = 3.1f, r.area = 1;
            coop_net_set_local(&r);
        }
        coop_net_view(follow);
        bool have = coop_net_get_remote(&r, &age) && age < 3.0;
        bool tree = have && coop_net_remote_astree(&t, &tage) && tage < 3.0;
        coop_net_view(-1);
        int k = (int)(frames % (DELAY_MAX + 1));
        if (have) {
            hist[k] = r, hist_tree[k] = tree;
            if (tree) hist_t[k] = t;
            filled++;
        } else filled = 0;  // (the copied player is gone: the bot stands still until it is back)
        static CoopState held;
        static CoopAsTree held_t;
        static bool held_ok, held_tree;
        if (hold > 0 && held_ok && now_s() - start >= hold) {  // (-s: stands where it was, for the revive test)
            coop_net_set_local(&held);
            if (held_tree) coop_net_set_astree(&held_t);
        } else if (filled > delay && !host_port) {
            int j = (int)((frames - delay) % (DELAY_MAX + 1));
            CoopState s = hist[j];
            s.pos[0] += dx, s.pos[2] += dz;
            s.weather = 0, s.moon_day = COOP_MOON_DAY_UNKNOWN, s.bloodmoon = 0;  // (only the host's count)
            memset(&s.stasisfx, 0, sizeof s.stasisfx);
            coop_net_set_local(&s);
            if (hist_tree[j]) coop_net_set_astree(&hist_t[j]);
            held = s, held_ok = true, held_tree = hist_tree[j];
            if (held_tree) held_t = hist_t[j];
        }
        if (coop_net_name_taken()) {  // (the host refused our name; the network is stopped already)
            printf("coop_bot: refused: %s\n", coop_net_error());
            fflush(stdout);
            return 3;
        }
        int id = coop_net_my_id();
        if (id != id_said) printf("coop_bot: we are player %d\n", id), id_said = id;
        if (now_s() - said >= 5) {
            uint32_t sent = 0, received = 0;
            bool known = false;
            coop_net_stats(&sent, &received, &known);
            printf("coop_bot: player %d, players %#x, copying player %d: %s, sent %u, received %u\n", id,
                   coop_net_players(3.0), follow, have ? (tree ? "state + AS" : "state only") : "not heard", sent, received);
            fflush(stdout);
            said = now_s();
        }
        frames++;
        next += frame;
        double wait = next - now_s();
        if (wait > 0) {
            struct timespec ts = {(time_t)wait, (long)((wait - (time_t)wait) * 1e9)};
            nanosleep(&ts, NULL);
        } else if (wait < -1) next = now_s();
    }
    coop_net_stop();
    return 0;
}
