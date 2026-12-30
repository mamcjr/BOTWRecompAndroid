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
//     COOP_HOST_AT=x,y,z (environment): it stands there, in the overworld; COOP_HOST_AWAY=m,s: goes m metres away and back every s seconds
//   With -H or joined as a guest, shared chests, items and progress (runtime/coop_share.inc), one phone is enough:
//     -w FILE    records every world event (EV_WORLD: a flag that turned on and where; EV_ITEM: items that came with it) the
//                phone sends, appended to FILE (raw type, length, data), and prints it
//     -p FILE    plays a recording back: each acquisition once, when the phone's Link is within 30 m of where it was got
//                (same area): the phone sets the flag, opens the chest and gets the items. -w and -p can be used together.
//     -a FILE    records every reliable event the phone sends (any type) with its time; -b FILE plays them back as the bot's own,
//                at the same pace, 5 s after it connected (a fresh start of the same save sees what it did done by the other)
//   coop_bot ... -P: speaks a PC's Savage Wind Co-op 0.7.1 (protocol 129; SAVAGEWIND_COOP_PC_ONLY=125..128 an older one) as the PC would, as a stand-in PC peer for a phone in
//     PC mode (tools/test_coop_pc_lan.sh): version 111, plain datagrams, held items with a rotation, the name packet's
//     look nibble / enemy life / death mode / respawn / share options, event 39 = revive, events 40..43, 112-byte drops. Works as
//     guest or with -H.
//   coop_bot -D [-t SECONDS]: only listens for LAN room beacons (default 5 s) and prints the rooms it hears (one line a
//     second); exit code 0 when at least one was heard, 1 otherwise.
// A guest whose name another player in the room already uses is refused by the host: the bot prints the reason and
// exits with code 3.
// Over the internet (runtime/coop_stun.inc; no server of ours: only a public STUN server, asked after -U / -S):
//     -U         ask the default STUN servers (Cloudflare, Google) for this bot's public address; -S HOST:PORT / -S2 HOST:PORT:
//                use these STUN servers instead (-S implies -U). As a host the bot prints "coop_bot: invite BOTW-...", as a
//                guest "coop_bot: reply BOTW-..." (what to send back to the host if the invite alone does not connect).
//     -I CODE    join with the host's invite code (same as the positional address: an invite is an address)
//     -R FILE    host: accept a guest's reply code (the file is read every second; "-R -": lines of stdin): sends probes to
//                the guest's addresses for 30 s so both NATs open at once
//   Every 5 s the bot also prints "wire: ..." (datagram bytes as built / sent, and frames). SAVAGEWIND_COOP_PLAIN=1 sends
//   the old unpacked form; SAVAGEWIND_COOP_V4ONLY=1 an AF_INET socket.
// The host's world for a guest (runtime/coop_session.c, coop_save.c, coop_xfer.inc: the app's own code). Saves are only read,
// except the guest's own in ROOT (use a copy); the game's files (COOP_ROMFS=<an extracted RomFS>) only for the save format.
//     -V DIR     host: offers the newest save of the save folder DIR (as the game mounts it: slots 0..7), and turns on a world
//                flag (MapTower_NN) every 4 s, sent to the guests who play in its world
//     -v ROOT OUT   guest: enters the host's world once connected: its own save ROOT, the session made in OUT/session (OUT
//                must exist); the "reboot" into it is done in place, and the bot rejoins the host
//     -e N       guest: in the session its Link earns N rupees (the session's save is edited)
//     -L SECONDS guest: leaves after that long in the session: the "reboot" back merges into ROOT; then the bot exits (code 0
//                merged, 4 not)
//     -K         with -v: only the next app start's part (after a kill): merges what is pending, says so and exits
// Build and run (Linux / WSL): sh tools/coop_bot.sh 192.168.1.4 -c P1TESTE
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "../runtime/coop_net.h"
#include "../runtime/coop_session.h"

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

