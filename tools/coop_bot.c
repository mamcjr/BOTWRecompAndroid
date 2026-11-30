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
//   With -H, the other player's side of shared enemies for a phone joined as the guest (one phone is enough):
//     -E run     the phone runs every enemy it has loaded (GUEST_RUNS); the bot keeps where each is and its AS
//     -E follow  the bot runs them: it sends the kept positions back, moved along a 1.5 m circle, so the phone's copies
//                follow with their AI off (runtime/coop_enemies.inc: the job delegates)
//     -E cycle   30 s of each, run first
//     -A AS      the AS the bot sends while it runs them (default Walk: they walk the circle facing their way)
//     -k N       the bot "hits" every loaded enemy for N each 5 s (the phone's enemies lose that life and die)
//     -T HOUR    the host's hour (0..24) for the phone's clock; -W TYPE the host's weather (0..8)
//   With -H or joined as a guest, shared chests, items and progress (runtime/coop_share.inc), one phone is enough:
//     -w FILE    records every world event (EV_WORLD: a flag that turned on and where; EV_ITEM: items that came with it) the
//                phone sends, appended to FILE (raw type, length, data), and prints it
//     -p FILE    plays a recording back: each acquisition once, when the phone's Link is within 30 m of where it was got
//                (same area): the phone sets the flag, opens the chest and gets the items. -w and -p can be used together.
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

// ---- -E: the other player's side of the shared enemies (the bot hosts, the phone is its partner guest)
#define BOT_ENEMIES 64
static struct { uint32_t hash, damage; bool have; float pos[3], rot[4]; char as[32]; } bot_en[BOT_ENEMIES];
static int bot_en_n;
static const char *bot_as;  // -A: the AS sent for the enemies the bot runs (default Walk)
static void bot_enemies(char mode, int hit, double t) {
    static double next_hit, next_log;
    int pid = coop_net_partner_id();
    if (pid < 0) return;
    CoopEnemyDamage in[BOT_ENEMIES], out[COOP_ENEMY_LOCAL_MAX];
    double age[BOT_ENEMIES];
    int n = coop_net_enemies_of(pid, in, age, BOT_ENEMIES), m = 0, loaded = 0, runs = 0;
    bool follow = mode == 'f' || (mode == 'c' && ((int)(t / 30)) % 2 == 1);
    bool hit_now = hit > 0 && t >= next_hit;
    if (hit_now) next_hit = t + 5;
    for (int i = 0; i < n && m < COOP_ENEMY_LOCAL_MAX; i++) {
        if (!(in[i].flags & COOP_ENEMY_LOADED) || age[i] > 2.0) continue;
        int k = 0;
        while (k < bot_en_n && bot_en[k].hash != in[i].hash) k++;
        if (k == bot_en_n) {
            if (bot_en_n == BOT_ENEMIES) continue;
            memset(&bot_en[k], 0, sizeof bot_en[k]), bot_en[k].hash = in[i].hash, bot_en_n++;
        }
        loaded++;
        if (in[i].flags & COOP_ENEMY_POS) {  // (the phone runs it: where it is, and its AS)
            memcpy(bot_en[k].pos, in[i].pos, sizeof bot_en[k].pos), memcpy(bot_en[k].rot, in[i].rot, sizeof bot_en[k].rot);
            memcpy(bot_en[k].as, in[i].as, sizeof bot_en[k].as), bot_en[k].as[31] = 0, bot_en[k].have = true;
            runs++;
        }
        if (hit_now) bot_en[k].damage += (uint32_t)hit;
        CoopEnemyDamage *o = &out[m++];
        memset(o, 0, sizeof *o);
        o->hash = in[i].hash, o->damage = bot_en[k].damage, o->flags = COOP_ENEMY_LOADED;
        if (!follow || !bot_en[k].have) {
            o->flags |= COOP_ENEMY_GUEST_RUNS;
        } else {
            // A walk along the circle (~1.6 m/s), facing where it goes, with the AS a walking runner would send
            float a = (float)(t / 6.0 * 6.2831853), r = 1.5f, yaw = atan2f(-sinf(a), cosf(a));
            memcpy(o->pos, bot_en[k].pos, sizeof o->pos);
            o->pos[0] += r * cosf(a), o->pos[2] += r * sinf(a);
            o->rot[0] = 0, o->rot[1] = sinf(yaw / 2), o->rot[2] = 0, o->rot[3] = cosf(yaw / 2);
            snprintf(o->as, sizeof o->as, "%s", bot_as ? bot_as : "Walk");
            o->flags |= COOP_ENEMY_POS;
        }
    }
    coop_net_set_enemies(out, m);
    if (t >= next_log) {
        next_log = t + 5;
        printf("coop_bot: enemies: %s, the phone has %d loaded (runs %d, %d heard), sent %d%s\n", follow ? "the bot runs them" : "the phone runs them",
               loaded, runs, n, m, hit > 0 ? ", hitting" : "");
        for (int k = 0; k < bot_en_n && k < 4; k++)
            printf("coop_bot:   %u: damage %u, %s at %.1f %.1f %.1f, AS %s\n", bot_en[k].hash, bot_en[k].damage,
                   bot_en[k].have ? "kept" : "no position", bot_en[k].pos[0], bot_en[k].pos[1], bot_en[k].pos[2], bot_en[k].as);
        fflush(stdout);
    }
}

// ---- -w / -p: the other player's side of shared chests, items and progress (runtime/coop_share.inc: EV_WORLD, then one
// EV_ITEM per item). -w FILE records what the phone sends (raw type, length and data, appended) and prints it; -p FILE
// plays a recording back: each acquisition once, when the partner's Link is within 30 m of its position in the same area.
_Static_assert(sizeof(CoopEvWorld) == 116 && sizeof(CoopEvItem) == 68, "EV_WORLD / EV_ITEM wire format");
#define BOT_ACQ 256
#define BOT_ACQ_ITEMS 8
static FILE *share_rec;
static struct { CoopEvWorld w; CoopEvItem it[BOT_ACQ_ITEMS]; int n; bool sent; } play[BOT_ACQ];
static int play_n;
static bool share_play;
static void share_load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "coop_bot: cannot read %s\n", path); exit(2); }
    uint16_t hdr[2];
    uint8_t data[COOP_EVENT_DATA];
    while (fread(hdr, sizeof hdr, 1, f) == 1 && hdr[1] <= COOP_EVENT_DATA && fread(data, 1, hdr[1], f) == hdr[1]) {
        if (hdr[0] == COOP_EV_WORLD && hdr[1] == sizeof(CoopEvWorld) && play_n < BOT_ACQ)
            memcpy(&play[play_n++].w, data, sizeof(CoopEvWorld));
        else if (hdr[0] == COOP_EV_ITEM && hdr[1] == sizeof(CoopEvItem) && play_n && play[play_n - 1].n < BOT_ACQ_ITEMS)
            memcpy(&play[play_n - 1].it[play[play_n - 1].n++], data, sizeof(CoopEvItem));
    }
    fclose(f);
    printf("coop_bot: %s: %d acquisitions to play back\n", path, play_n);
    fflush(stdout);
}
static void bot_share(void) {
    static double next;
    uint16_t type;
    int len, origin;
    uint8_t data[COOP_EVENT_DATA];
    if (!share_rec && !share_play) return;
    while (coop_net_next_event_from(&type, data, &len, &origin)) {
        if (type == COOP_EV_WORLD && len == (int)sizeof(CoopEvWorld)) {
            CoopEvWorld w;
            memcpy(&w, data, sizeof w);
            w.flag[sizeof w.flag - 1] = 0;
            printf("coop_bot: from player %d: flag %s at %.1f %.1f %.1f, hashid %u, area %08x\n", origin, w.flag, w.pos[0],
                   w.pos[1], w.pos[2], w.hashid, w.area);
        } else if (type == COOP_EV_ITEM && len == (int)sizeof(CoopEvItem)) {
            CoopEvItem it;
            memcpy(&it, data, sizeof it);
            it.name[sizeof it.name - 1] = 0;
            printf("coop_bot:   item %s x%d\n", it.name, it.count);
        } else {
            continue;
        }
        if (share_rec) {
            uint16_t hdr[2] = {type, (uint16_t)len};
            fwrite(hdr, sizeof hdr, 1, share_rec), fwrite(data, 1, (size_t)len, share_rec), fflush(share_rec);
        }
        fflush(stdout);
    }
    double t = now_s();
    int pid = coop_net_partner_id();
    if (!share_play || pid < 0 || t < next) return;
    next = t + 0.25;
    CoopState r;
    double age = 0;
    coop_net_view(pid);
    bool ok = coop_net_get_remote(&r, &age) && age < 2.0;
    coop_net_view(-1);
    if (!ok) return;
    for (int i = 0; i < play_n; i++) {
        if (play[i].sent) continue;
        const CoopEvWorld *w = &play[i].w;
        float dx = w->pos[0] - r.pos[0], dy = w->pos[1] - r.pos[1], dz = w->pos[2] - r.pos[2];
        if (r.area != w->area || sqrtf(dx * dx + dy * dy + dz * dz) > 30.0f) continue;
        bool sent = coop_net_send_event(COOP_EV_WORLD, w, (int)sizeof *w);
        for (int k = 0; k < play[i].n && sent; k++) sent = coop_net_send_event(COOP_EV_ITEM, &play[i].it[k], (int)sizeof play[i].it[k]);
        if (!sent) continue;  // (no peer yet or the queue is full: tried again)
        play[i].sent = true;
        printf("coop_bot: sent %s at %.1f %.1f %.1f (partner %.0f m away), %d item%s:", w->flag, w->pos[0], w->pos[1], w->pos[2],
               sqrtf(dx * dx + dy * dy + dz * dz), play[i].n, play[i].n == 1 ? "" : "s");
        for (int k = 0; k < play[i].n; k++) printf(" %s x%d", play[i].it[k].name, play[i].it[k].count);
        printf("\n");
        fflush(stdout);
    }
}