// ---- -V / -v: the runtime around coop_session.c
static bool reboot_asked, save_busy;
bool g_benchmark;
bool fs_save_lock(void) { return !save_busy; }
void fs_save_unlock(void) {}
bool fs_save_pending(void) { return save_busy; }
int fs_save_slot(void) { return -1; }
uint32_t fs_save_commits(uint64_t *ns) { if (ns) *ns = 0; return 1; }
static uint32_t bot_loads;
uint32_t fs_save_loads(void) { return bot_loads; }
void rt_request_reboot(int kind) { (void)kind, reboot_asked = true; }
int rt_game_version(void) { return 190; }
bool rt_coop_wanted(void) { return true; }
uint64_t rt_coop_world_ns(void) { return 1; }
uint8_t *fs_romfs_original(const char *path, size_t *size) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", getenv("COOP_ROMFS") ? getenv("COOP_ROMFS") : ".", path);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *d = n > 0 ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) free(d), d = NULL;
    fclose(f);
    if (d) *size = (size_t)n;
    return d;
}
static const char *world_dir, *guest_root, *guest_out;
static char bot_table[1100];
static long rupees(const char *root, long add) {  // the newest slot's CurrentRupee, changed by add (-1: no save)
    CoopSaveTable t;
    char p[1300];
    if (!coop_save_table_load(bot_table, &t)) return -1;
    int slot = coop_save_newest_slot(&t, root, -1);
    const CoopSaveFlag *f = coop_save_flag(&t.game, "CurrentRupee");
    long v = -1;
    snprintf(p, sizeof p, "%s/%d/game_data.sav", root, slot);
    FILE *fp = slot >= 0 && f ? fopen(p, "r+b") : NULL;
    int32_t x;
    if (fp && !fseek(fp, 16 + 8 * (long)f->first, SEEK_SET) && fread(&x, 4, 1, fp) == 1) {
        v = x;
        if (add) x = (int32_t)(v += add), fseek(fp, 16 + 8 * (long)f->first, SEEK_SET), fwrite(&x, 4, 1, fp);
    }
    if (fp) fclose(fp);
    coop_save_table_free(&t);
    return v;
}
static void say_notice(void) {
    static unsigned seen;
    static const char *const names[COOP_SES_N_COUNT] = {"", "entered", "left", "left, nothing changed", "kept after a kill", "NOT merged", "host lost"};
    CoopSessionNotice n;
    coop_session_notice(&n);
    if (n.seq == seen) return;
    seen = n.seq;
    printf("coop_bot: session: %s (host \"%s\")\n", names[n.kind], n.host);
    fflush(stdout);
}
// each frame; false: the bot is done (*code)
static bool bot_session(bool host, double leave_s, int earn, double t, int *code) {
    static double next, flag_at = 2, in_at;
    static int flag_n, said = -1, said_err;
    static bool asked, left, earned, up_said;
    if (!world_dir && !guest_root) return true;
    if (t >= next) next = t + 0.1, coop_session_tick();
    if (host) {
        if (t >= flag_at) {
            flag_at = t + 4;
            CoopEvWorld w;
            memset(&w, 0, sizeof w);
            snprintf(w.flag, sizeof w.flag, "MapTower_%02d", flag_n++ % 15 + 1);
            w.area = 1;
            coop_session_world_flag(&w, 0);
            printf("coop_bot: session: flag %s on\n", w.flag);
            fflush(stdout);
        }
        return true;
    }
    CoopSessionStatus s;
    coop_session_status(&s);
    say_notice();
    if (s.state != said || s.error != said_err) {
        static const char *const st[] = {"off", "asking", "downloading", "preparing", "ready", "in", "leaving"};
        printf("coop_bot: session: %s%s%.0d, host \"%s\"\n", st[s.state], s.error ? ", error " : "", s.error, s.host);
        fflush(stdout);
        said = s.state, said_err = s.error;
    }
    if (!asked && s.connected && t > 2) asked = coop_session_enter();
    if (asked && s.error) { *code = 4; return false; }
    if (reboot_asked) {  // (main.c: teardown, boot)
        reboot_asked = false;
        left = s.state == COOP_SES_LEAVING;
        coop_session_boot();
        bot_loads++;  // (the game reads the save it loads)
        say_notice();
        if (coop_session_active()) in_at = t, up_said = false, printf("coop_bot: session: the game's save is %s/save_0\n", coop_session_save_dir());
        fflush(stdout);
        if (left) {
            CoopSessionNotice n;
            coop_session_notice(&n);
            printf("coop_bot: session: own save: %ld rupees\n", rupees(guest_root, 0));
            *code = n.kind == COOP_SES_N_LEFT || n.kind == COOP_SES_N_LEFT_SAME ? 0 : 4;
            return false;
        }
    }
    if (!coop_session_active()) return true;
    if (s.connected && !up_said && t - in_at > 0.5) {
        up_said = true;
        printf("coop_bot: session: rejoined the host %.1f s after the reboot\n", t - in_at);
        fflush(stdout);
    }
    if (earn && !earned && t - in_at > 1) {
        char root[1100];
        snprintf(root, sizeof root, "%s/save_0", coop_session_save_dir());
        long was = rupees(root, 0);
        earned = true;
        printf("coop_bot: session: own save %ld rupees, session %ld -> %ld\n", rupees(guest_root, 0), was, rupees(root, earn));
        fflush(stdout);
    }
    if (leave_s > 0 && t - in_at > leave_s) coop_session_leave();
    return true;
}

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
// ---- -M / -g / -O: the rest of the other player's game, for a phone that hosts and a bot that copies it
//   -M 1: the copied player's horse, remote bombs, arrows in flight, bomb blasts, ice blocks and dropped items come back as the bot's own,
//         moved by the -x / -z offset (one phone sees what it does done by the other player)
//   -g N: an enemy's arrow of power N "hits" the phone's Link every 6 s (AREAFX kind 4)
//   -O 1: every object the phone knows as its own is claimed 2 s after it was last moved, and goes round a 1 m circle
//   -M 2: only the arrows in flight (no dropped items, horse or bombs: for a game that is really played)
static int mirror, mirror_of;  // (of: the copied player - not what the other bots mirror)
static float mirror_dx, mirror_dz;
static void mirror_event(uint16_t type, const uint8_t *data, int len) {
    uint8_t d[COOP_EVENT_DATA];
    memcpy(d, data, (size_t)len);
    float *pos = NULL;
    const char *what = "";
    if (mirror == 2 && type != COOP_EV_ARROW_FLY) return;
    if (type == COOP_EV_ARROW_FLY && len == (int)sizeof(CoopArrowFly)) {
        CoopArrowFly *a = (CoopArrowFly *)d;
        a->id ^= 0x40000000u | (uint32_t)(coop_net_my_id() & 3) << 28, pos = a->pos,  // (each bot its own)
        what = a->flags == COOP_ARROW_FLY_SHOT ? "arrow shot" : "arrow stop";
    } else if (type == COOP_EV_THROW_FLY && len == (int)sizeof(CoopThrowFly)) {
        CoopThrowFly *t = (CoopThrowFly *)d;  // (a weapon's id: the mirrored drop's)
        t->id = (t->id & COOP_DROP_ID) | (uint32_t)(coop_net_my_id() & 7) << 26 | (t->id & 0x03ffffffu);
        pos = t->pos, what = t->op == COOP_THROW_SHOT ? "throw" : t->op == COOP_THROW_MOVE ? "throw move" : "throw stop";
    } else if (type == COOP_EV_AREAFX && len == (int)sizeof(CoopAreaFx) && d[0] == COOP_AREAFX_BOMB) {
        pos = ((CoopAreaFx *)d)->pos, what = "bomb blast";
    } else if ((type == COOP_EV_DROP && len == (int)sizeof(CoopDrop)) || (type == COOP_EV_DROP + 1 && len == (int)sizeof(CoopDropGone))) {
        uint32_t id;  // (the same item, as one the bot dropped)
        memcpy(&id, d, 4);
        id = 0x80000000u | (uint32_t)(coop_net_my_id() & 7) << 26 | (id & 0x03ffffffu);
        memcpy(d, &id, 4);
        if (type == COOP_EV_DROP) pos = ((CoopDrop *)d)->pos;
        what = type == COOP_EV_DROP ? "drop" : "drop gone";
    } else if (type == COOP_EV_ICE && len == (int)sizeof(CoopIce)) {
        CoopIce *i = (CoopIce *)d;
        i->id = (i->id & ~0x40000000u) ^ 0x00100000u;  // (ours: not the host's bit)
        i->m[3] += mirror_dx, i->m[11] += mirror_dz;
        what = i->kind == COOP_ICE_CREATE ? "ice block" : "ice block gone";
    } else return;
    if (pos) pos[0] += mirror_dx, pos[2] += mirror_dz;
    bool ok = coop_net_send_event(type, d, len);
    printf("coop_bot: mirrored %s%s\n", what, ok ? "" : " (not sent)");
    fflush(stdout);
}
// -J N: the bot rides a made-up horse (GameRomHorse01 with mane, saddle and reins) playing horse AS N (50 = Wait, 35 = Move_Gear2)
static void bot_horse(const CoopState *s, int as) {
    CoopHorse h;
    memset(&h, 0, sizeof h);
    h.flags = COOP_HORSE_SHOWN | COOP_HORSE_RIDDEN | COOP_HORSE_REL_SADDLE | COOP_HORSE_HAND_L | COOP_HORSE_HAND_R;
    snprintf(h.body, sizeof h.body, "GameRomHorse01");
    snprintf(h.mane, sizeof h.mane, "Horse_Link_Mane");
    snprintf(h.saddle, sizeof h.saddle, "GameRomHorseSaddle_00");
    snprintf(h.reins, sizeof h.reins, "GameRomHorseReins_00");
    float a = s->yaw * 0.017453293f, c = cosf(a), n = sinf(a);
    const float m[12] = {c, 0, n, s->pos[0], 0, 1, 0, s->pos[1], -n, 0, c, s->pos[2]};
    memcpy(h.mtx, m, sizeof h.mtx);
    const float r[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    memcpy(h.rel, r, sizeof h.rel);
    h.as[0] = (uint8_t)as, h.seq[0] = 1;
    coop_net_set_horse(&h);
}
static void bot_mirror(int follow) {
    CoopHorse h;
    CoopBomb b[COOP_BOMBS];
    double age = 0;
    coop_net_view(follow);
    bool hh = coop_net_remote_horse(&h, &age) && age < 2 && h.flags, hb = coop_net_remote_bombs(b, &age) && age < 2;
    coop_net_view(-1);
    if (hh) h.mtx[3] += mirror_dx, h.mtx[11] += mirror_dz;
    coop_net_set_horse(hh ? &h : NULL);
    if (hb) for (int i = 0; i < COOP_BOMBS; i++) if (b[i].kind) b[i].pos[0] += mirror_dx, b[i].pos[2] += mirror_dz;
    coop_net_set_bombs(b, hb ? COOP_BOMBS : 0);
}
static void bot_arrow_hit(int follow, int power) {
    static double next;
    if (now_s() < next) return;
    next = now_s() + 6;
    CoopState r;
    double age = 0;
    coop_net_view(follow);
    bool ok = coop_net_get_remote(&r, &age) && age < 2;
    coop_net_view(-1);
    if (!ok) return;
    CoopAreaFx fx = {.kind = COOP_AREAFX_FOE_ARROW, .damage = (int16_t)power, .dir = {1, 0, 0}};
    memcpy(fx.pos, r.pos, sizeof fx.pos);
    fx.pos[1] += 1;
    ok = coop_net_send_event_to(follow, COOP_EV_AREAFX, &fx, sizeof fx);
    printf("coop_bot: enemy arrow of %d at the phone's Link%s\n", power, ok ? "" : " (not sent)");
    fflush(stdout);
}
//   -Y S: every S seconds an ice block of the bot's 4 m from the phone's Link, gone after half of that
//   -o HASH: the bot owns that object (a hash the phone logs) and moves it round 4 m from the phone's Link
//   -B S (host): after S seconds a red evening, 10 s later the blood moon's count goes up
static void bot_ice(int follow, double every) {
    static double next, gone;
    static CoopIce ice;
    double t = now_s();
    if (gone && t >= gone) {
        ice.kind = COOP_ICE_GONE, gone = 0;
        printf("coop_bot: ice block gone%s\n", coop_net_send_event(COOP_EV_ICE, &ice, sizeof ice) ? "" : " (not sent)"), fflush(stdout);
    }
    if (t < next) return;
    next = t + every;
    CoopState r;
    double age = 0;
    coop_net_view(follow);
    bool ok = coop_net_get_remote(&r, &age) && age < 2;
    coop_net_view(-1);
    if (!ok || coop_net_my_id() <= 0) return;
    static uint32_t count;
    memset(&ice, 0, sizeof ice);
    ice.id = COOP_ICE_ID | (uint32_t)coop_net_my_id() << 26 | ++count;
    ice.area = r.area, ice.kind = COOP_ICE_CREATE;
    ice.m[0] = ice.m[5] = ice.m[10] = 1;
    float d[3] = {4, 0, 0};
    if (getenv("COOP_ICE_SCAN")) {  // (water is somewhere east: 80 spots, one after the other)
        int n = (int)(count - 1) % 80;
        d[0] = 10 + 5 * (n % 5), d[1] = -3 - 2 * (n / 20), d[2] = -20 + 10 * (n / 5 % 4);
    }
    ice.m[3] = r.pos[0] + d[0], ice.m[7] = r.pos[1] + d[1], ice.m[11] = r.pos[2] + d[2];
    gone = t + every / 2;
    printf("coop_bot: ice block%s\n", coop_net_send_event(COOP_EV_ICE, &ice, sizeof ice) ? "" : " (not sent)"), fflush(stdout);
}
// COOP_SWITCH=HASH: a floor switch the bot stands on for 10 s of every 20; COOP_SWITCHHIT=HASH: a hit switch (crystal) it
// turns on and off, every 8 s (coop_switches.inc's events 5 and 6, in the copied player's area)
static void bot_switches(int follow) {
    static double next_step, next_hit, start;
    static bool pressed, hit;
    const char *step = getenv("COOP_SWITCH"), *hits = getenv("COOP_SWITCHHIT");
    if (!step && !hits) return;
    CoopState r;
    double age = 0, t = now_s();
    coop_net_view(follow);
    bool ok = coop_net_get_remote(&r, &age) && age < 2;
    coop_net_view(-1);
    if (!ok || coop_net_my_id() < 0) return;
    if (!start) start = t, next_hit = t + 8;
    struct { uint32_t hash, area; uint8_t on, pad[3]; } e = {0, r.area, 0, {0}};
    bool down = fmod(t - start, 20) < 10;
    if (step && (down != pressed || (down && t >= next_step))) {
        e.hash = (uint32_t)strtoul(step, NULL, 0), e.on = down;
        bool sent = coop_net_send_event(5, &e, sizeof e);
        if (down != pressed) printf("coop_bot: switch %u %s%s\n", e.hash, down ? "pressed" : "released", sent ? "" : " (not sent)"), fflush(stdout);
        pressed = down, next_step = t + 2;
    }
    if (hits && t >= next_hit) {
        hit = !hit, next_hit = t + 8;
        e.hash = (uint32_t)strtoul(hits, NULL, 0), e.on = hit;
        bool sent = coop_net_send_event(6, &e, sizeof e);
        printf("coop_bot: hit switch %u %s%s\n", e.hash, hit ? "on" : "off", sent ? "" : " (not sent)"), fflush(stdout);
    }
}
static void bot_own_object(int follow, uint32_t hash) {
    static float base[3];
    static bool have;
    static double t0;
    CoopState r;
    double age = 0;
    coop_net_view(follow);
    bool ok = coop_net_get_remote(&r, &age) && age < 2;
    coop_net_view(-1);
    if (!ok) return;
    if (!have) memcpy(base, r.pos, sizeof base), t0 = now_s(), have = true;
    float a = (float)(now_s() - t0);
    CoopObject o = {.hash = hash, .gen = 50, .flags = COOP_OBJ_OWNED, .rot = {0, 0, 0, 1}};
    o.pos[0] = base[0] + 4 * sinf(a * 0.5f), o.pos[1] = base[1] + 1.5f, o.pos[2] = base[2] + 4 * cosf(a * 0.5f);
    o.vel[0] = 2 * cosf(a * 0.5f), o.vel[2] = -2 * sinf(a * 0.5f);
    static int frozen = -1;
    int fr = getenv("COOP_OBJ_STASIS") && fmodf(a, 14) < 7;  // (7 s held by its Stasis, 7 s moved)
    if (fr) {
        o.pos[0] = base[0], o.pos[1] = base[1] + 1.5f, o.pos[2] = base[2] + 4;
        o.vel[0] = o.vel[1] = o.vel[2] = 0, o.flags |= COOP_OBJ_STASIS;
    }
    if (fr != frozen) frozen = fr, printf("coop_bot: object %u %s\n", hash, fr ? "frozen by Stasis" : "moved"), fflush(stdout);
    if (getenv("COOP_OBJ_ROLL")) {  // (rolls 10 m to a stop and back, that many metres south of the player, turning as a 1.2 m ball does)
        float t = fmodf(a, 14), u = fmodf(t, 7), d = 0, v = 0;
        if (u < 5) d = 10 * (1 - (1 - u / 5) * (1 - u / 5)), v = 4 * (1 - u / 5);
        else d = 10;
        if (t >= 7) d = 10 - d, v = -v;
        float h = d / 1.2f / 2;  // (half its angle, round z: it moves along x)
        o.flags = COOP_OBJ_OWNED;
        o.pos[0] = base[0] + d - 5, o.pos[1] = base[1] + 1.3f, o.pos[2] = base[2] + (float)atof(getenv("COOP_OBJ_ROLL"));
        o.vel[0] = v, o.vel[1] = o.vel[2] = 0;
        o.rot[0] = o.rot[1] = 0, o.rot[2] = sinf(-h), o.rot[3] = cosf(h);
    }
    coop_net_set_objects(&o, 1);
}
static void bot_objects(void) {
    static CoopObject mine[COOP_OBJ_MAX];
    static double moved_at[COOP_OBJ_MAX], since[COOP_OBJ_MAX];
    static float base[COOP_OBJ_MAX][3];
    static bool own[COOP_OBJ_MAX];
    static int n;
    CoopObject got[64];
    double t = now_s();
    int m = coop_net_remote_objects(got, 64, 3.0);
    for (int i = 0; i < m; i++) {
        int k = 0;
        while (k < n && mine[k].hash != got[i].hash) k++;
        if (k == n) {
            if (n == COOP_OBJ_MAX) continue;
            mine[n] = got[i], since[n] = t, moved_at[n] = t, own[n] = false, n++;
            printf("coop_bot: object %u from the phone at %.1f %.1f %.1f\n", got[i].hash, got[i].pos[0], got[i].pos[1], got[i].pos[2]);
            fflush(stdout);
            continue;
        }
        if (own[k]) continue;
        float d = fabsf(got[i].pos[0] - mine[k].pos[0]) + fabsf(got[i].pos[1] - mine[k].pos[1]) + fabsf(got[i].pos[2] - mine[k].pos[2]);
        if (d > 0.02f) moved_at[k] = t;
        mine[k] = got[i];
        if (t - moved_at[k] > 2) {
            own[k] = true, since[k] = t;
            memcpy(base[k], got[i].pos, sizeof base[k]);
            mine[k].gen++;
            printf("coop_bot: object %u claimed\n", mine[k].hash);
            fflush(stdout);
        }
    }
    CoopObject out[COOP_OBJ_MAX];
    int o = 0;
    for (int k = 0; k < n; k++) {
        if (!own[k]) continue;
        if (t - since[k] > 12) { own[k] = false, moved_at[k] = t; continue; }  // (let go: it rests where it is)
        float a = (float)(t - since[k]);
        mine[k].pos[0] = base[k][0] + sinf(a), mine[k].pos[2] = base[k][2] + 1 - cosf(a);
        mine[k].flags |= COOP_OBJ_OWNED;
        out[o++] = mine[k];
    }
    coop_net_set_objects(out, o);
}

// -a / -b: every event, raw: {double time, u16 type, u16 length, data}
static FILE *all_rec, *all_play;
static void bot_play_all(void) {
    static double t0, first;
    static struct { double t; uint16_t type, len; uint8_t data[COOP_EVENT_DATA]; } e;
    static bool have;
    static int sent, refused;
    if (!all_play || coop_net_partner_id() < 0) return;
    double t = now_s();
    if (!t0) t0 = t + 5;
    while (t >= t0) {
        if (!have) {
            if (fread(&e.t, 8, 1, all_play) != 1 || fread(&e.type, 2, 1, all_play) != 1 || fread(&e.len, 2, 1, all_play) != 1 ||
                e.len > COOP_EVENT_DATA || fread(e.data, 1, e.len, all_play) != e.len) {
                printf("coop_bot: played %d events (%d not sent)\n", sent, refused), fflush(stdout);
                fclose(all_play), all_play = NULL;
                return;
            }
            have = true;
            if (!first) first = e.t;
        }
        if (t - t0 < e.t - first) return;
        bool ok = coop_net_send_event(e.type, e.data, e.len);
        ok ? sent++ : refused++;
        printf("coop_bot: played event %u (%u bytes)%s\n", e.type, e.len, ok ? "" : " (not sent)"), fflush(stdout);
        have = false;
    }
}
static void bot_share(void) {
    static double next;
    uint16_t type;
    int len, origin;
    uint8_t data[COOP_EVENT_DATA];
    bot_play_all();
    if (!share_rec && !share_play && !mirror && !all_rec) return;
    while (coop_net_next_event_from(&type, data, &len, &origin)) {
        if (mirror && origin == mirror_of) mirror_event(type, data, len);
        if (all_rec) {
            double t = now_s();
            uint16_t l = (uint16_t)len;
            fwrite(&t, 8, 1, all_rec), fwrite(&type, 2, 1, all_rec), fwrite(&l, 2, 1, all_rec), fwrite(data, 1, l, all_rec), fflush(all_rec);
            printf("coop_bot: event %u (%d bytes) from player %d\n", type, len, origin), fflush(stdout);
        }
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

// ---- -U / -S / -R: the internet part (invite and reply codes, status changes printed once each)
static bool inet_on;
static const char *reply_src;  // -R: a file, or "-" for stdin
static void bot_internet(bool host, double t) {
    static double next, next_reply;
    static char last_status[512], last_code[512], last_reply[512];
    if (inet_on && t >= next) {
        next = t + 1;
        CoopInternetStatus st;
        coop_net_internet_status(&st);
        static const char *const st_name[] = {"idle", "asking", "ready", "failed"};
        static const char *const pr_name[] = {"-", "probing", "connected", "no answer yet"};
        static const char *const via_name[] = {"-", "public IPv4", "IPv6", "LAN"};
        char line[512];
        snprintf(line, sizeof line, "STUN %s, public %s, IPv6 %s, LAN %s, NAT %s", st_name[st.state], st.pub4[0] ? st.pub4 : "?",
                 st.pub6[0] ? st.pub6 : "none", st.lan4[0] ? st.lan4 : "?", st.nat_hard ? "hard (symmetric)" : st.nat_unknown ? "unknown" : "ok");
        if (st.probe) {
            char more[128];
            snprintf(more, sizeof more, ", probing: %s via %s %d ms", pr_name[st.probe], via_name[st.via], st.rtt_ms);
            strncat(line, more, sizeof line - strlen(line) - 1);
        }
        if (st.punch_s) {
            char more[64];
            snprintf(more, sizeof more, ", punching %d s", st.punch_s);
            strncat(line, more, sizeof line - strlen(line) - 1);
        }
        if (strcmp(line, last_status)) printf("coop_bot: %s\n", line), snprintf(last_status, sizeof last_status, "%s", line);
        if (st.state == COOP_INET_READY || st.state == COOP_INET_FAILED) {
            char code[256];
            bool ok = host ? coop_net_invite(code, sizeof code) : coop_net_reply(code, sizeof code);
            if (ok && strcmp(code, last_code)) {
                printf("coop_bot: %s %s\n", host ? "invite" : "reply", code);
                snprintf(last_code, sizeof last_code, "%s", code);
            }
        }
        fflush(stdout);
    }
    if (reply_src && host) {  // (the guest's reply code, from a file or stdin)
        char buf[512] = "";
        if (!strcmp(reply_src, "-")) {
            fd_set fds;
            struct timeval tv = {0, 0};
            FD_ZERO(&fds);
            FD_SET(0, &fds);
            if (select(1, &fds, NULL, NULL, &tv) > 0 && !fgets(buf, sizeof buf, stdin)) reply_src = NULL;
        } else if (t >= next_reply) {
            next_reply = t + 1;
            FILE *f = fopen(reply_src, "r");
            if (f) {
                size_t n = fread(buf, 1, sizeof buf - 1, f);
                buf[n] = 0;
                fclose(f);
            }
        }
        if (strstr(buf, "BOTW-") && strcmp(buf, last_reply)) {
            snprintf(last_reply, sizeof last_reply, "%s", buf);
            printf("coop_bot: reply code %s\n", coop_net_accept_reply(buf) ? "accepted: probing the guest's addresses" : "refused");
            fflush(stdout);
        }
    }
}

// ---- -P: the bot speaks to a PC's Savage Wind Co-op 0.6 (protocol 125) as the PC would: our net layer in PC mode with
// SAVAGEWIND_COOP_PC_QUIRKS=1 (runtime/coop_net.c: version 111, held items with a rotation quaternion, the host's enemy life /
// death mode, respawn, share options, a look index, an armor dye) plus what only a PC sends as events: COOP_EV_REVIVE (event 39,
// 16 B), events 40..43 and a 112-byte CoopDrop (event 10, with an orientation, a speed and a spin). It also holds an item and wears an armor piece, and sends one enemy. Every 5 s it prints
// what a PC sent that had to be translated ("PC: ...").
static bool pc_bot, mixed_fixture;
static void pc_dress(CoopState *s) {
    snprintf(s->held[0].name, sizeof s->held[0].name, "Item_Fruit_A");
    s->held[0].pos[0] = 0.1f, s->held[0].pos[1] = 0.2f, s->held[0].pos[2] = 0.3f, s->held[0].scale = 1.0f;
    if (!s->armor[0][0]) snprintf(s->armor[0], sizeof s->armor[0], "Armor_001_Head");
}
static void pc_events(double t) {
    static double next, next_say;
    if (!pc_bot && t >= next) {  // (a phone in PC mode: ours, which the net layer translates / swallows)
        next = t + 2;
        CoopDrop d;
        memset(&d, 0, sizeof d);
        d.id = COOP_DROP_ID | 0x4000000u | 78, d.area = 1, d.pos[0] = 4, d.pos[1] = 1, d.pos[2] = 5, d.life = -1, d.flags = COOP_DROP_F_MOVING;
        snprintf(d.name, sizeof d.name, "Item_Fruit_A");
        coop_net_send_event(COOP_EV_DROP, &d, (int)sizeof d);  // (80 B: the PC gets 92)
        CoopThrowFly tf;
        memset(&tf, 0, sizeof tf);
        tf.id = COOP_DROP_ID | 5, tf.area = 1, tf.what = COOP_THROW_WEAPON, tf.op = COOP_THROW_SHOT, tf.gravity = -9.8f, tf.q[3] = 32767;
        snprintf(tf.name, sizeof tf.name, "Weapon_Spear_001");
        coop_net_send_event(COOP_EV_THROW_FLY, &tf, (int)sizeof tf);  // (event 39: swallowed, the PC's 39 is a revive)
    }
    if (pc_bot && t >= next) {
        next = t + 2;
        uint8_t rev[16] = {1 /* DOWNED */, 0, 20, 0};  // (COOP_REVIVE_EV_DOWNED, target 0, 20 s, pad 0, pos)
        float pos[3] = {1, 2, 3};
        memcpy(rev + 4, pos, sizeof pos);
        coop_net_send_event(39, rev, (int)sizeof rev);
        // (0.3.5's CoopDrop, 112 B: id, area, pos[3], rot[4] (a unit quaternion), life, flags + pad[3], name[48], vel[3], angvel[3] (int16,
        // rad/s * 256), pad2)
        uint8_t drop[112];
        memset(drop, 0, sizeof drop);
        uint32_t id = COOP_DROP_ID | 0x4000000u | 77, area = 1;
        float dpos[3] = {4, 1, 5}, rot[4] = {0, 0.38268343f, 0, 0.92387953f};  // (45 degrees about up)
        int32_t life = -1;
        memcpy(drop, &id, 4), memcpy(drop + 4, &area, 4), memcpy(drop + 8, dpos, 12), memcpy(drop + 20, rot, 16);
        memcpy(drop + 36, &life, 4);
        drop[40] = COOP_DROP_F_MOVING;
        snprintf((char *)drop + 44, COOP_DROP_NAME, "Item_Fruit_A");
        float vel[3] = {1.5f, -2, 0.5f};
        int16_t angvel[3] = {256, -512, 0};
        memcpy(drop + 92, vel, sizeof vel), memcpy(drop + 104, angvel, sizeof angvel);
        coop_net_send_event(COOP_EV_DROP, drop, (int)sizeof drop);
        // (events 40 SHAREDINV, 41 REST, 42 SHAREDINV_DISH, 43 KOROK: a phone acknowledges and ignores them; their bytes do not matter)
        uint8_t other[68];
        memset(other, 0, sizeof other);
        coop_net_send_event(40, other, 60);
        coop_net_send_event(41, other, 4);
        coop_net_send_event(42, other, 68);
        coop_net_send_event(43, other, 24);
        CoopEnemyDamage e;
        memset(&e, 0, sizeof e);
        e.hash = 0xBEEF01, e.damage = 5, e.flags = COOP_ENEMY_POS | COOP_ENEMY_LOADED, e.pos[1] = 1, e.rot[3] = 1;
        snprintf(e.as, sizeof e.as, "Wait");
        coop_net_set_enemies(&e, 1);
    }
    if (t >= next_say) {
        next_say = t + 5;
        char nm[COOP_NAME_LEN];
        CoopPcSeen s;
        coop_net_pc_seen(&s);
        CoopEnemyDamage en[4];
        double age[4];
        int ne = coop_net_enemies_of(0, en, age, 4) + coop_net_enemies_of(1, en, age, 4);
        printf("coop_bot: PC: pc mode %d, names:", coop_net_pc_mode());
        for (int i = 0; i < 2; i++) printf(" %d=%s", i, coop_net_player_name(i, nm, sizeof nm) ? nm : "-");
        printf("; seen: look bits %u, held rotations %u, armor dyes %u, host settings %u, revive events ignored %u, drops with speed %u, new events ignored %u; remote enemies %d\n",
               s.looks, s.held_rot, s.dye, s.settings, s.revive_events, s.drops, s.ignored_events, ne);
        fflush(stdout);
    }
}

// ---- COOP_LOOK=SEED: a look of its own instead of the copied player's: random clothes (head, upper, lower), and a random
// weapon (of the kind the copied player carries: it is where he has it), shield and bow. The names come from the overlay's
// lists (COOP_LISTS=<folder with coop_armor.txt and coop_gear.txt>). COOP_SIDE=METRES: in line with the copied player, that
// far to his right (negative: left).
static char look_armor[COOP_ARMOR_SLOTS][32], look_gear[3][3][32];  // (weapons: sword, two-handed, spear; [1] shield; [2] bow)
static int look_on = -1;
static float side_dx, side_dz;
static int look_pick(const char *dir, const char *file, const char *prefix, const char *suffix, char out[32]) {
    char path[256], line[96];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        size_t lp = strlen(prefix), ls = strlen(suffix), l = strlen(line);
        if (l != lp + 3 + ls || strncmp(line, prefix, lp) || strcmp(line + lp + 3, suffix)) continue;
        if (strspn(line + lp, "0123456789") < 3 || (!strncmp(line, "Dm_CoopW_", 9) && line[lp] == '5')) continue;  // (5xx: the skeletons' arms)
        if (rand() % ++n) continue;  // (each of the n seen so far is as likely)
        snprintf(out, 32, "%.31s", line);
    }
    fclose(f);
    return n;
}
static void look_load(void) {
    const char *e = getenv("COOP_LOOK"), *dir = getenv("COOP_LISTS") ? getenv("COOP_LISTS") : ".";
    look_on = e != NULL;
    if (!e) return;
    srand((unsigned)strtoul(e, NULL, 0) * 2654435761u + 7);
    static const char *const slot[COOP_ARMOR_SLOTS] = {"_Head", "_Upper", "_Lower"};
    char t[32];
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
        if (look_pick(dir, "coop_armor.txt", "Dm_CoopA_Armor_", slot[i], t)) snprintf(look_armor[i], 32, "%s", t + strlen("Dm_CoopA_"));
    static const char *const kinds[5] = {"Sword", "Lsword", "Spear", "Shield", "Bow"};
    for (int i = 0; i < 5; i++) {
        char pre[32];
        snprintf(pre, sizeof pre, "Dm_CoopW_%s_", kinds[i]);
        char *out = i < 3 ? look_gear[0][i] : look_gear[i - 2][0];
        if (look_pick(dir, "coop_gear.txt", pre, "", t)) snprintf(out, 32, "Weapon_%.20s", t + strlen("Dm_CoopW_"));
    }
    printf("coop_bot: look: %s, %s, %s; %s / %s / %s, %s, %s\n", look_armor[0], look_armor[1], look_armor[2], look_gear[0][0], look_gear[0][1],
           look_gear[0][2], look_gear[1][0], look_gear[2][0]);
    fflush(stdout);
}
static void look_apply(CoopState *s) {
    if (look_on < 0) look_load();
    const char *side = getenv("COOP_SIDE");
    if (side) {
        float m = (float)atof(side), a = s->yaw * 3.14159265f / 180.0f;
        side_dx = -cosf(a) * m, side_dz = sinf(a) * m;
        s->pos[0] += side_dx, s->pos[2] += side_dz;
    }
    if (!look_on) return;
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
        if (look_armor[i][0]) snprintf(s->armor[i], sizeof s->armor[i], "%s", look_armor[i]);
    for (int k = COOP_GEAR_WEAPON; k <= COOP_GEAR_BOW; k++) {
        CoopGear *g = &s->gear[k];
        if (strncmp(g->name, "Weapon_", 7)) continue;
        int kind = !strncmp(g->name, "Weapon_Lsword_", 14) ? 1 : !strncmp(g->name, "Weapon_Spear_", 13) ? 2 : 0;
        const char *n = k == COOP_GEAR_WEAPON ? look_gear[0][kind] : look_gear[k][0];
        if (!n[0]) continue;
        memset(g->name, 0, sizeof g->name);
        snprintf(g->name, sizeof g->name, "%s", n);
        memset(g->pad, 0, sizeof g->pad);
        if (g->bone == COOP_BONE_WEAPON_R || g->bone == COOP_BONE_WEAPON_L) {  // (in the hand: as every weapon sits there; the copied one's own offset is not this one's)
            static const float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            memcpy(g->rel, unit, sizeof unit);
        }
    }
    if (!strncmp(s->weapon, "Weapon_", 7)) memset(s->weapon, 0, sizeof s->weapon), snprintf(s->weapon, sizeof s->weapon, "%s", s->gear[COOP_GEAR_WEAPON].name);
}

int main(int argc, char **argv) {
    const char *peer = NULL, *code = "", *name = "Bot", *host_port = NULL, *room = NULL;
    int follow = 0, delay = 15;
    float dx = 1.5f, dz = 0;
    double seconds = 0, hold = 0, host_hour = -1;
    char enemy_mode = 0;
    int enemy_hit = 0, host_weather = -1, arrow_hit = 0, horse_as = 0;
    bool objects = false;
    double ice_every = 0, moon_at = 0;
    uint32_t own_hash = 0;
    bool discover = false, start_only = false;
    double leave_s = 0;
    int earn = 0, exit_code = 0;
    const char *rec_path = NULL, *play_path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (a[0] != '-') { peer = a; continue; }
        if (!strcmp(a, "-D")) { discover = true; continue; }
        if (!strcmp(a, "-U")) { inet_on = true; continue; }
        if (!strcmp(a, "-K")) { start_only = true; continue; }
        if (!strcmp(a, "-P")) { pc_bot = true; continue; }
        if (!strcmp(a, "-v")) {
            if (i + 2 >= argc) { fprintf(stderr, "coop_bot: -v needs a save folder and an output folder\n"); return 2; }
            guest_root = argv[++i], guest_out = argv[++i];
            continue;
        }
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
        else if (!strcmp(a, "-a")) all_rec = fopen(v, "wb");
        else if (!strcmp(a, "-b")) all_play = fopen(v, "rb");
        else if (!strcmp(a, "-M")) mirror = atoi(v);
        else if (!strcmp(a, "-g")) arrow_hit = atoi(v);
        else if (!strcmp(a, "-J")) horse_as = atoi(v);
        else if (!strcmp(a, "-Y")) ice_every = atof(v);
        else if (!strcmp(a, "-o")) own_hash = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "-B")) moon_at = atof(v);
        else if (!strcmp(a, "-O")) objects = atoi(v) != 0;
        else if (!strcmp(a, "-I")) peer = v;
        else if (!strcmp(a, "-S")) setenv("SAVAGEWIND_COOP_STUN", v, 1), inet_on = true;
        else if (!strcmp(a, "-S2")) setenv("SAVAGEWIND_COOP_STUN2", v, 1);
        else if (!strcmp(a, "-R")) reply_src = v;
        else if (!strcmp(a, "-V")) world_dir = v;
        else if (!strcmp(a, "-e")) earn = atoi(v);
        else if (!strcmp(a, "-L")) leave_s = atof(v);
        else { fprintf(stderr, "coop_bot: unknown option %s\n", a); return 2; }
    }
    if (world_dir || guest_root) {
        snprintf(bot_table, sizeof bot_table, "%s", getenv("COOP_TABLE") ? getenv("COOP_TABLE") : "/tmp/coop_bot_save_table.bin");
        coop_session_paths(guest_root ? guest_root : world_dir, guest_out ? guest_out : "/tmp/coop_bot_session", bot_table);
        coop_session_boot();  // (an app start: what a killed run left is merged back here)
        say_notice();
        if (start_only) {
            CoopSessionNotice n;
            coop_session_notice(&n);
            printf("coop_bot: session: own save: %ld rupees\n", rupees(guest_root ? guest_root : world_dir, 0));
            return n.kind == COOP_SES_N_FAILED ? 4 : 0;
        }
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
        char peer_s[160];
        snprintf(peer_s, sizeof peer_s, strchr(peer, ':') || coop_net_is_invite(peer) ? "%s" : "%s:47000", peer);
        setenv("SAVAGEWIND_COOP_PEER", peer_s, 1);
        unsetenv("SAVAGEWIND_COOP_PORT");
    }
    setenv("SAVAGEWIND_COOP_CODE", code, 1);
    mixed_fixture = getenv("COOP_BOT_MIXED_FIXTURE") != NULL;
    // (ENEMYHP) COOP_BOT_ENEMYHP=N: as a host, N % more enemy life per extra player in its name packets (the phone guests apply it)
    if (getenv("COOP_BOT_ENEMYHP")) coop_net_set_enemy_hp(atoi(getenv("COOP_BOT_ENEMYHP")));
    if (pc_bot) setenv("SAVAGEWIND_COOP_PC", "1", 1), setenv("SAVAGEWIND_COOP_PC_QUIRKS", "1", 1);
    setenv("SAVAGEWIND_COOP_NAME", name, 1);
    if (room) setenv("SAVAGEWIND_COOP_ROOM", room, 1);
    else unsetenv("SAVAGEWIND_COOP_ROOM");
    signal(SIGINT, on_signal), signal(SIGTERM, on_signal);
    coop_net_init();
    if (!coop_net_on()) { fprintf(stderr, "coop_bot: the network did not start\n"); return 1; }
    if (rec_path && !(share_rec = fopen(rec_path, "ab"))) { fprintf(stderr, "coop_bot: cannot write %s\n", rec_path); return 2; }
    if (play_path) share_load(play_path), share_play = true;
    if (inet_on) coop_net_internet(true);

    // 30 frames a second, like the game: the copied player's state goes into a ring, the bot sends the one `delay`
    // frames old (the copied player's AS tree with it, so its animation stays in step with its position)
    const double frame = 1.0 / 30;
    double start = now_s(), next = start, said = start;
    long frames = 0, filled = 0;
    int id_said = -2;
    const char *remove_at = getenv("COOP_BOT_REMOVE_FIRST");
    bool remove_sent = false;
    while (!stop && (seconds <= 0 || now_s() - start < seconds)) {
        CoopState r;
        CoopAsTree t;
        double age = 0, tage = 0;
        if (host_port) {  // (self-test host: a figure walking a circle, a turn every 6 s)
            memset(&r, 0, sizeof r);
            float a = (float)(frames % 180) / 180.0f * 6.2831853f;
            r.pos[0] = 3 * cosf(a), r.pos[2] = 3 * sinf(a), r.yaw = -a * 57.29578f, r.speed = 3.1f, r.area = 1;
            r.flags = COOP_FLAG_IN_WORLD;  // (else a phone's guest waits for it on its title screen)
            const char *at = getenv("COOP_HOST_AT");  // "x,y,z": it stands there, in the overworld
            if (at && sscanf(at, "%f,%f,%f", &r.pos[0], &r.pos[1], &r.pos[2]) == 3) {
                uint32_t crc = ~0u;
                for (const char *c = "MainField"; *c; c++) {
                    crc ^= (uint8_t)*c;
                    for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (0xedb88320u & -(crc & 1));
                }
                r.area = ~crc, r.yaw = 0, r.speed = 0;
                float away, every;  // COOP_HOST_AWAY "m,s": it goes that many metres north and comes back, every s seconds
                const char *aw = getenv("COOP_HOST_AWAY");
                if (aw && sscanf(aw, "%f,%f", &away, &every) == 2 && every > 0 && (int)((now_s() - start) / every) % 2) r.pos[2] -= away;
            }
            if (moon_at > 0) {
                double mt = now_s() - start;
                r.moon_day = mt >= moon_at && mt < moon_at + 10 ? COOP_MOON_DAY_ON : COOP_MOON_DAY_OFF;
                r.bloodmoon = mt >= moon_at + 10 ? 1 : 0;
                static uint16_t said;
                if (r.bloodmoon != said) said = r.bloodmoon, printf("coop_bot: blood moon %u\n", said), fflush(stdout);
            }
            if (host_weather >= 0 && host_weather < COOP_WEATHER_TYPES) r.weather = (uint8_t)(host_weather + 1);
            if (coop_net_pc_mode() || mixed_fixture) pc_dress(&r);
            coop_net_set_local(&r);
            if (host_hour >= 0) coop_net_set_hour((float)host_hour);
            if (enemy_mode == 'r' || enemy_mode == 'f' || enemy_mode == 'c') bot_enemies(enemy_mode, enemy_hit, now_s() - start);
        }
        mirror_dx = dx + side_dx, mirror_dz = dz + side_dz, mirror_of = follow;
        bot_share();
        if (coop_net_pc_mode() || mixed_fixture) pc_events(now_s() - start);
        if (mirror == 1 && !host_port && !horse_as) bot_mirror(follow);
        if (arrow_hit > 0 && !host_port) bot_arrow_hit(follow, arrow_hit);
        if (objects && !host_port) bot_objects();
        if (own_hash && !host_port) bot_own_object(follow, own_hash);
        if (!host_port) bot_switches(follow);
        if (ice_every > 0 && !host_port) bot_ice(follow, ice_every);
        bot_internet(host_port != NULL, now_s() - start);
        if (!bot_session(host_port != NULL, leave_s, earn, now_s() - start, &exit_code)) break;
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
            look_apply(&s);
            s.weather = 0, s.moon_day = COOP_MOON_DAY_UNKNOWN, s.bloodmoon = 0;  // (only the host's count)
            memset(&s.stasisfx, 0, sizeof s.stasisfx);
            // (COOP_STASISFOE=HASH: the bot's Stasis holds that enemy for 5 s of every 12: coop_stasisfoe.inc)
            const char *sfoe = getenv("COOP_STASISFOE");
            double sf = now_s() - start;
            if (sfoe && sf > 4 && fmod(sf - 4, 12) < 5) {
                s.stasisfx.hash = (uint32_t)strtoul(sfoe, NULL, 0), s.stasisfx.serial = (uint16_t)(1 + (int)((sf - 4) / 12));
                s.stasisfx.foe_ticks = (uint8_t)(150 - (int)(fmod(sf - 4, 12) * 30));
            }
            if (coop_net_pc_mode() || mixed_fixture) pc_dress(&s);
            coop_net_set_local(&s);
            if (hist_tree[j]) coop_net_set_astree(&hist_t[j]);
            if (horse_as > 0) bot_horse(&s, horse_as);
            held = s, held_ok = true, held_tree = hist_tree[j];
            if (held_tree) held_t = hist_t[j];
        }
        if (remove_at && host_port && !remove_sent && now_s() - start >= atof(remove_at)) {
            CoopLobbyEntry lobby[COOP_MAX_PLAYERS];
            int count = coop_net_lobby(lobby, COOP_MAX_PLAYERS);
            if (count >= 3) for (int i = 0; i < count; i++) {
                if (lobby[i].pid != 1) continue;
                remove_sent = coop_net_remove_player(1, lobby[i].session);
                if (remove_sent) printf("coop_bot: removal scheduled\n"), fflush(stdout);
                break;
            }
        }
        if (coop_net_was_removed()) {
            puts("coop_bot: removed by host");
            return 5;
        }
        if (coop_net_name_taken()) {  // (the host refused our name; the network is stopped already)
            printf("coop_bot: refused: %s\n", coop_net_error());
            fflush(stdout);
            return 3;
        }
        int id = coop_net_my_id();
        if (id != id_said) printf("coop_bot: we are player %d\n", id), id_said = id;
        if (now_s() - said >= 5) {
            if (mixed_fixture) {
                unsigned visible = 0, held = 0;
                for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
                    CoopState other;
                    double other_age;
                    if (pid == id) continue;
                    coop_net_view(pid);
                    if (coop_net_get_remote(&other, &other_age) && other_age < 3.0) {
                        visible |= 1u << pid;
                        if (!strcmp(other.held[0].name, "Item_Fruit_A")) held |= 1u << pid;
                    }
                }
                coop_net_view(-1);
                printf("coop_bot: fixture: visible %#x, held %#x, mixed %d\n", visible, held, coop_net_world_locked_by_pc());
            }
            uint32_t sent = 0, received = 0;
            bool known = false;
            coop_net_stats(&sent, &received, &known);
            printf("coop_bot: player %d, players %#x, copying player %d: %s, sent %u, received %u\n", id,
                   coop_net_players(3.0), follow, have ? (tree ? "state + AS" : "state only") : "not heard", sent, received);
            uint64_t plain_b, wire_b;
            uint32_t frames, dropped;
            coop_net_wire_stats(&plain_b, &wire_b, &frames, &dropped);
            printf("coop_bot: wire: %llu bytes of datagrams as built, %llu bytes sent (%u frames), %u frames refused\n",
                   (unsigned long long)plain_b, (unsigned long long)wire_b, frames, dropped);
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
    return exit_code;
}