int main(int argc, char **argv) {
    const char *peer = NULL, *code = "", *name = "Bot", *host_port = NULL, *room = NULL;
    int follow = 0, delay = 15;
    float dx = 1.5f, dz = 0;
    double seconds = 0, hold = 0, host_hour = -1;
    char enemy_mode = 0;
    int enemy_hit = 0, host_weather = -1;
    bool discover = false;
    const char *rec_path = NULL, *play_path = NULL;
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
        else if (!strcmp(a, "-E")) enemy_mode = v[0];  // run / follow / cycle
        else if (!strcmp(a, "-A")) bot_as = v;
        else if (!strcmp(a, "-k")) enemy_hit = atoi(v);
        else if (!strcmp(a, "-T")) host_hour = atof(v);
        else if (!strcmp(a, "-W")) host_weather = atoi(v);
        else if (!strcmp(a, "-w")) rec_path = v;
        else if (!strcmp(a, "-p")) play_path = v;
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
    if (rec_path && !(share_rec = fopen(rec_path, "ab"))) { fprintf(stderr, "coop_bot: cannot write %s\n", rec_path); return 2; }
    if (play_path) share_load(play_path), share_play = true;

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
            if (host_weather >= 0 && host_weather < COOP_WEATHER_TYPES) r.weather = (uint8_t)(host_weather + 1);
            coop_net_set_local(&r);
            if (host_hour >= 0) coop_net_set_hour((float)host_hour);
            if (enemy_mode == 'r' || enemy_mode == 'f' || enemy_mode == 'c') bot_enemies(enemy_mode, enemy_hit, now_s() - start);
        }
        bot_share();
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
