// Co-op sessions: see coop_session.h. Threads: one worker (coop_session_tick, 10 times a second) does all the slow work -
// reading and merging saves, the network's (re)start, the reboots it asks for. coop_session_boot runs on the main thread
// with no game thread alive; the game thread only notes flags; the UI's thread only asks and reads the status.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "coop_session.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "rt.h"

#define REBOOT_GAME 1  // (rt.h RT_REBOOT_GAME)
#define CAPTION_MAX (64u << 10)

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;  // the status, the requests, the journal
static pthread_mutex_t table_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t turn = PTHREAD_MUTEX_INITIALIZER;  // a turn of the worker, or a boot (before m, never after it)

// ------------------------------------------------------------------ folders
static char own_root[1024], base_dir[1000], table_path[1024], session_dir[1024], ini_path[1024];
void coop_session_paths(const char *root, const char *base, const char *table) {
    snprintf(own_root, sizeof own_root, "%s", root);
    snprintf(base_dir, sizeof base_dir, "%s", base);
    snprintf(table_path, sizeof table_path, "%s", table);
    snprintf(session_dir, sizeof session_dir, "%s/session", base_dir);
    snprintf(ini_path, sizeof ini_path, "%s/session.ini", base_dir);
}
static void paths_init(void) {
    if (own_root[0]) return;
    const char *dir = getenv("LARECOMP_SAVE_DIR");
    bool test = dir && *dir && strlen(dir) < 800;
    char root[1024], base[1000];
    snprintf(root, sizeof root, "%s/save_0", test ? dir : "save");
    if (test) snprintf(base, sizeof base, "%s.coop", dir);
    else snprintf(base, sizeof base, "coop");
    coop_session_paths(root, base, "coop/save_table.bin");
}

// The time a save's caption carries: the wall clock's, as seconds (the game writes local time there; with UTC a slot made
// here showed 3 hours ahead on the POCO, 2026-11-30, and stayed the newest over the ones the game saved after it)
static uint64_t save_now(void) {
    time_t t = time(NULL);
    struct tm tm;
    if (!localtime_r(&t, &tm)) return (uint64_t)t;
    return (uint64_t)(t + tm.tm_gmtoff);
}

// ------------------------------------------------------------------ the save format
static CoopSaveTable table;
static bool table_ok;
static uint8_t *rom_read(void *ud, const char *path, size_t *n) {
    (void)ud;
    return fs_romfs_original(path, n);
}
static const CoopSaveTable *table_get(void) {
    pthread_mutex_lock(&table_m);
    if (!table_ok) {
        char why[256] = "";
        uint64_t t0 = plat_now_ns();
        mkdir("coop", 0755), mkdir(base_dir, 0755);
        table_ok = coop_save_table_get(table_path, rom_read, NULL, &table, why, sizeof why);
        LOG("[coop] session: the save format %s in %.1f s%s%s\n", table_ok ? "read" : "NOT read", (plat_now_ns() - t0) * 1e-9,
            table_ok ? "" : ": ", why);
    }
    pthread_mutex_unlock(&table_m);
    return table_ok ? &table : NULL;
}

static uint8_t *read_file(const char *path, size_t max, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *d = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long k = ftell(f);
        if (k > 0 && (size_t)k <= max && fseek(f, 0, SEEK_SET) == 0 && (d = malloc((size_t)k)) && fread(d, 1, (size_t)k, f) != (size_t)k)
            free(d), d = NULL;
        if (d) *n = (size_t)k;
    }
    fclose(f);
    return d;
}

// ------------------------------------------------------------------ game_data.sav on the wire: its values only
// {u32 "BSV1", u32 pairs, the values}: the hashes are in both players' tables (513 KB of 1 MB that don't compress)
#define STRIP_MAGIC 0x31565342u
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
uint8_t *coop_session_strip(const CoopSaveTable *t, const uint8_t *d, size_t n, size_t *out_n) {
    char why[160];
    uint32_t pairs = t->game.npair;
    if (!coop_save_check(&t->game, d, n, why, sizeof why)) return NULL;
    uint8_t *o = malloc(8 + 4 * (size_t)pairs);
    if (!o) return NULL;
    wr32(o, STRIP_MAGIC), wr32(o + 4, pairs);
    for (uint32_t i = 0; i < pairs; i++) memcpy(o + 8 + 4 * (size_t)i, d + 16 + 8 * (size_t)i, 4);
    *out_n = 8 + 4 * (size_t)pairs;
    return o;
}
uint8_t *coop_session_unstrip(const CoopSaveTable *t, const uint8_t *d, size_t n, size_t *out_n) {
    uint32_t pairs = t->game.npair;
    if (n < 8 || rd32(d) != STRIP_MAGIC || rd32(d + 4) != pairs || n != 8 + 4 * (size_t)pairs) return NULL;
    size_t size = 16 + 8 * (size_t)pairs;
    uint8_t *o = calloc(size, 1);
    if (!o) return NULL;
    wr32(o, COOP_SAVE_VERSION), wr32(o + 4, 0xffffffffu), wr32(o + 8, 1), wr32(o + size - 4, 0xffffffffu);
    for (uint32_t k = 0; k < t->game.nflag; k++) {
        const CoopSaveFlag *f = &t->game.flag[k];
        for (uint32_t i = 0; i < f->count && f->first + i < pairs; i++) {
            size_t at = f->first + (size_t)i;
            wr32(o + 12 + 8 * at, f->crc);
            memcpy(o + 16 + 8 * at, d + 8 + 4 * at, 4);
        }
    }
    char why[160];
    if (!coop_save_check(&t->game, o, size, why, sizeof why)) { free(o); return NULL; }
    *out_n = size;
    return o;
}

// ------------------------------------------------------------------ session.ini
enum { INI_NONE, INI_ENTERING, INI_IN, INI_LEAVING };
static const char *const ini_states[] = {"none", "entering", "in", "leaving"};
typedef struct {
    int state, port;
    char peer[128], addr[96], code[64], name[COOP_NAME_LEN], host[COOP_NAME_LEN];
    uint64_t when, world;
} Ini;
static Ini ini;  // (the worker's and boot's)
static bool ini_store(const Ini *i) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", ini_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    fprintf(f, "coop-session-ini 1\nstate=%s\nport=%d\npeer=%s\naddr=%s\ncode=%s\nname=%s\nhost=%s\nwhen=%llu\nworld=%016llx\n",
            ini_states[i->state], i->port, i->peer, i->addr, i->code, i->name, i->host, (unsigned long long)i->when,
            (unsigned long long)i->world);
    bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    return ok && rename(tmp, ini_path) == 0;
}
static bool ini_load(Ini *i) {
    memset(i, 0, sizeof *i);
    FILE *f = fopen(ini_path, "rb");
    if (!f) return false;
    char line[400];
    bool ok = fgets(line, sizeof line, f) && !strcmp(line, "coop-session-ini 1\n");
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "state")) { for (int k = 0; k < 4; k++) if (!strcmp(v, ini_states[k])) i->state = k; }
        else if (!strcmp(line, "port")) i->port = atoi(v);
        else if (!strcmp(line, "peer")) snprintf(i->peer, sizeof i->peer, "%s", v);
        else if (!strcmp(line, "addr")) snprintf(i->addr, sizeof i->addr, "%s", v);
        else if (!strcmp(line, "code")) snprintf(i->code, sizeof i->code, "%s", v);
        else if (!strcmp(line, "name")) coop_name_clean(v, i->name);
        else if (!strcmp(line, "host")) coop_name_clean(v, i->host);
        else if (!strcmp(line, "when")) i->when = strtoull(v, NULL, 10);
        else if (!strcmp(line, "world")) i->world = strtoull(v, NULL, 16);
    }
    fclose(f);
    if (i->port < 0 || i->port > 65535) i->port = 0;
    return ok;
}

// ------------------------------------------------------------------ status
static CoopSessionStatus st;      // (m)
static CoopSessionNotice notice;  // (m)
static bool want_enter, want_cancel, want_leave;  // (m)
static bool active;               // this boot plays the session's save (set by boot only)
static bool enter_asked;          // (turn) the reboot that enters was asked for in this process
static void say(int kind, const char *host) {
    pthread_mutex_lock(&m);
    notice.seq++, notice.kind = kind;
    snprintf(notice.host, sizeof notice.host, "%s", host ? host : "");
    pthread_mutex_unlock(&m);
}
void coop_session_notice(CoopSessionNotice *out) {
    pthread_mutex_lock(&m);
    *out = notice;
    pthread_mutex_unlock(&m);
}
static atomic_bool hold;  // coop_session_hold, as of the worker's last turn
bool coop_session_hold(void) { return atomic_load(&hold); }
static bool host_in_world(void) {
    CoopState s;
    double age = 0;
    uint64_t session;
    return coop_net_on() && !coop_net_is_host() && coop_net_get_host(&s, &age, &session) && age < 3 && (s.flags & COOP_FLAG_IN_WORLD);
}
// (a guest with no world up: rt_coop_world_ns, coop.c, is when it last had one)
static void hold_tick(uint64_t now) {
    uint64_t world = rt_coop_world_ns();
    bool guest = active || (coop_net_on() && !coop_net_is_host());
    bool h = guest && (!world || now - world > 1000000000ull) && !host_in_world() && !getenv("LARECOMP_COOP_NO_HOLD");
    if (h != atomic_exchange(&hold, h)) LOG("[coop] session: %s\n", h ? "the host is not in its world yet: waiting" : "waiting no more");
}
static void set_state(int state, int error) {
    pthread_mutex_lock(&m);
    if (st.state != state || error) LOG("[coop] session: state %d%s%.0d\n", state, error ? ", error " : "", error);
    st.state = state, st.error = error;
    if (state != COOP_SES_DOWNLOADING) st.percent = 0;
    pthread_mutex_unlock(&m);
}
void coop_session_status(CoopSessionStatus *out) {
    pthread_mutex_lock(&m);
    *out = st;
    pthread_mutex_unlock(&m);
    out->connected = coop_net_on() && !coop_net_is_host() && (coop_net_players(5.0) & 1);
    if (out->state != COOP_SES_IN && out->state != COOP_SES_LEAVING) {
        char name[COOP_NAME_LEN];
        if (out->connected && coop_net_player_name(0, name, sizeof name)) memcpy(out->host, name, sizeof out->host);
        else out->host[0] = 0;
    }
}
bool coop_session_active(void) { return active; }
const char *coop_session_save_dir(void) { return active ? session_dir : NULL; }
bool coop_session_enter(void) {
    bool up = coop_net_on() && !coop_net_is_host() && (coop_net_players(5.0) & 1);
    pthread_mutex_lock(&m);
    bool ok = st.state == COOP_SES_OFF && !active;
    if (ok && !up) st.error = COOP_SES_E_NOT_CONNECTED, ok = false;
    if (ok) want_enter = true, want_cancel = false, st.error = 0;
    pthread_mutex_unlock(&m);
    return ok;
}
void coop_session_cancel(void) {
    pthread_mutex_lock(&m);
    if (st.state < COOP_SES_PREPARING) want_cancel = true, want_enter = false;
    pthread_mutex_unlock(&m);
}
void coop_session_leave(void) {
    pthread_mutex_lock(&m);
    if (active && st.state == COOP_SES_IN) want_leave = true, st.state = COOP_SES_LEAVING;
    pthread_mutex_unlock(&m);
}

// ------------------------------------------------------------------ host: its newest save for a guest
static struct { uint64_t id, commit_ns; } offered[8];  // (m) the worlds offered: the commit each was read after
static unsigned offered_n;
static bool slot_read(const CoopSaveTable *t, int slot, uint8_t **game, size_t *ng, uint8_t **cap, size_t *nc) {
    char p[1200], why[160];
    snprintf(p, sizeof p, "%s/%d/game_data.sav", own_root, slot);
    *game = read_file(p, COOP_SAVE_MAX, ng);
    snprintf(p, sizeof p, "%s/%d/caption.sav", own_root, slot);
    *cap = read_file(p, CAPTION_MAX, nc);
    if (*game && *cap && coop_save_check(&t->game, *game, *ng, why, sizeof why) && coop_save_check(&t->caption, *cap, *nc, why, sizeof why))
        return true;
    free(*game), free(*cap);
    *game = *cap = NULL;
    return false;
}
static void host_offer(void) {
    static uint32_t commits_was, loads_was;
    static int slot_was = -1;
    if (active) { coop_net_offer_refuse(COOP_WORLD_HOST_IN_SESSION); return; }
    if (rt_game_version() != 190) { coop_net_offer_refuse(COOP_WORLD_HOST_ERROR); return; }
    const CoopSaveTable *t = table_get();
    if (!t) { coop_net_offer_refuse(COOP_WORLD_HOST_ERROR); return; }
    uint64_t commit_ns;
    uint32_t commits = fs_save_commits(&commit_ns), loads = fs_save_loads();
    int slot = fs_save_slot();  // (the one it plays: the newest may be another game's)
    if (slot >= 0 && slot == slot_was && commits == commits_was && loads == loads_was && coop_net_offer_same()) return;
    if (!fs_save_lock()) return;  // (the game is writing it: the guest hears "preparing", the next turn tries again)
    uint8_t *game = NULL, *cap = NULL;
    size_t ng = 0, nc = 0, ns = 0;
    bool ok = slot >= 0 && slot_read(t, slot, &game, &ng, &cap, &nc);
    if (!ok) {
        slot = coop_save_newest_slot(t, own_root, -1);
        ok = slot >= 0 && slot_read(t, slot, &game, &ng, &cap, &nc);
    }
    fs_save_unlock();
    uint8_t *s = ok ? coop_session_strip(t, game, ng, &ns) : NULL;
    uint64_t id = 0;
    bool sent = s && coop_net_offer_world(s, ns, cap, nc, &id);
    if (sent) {
        pthread_mutex_lock(&m);
        offered[offered_n % 8].id = id, offered[offered_n++ % 8].commit_ns = commit_ns;
        pthread_mutex_unlock(&m);
        slot_was = fs_save_slot(), commits_was = commits, loads_was = loads;
        LOG("[coop] session: our save (slot %d) offered to the guests\n", slot);
    } else {
        LOG("[coop] session: no save to offer (slot %d)\n", slot);
        coop_net_offer_refuse(ok ? COOP_WORLD_HOST_ERROR : COOP_WORLD_HOST_NO_SAVE);
    }
    free(s), free(game), free(cap);
}

// ------------------------------------------------------------------ the world's journal
#define JOURNAL 512
#define JOURNAL_SLACK_NS 20000000000ull  // (a flag that turned on while the save was being made may not be in it)
static struct { CoopEvWorld w; uint64_t ns; int src; } journal[JOURNAL];  // (m) by number, modulo
static uint64_t journal_n;  // entries ever
static struct { uint64_t session, id, next, since_ns; uint32_t epoch; } reader[COOP_MAX_PLAYERS];  // (worker)
static bool world_flag_ok(const char *flag) { return coop_save_classify(flag) == COOP_CLS_WORLD && strcmp(flag, "Guide_Scope"); }
bool coop_session_own_flag(const char *flag) { return !world_flag_ok(flag); }
void coop_session_world_flag(const CoopEvWorld *w, int src) {
    if (!coop_net_is_host() || !world_flag_ok(w->flag)) return;
    pthread_mutex_lock(&m);
    int k = (int)(journal_n++ % JOURNAL);
    journal[k].w = *w, journal[k].ns = plat_now_ns(), journal[k].src = src;
    journal[k].w.area = 0;  // ("the flag only")
    pthread_mutex_unlock(&m);
}
bool coop_session_flag_only(const CoopEvWorld *w, int origin) {
    if (!world_flag_ok(w->flag)) return false;
    if (coop_net_is_host()) return w->area && coop_net_guest_world(origin, NULL, NULL, NULL);
    return active && !origin && !w->area;
}
static void journal_tick(void) {
    static uint32_t loads_was;
    CoopLobbyEntry lobby[COOP_MAX_PLAYERS];
    int players = coop_net_lobby(lobby, COOP_MAX_PLAYERS);
    uint64_t commit_ns, now = plat_now_ns();
    uint32_t loads = fs_save_loads();
    fs_save_commits(&commit_ns);
    if (loads != loads_was) {  // (we loaded a save: what turned on after the last one was written is off again)
        loads_was = loads;
        pthread_mutex_lock(&m);
        while (journal_n && journal[(journal_n - 1) % JOURNAL].ns > commit_ns) journal_n--;
        for (int g = 0; g < COOP_MAX_PLAYERS; g++) if (reader[g].next > journal_n) reader[g].next = journal_n;
        pthread_mutex_unlock(&m);
    }
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
        uint64_t id, session;
        uint32_t epoch;
        if (!coop_net_guest_world(g, &id, &epoch, &session)) { memset(&reader[g], 0, sizeof reader[g]); continue; }
        pthread_mutex_lock(&m);
        uint64_t oldest = journal_n > JOURNAL ? journal_n - JOURNAL : 0;
        if (reader[g].session != session || reader[g].id != id || reader[g].epoch != epoch) {
            uint64_t from = 0;  // (a world we don't know: all there is)
            for (int k = 0; k < 8; k++) if (offered[k].id == id) from = offered[k].commit_ns;
            from = from > JOURNAL_SLACK_NS ? from - JOURNAL_SLACK_NS : 0;
            reader[g].session = session, reader[g].id = id, reader[g].epoch = epoch, reader[g].since_ns = now;
            for (reader[g].next = oldest; reader[g].next < journal_n && journal[reader[g].next % JOURNAL].ns < from;) reader[g].next++;
            LOG("[coop] session: player %d: %llu world flags since its save\n", g, (unsigned long long)(journal_n - reader[g].next));
        }
        if (reader[g].next < oldest) reader[g].next = oldest;
        // (20 a second, and only to a guest whose world is up: the event queue stays free for what happens now)
        bool up = false;
        for (int k = 0; k < players; k++) up |= lobby[k].pid == g && !lobby[k].me && lobby[k].in_world;
        for (int k = 0; up && k < 2 && reader[g].next < journal_n; k++) {
            int j = (int)(reader[g].next % JOURNAL);
            CoopEvWorld w = journal[j].w;
            // (its own, just now: it has it, or its scene is still setting it)
            bool skip = journal[j].src == g && reader[g].since_ns < journal[j].ns + 60000000000ull;
            if (!skip && !coop_net_send_event_to(g, COOP_EV_WORLD, &w, sizeof w)) break;  // (queue full: the next turn)
            reader[g].next++;
        }
        pthread_mutex_unlock(&m);
    }
}

// ------------------------------------------------------------------ guest: entering
static int reason(int world) {
    switch (world) {
    case COOP_WORLD_NO_ANSWER: return COOP_SES_E_NO_ANSWER;
    case COOP_WORLD_LOST: return COOP_SES_E_LOST;
    case COOP_WORLD_DAMAGED: return COOP_SES_E_DAMAGED;
    case COOP_WORLD_HOST_NO_SAVE: return COOP_SES_E_HOST_NO_SAVE;
    case COOP_WORLD_HOST_IN_SESSION: return COOP_SES_E_HOST_IN_SESSION;
    case COOP_WORLD_HOST_ERROR: return COOP_SES_E_HOST_ERROR;
    default: return COOP_SES_E_OTHER;
    }
}
static int prepare_reason(const char *why) {  // (coop_save.c's reasons)
    if (strstr(why, "guest's own") || !strncmp(why, "the guest's save", 16)) return COOP_SES_E_OWN_SAVE;
    if (strstr(why, "isn't in the open world")) return COOP_SES_E_HOST_PLACE;
    if (strstr(why, "errno")) return COOP_SES_E_DISK;
    if (!strncmp(why, "the host's", 10)) return COOP_SES_E_DAMAGED;
    return COOP_SES_E_OTHER;
}
static bool prepare(Ini *next, int *error) {
    memset(next, 0, sizeof *next);
    uint8_t *a = NULL, *b = NULL, *game = NULL;
    size_t an, bn, ng = 0;
    uint64_t id;
    char why[300] = "";
    CoopSaveInfo info;
    if (!coop_net_fetch_take(&a, &an, &b, &bn, &id)) return *error = COOP_SES_E_OTHER, false;
    bool ok = false;
    const CoopSaveTable *t = table_get();
    if (!t) *error = COOP_SES_E_GAME_FILES;
    else if (!(game = coop_session_unstrip(t, a, an, &ng))) *error = COOP_SES_E_DAMAGED;
    else {
        CoopSaveHost host = {.game = game, .caption = b, .ngame = ng, .ncaption = bn};
        for (int k = 0; k < 300 && !fs_save_lock(); k++) {  // (our own save being written)
            struct timespec ts = {0, 100000000};
            nanosleep(&ts, NULL);
            if (k == 299) { free(a), free(b), free(game); return *error = COOP_SES_E_OTHER, false; }
        }
        int slot = fs_save_slot();  // (the one played now; else the newest)
        if (slot >= 0) {
            uint8_t *og, *oc;
            size_t ogn, ocn;
            if (slot_read(t, slot, &og, &ogn, &oc, &ocn)) free(og), free(oc);
            else slot = -1;
        }
        mkdir(base_dir, 0755);
        ok = coop_save_session_prepare(t, own_root, slot, &host, session_dir, save_now(), &info, why, sizeof why);
        fs_save_unlock();
        if (!ok) *error = prepare_reason(why), LOG("[coop] session: not made: %s\n", why);
    }
    if (ok) {
        LOG("[coop] session: made in %s, slot %d (%u values of the host's refused, %d flags and items %x lent%s)\n", session_dir,
            info.slot, info.sanitized, info.nloan, info.loan_items, info.host_hard ? ", Master Mode" : "");
        CoopNetConfig cfg;
        ok = coop_net_config(&cfg, next->addr, sizeof next->addr) && cfg.mode == COOP_MODE_JOIN;
        next->state = INI_ENTERING, next->port = cfg.port, next->when = (uint64_t)time(NULL), next->world = id;
        snprintf(next->peer, sizeof next->peer, "%s", cfg.peer);
        snprintf(next->code, sizeof next->code, "%s", cfg.code);
        memcpy(next->name, cfg.name, sizeof next->name);
        coop_net_player_name(0, next->host, sizeof next->host);
        if (!ok) *error = COOP_SES_E_LOST;
        else if (strpbrk(next->peer, "\r\n") || strpbrk(next->code, "\r\n") || !ini_store(next)) ok = false, *error = COOP_SES_E_DISK;
    }
    if (!ok && *error != COOP_SES_E_GAME_FILES) {  // (made but not entered: nothing is in it yet, nothing to come back from)
        char p[1100];
        snprintf(p, sizeof p, "%s/coop/session.txt", session_dir);
        if (next->when) unlink(p);
    }
    free(a), free(b), free(game);
    return ok;
}
static bool wait_shown(bool on) {
    pthread_mutex_lock(&m);
    st.waiting = on;
    pthread_mutex_unlock(&m);
    return on;
}
static void enter_tick(void) {
    pthread_mutex_lock(&m);
    bool go = want_enter, cancel = want_cancel;
    int state = st.state;
    want_enter = want_cancel = false;
    pthread_mutex_unlock(&m);
    static bool waiting;  // (the host's world is asked for once the host is in it)
    if (cancel && (state == COOP_SES_ASKING || state == COOP_SES_DOWNLOADING)) {
        if (waiting) waiting = wait_shown(false);
        coop_net_fetch_cancel();
        set_state(COOP_SES_OFF, 0);
        return;
    }
    if (state == COOP_SES_READY && !enter_asked && !fs_save_pending()) {  // (never in the middle of a save of ours)
        enter_asked = true;
        rt_request_reboot(REBOOT_GAME);
        return;
    }
    if (go && state == COOP_SES_OFF) {
        waiting = wait_shown(true);
        set_state(COOP_SES_ASKING, 0);
        return;
    }
    if (state == COOP_SES_ASKING && waiting) {
        if (!(coop_net_on() && (coop_net_players(20.0) & 1))) {
            waiting = wait_shown(false);
            set_state(COOP_SES_OFF, COOP_SES_E_LOST);
        } else if (host_in_world()) {
            waiting = wait_shown(false);
            if (!coop_net_fetch_world()) set_state(COOP_SES_OFF, COOP_SES_E_NOT_CONNECTED);
        }
        return;
    }
    if (state != COOP_SES_ASKING && state != COOP_SES_DOWNLOADING) return;
    CoopFetchStatus f;
    coop_net_fetch_status(&f);
    if (f.state == COOP_FETCH_FAILED || f.state == COOP_FETCH_IDLE) {
        coop_net_fetch_cancel();
        set_state(COOP_SES_OFF, reason(f.state == COOP_FETCH_IDLE ? COOP_WORLD_LOST : f.error));
    } else if (f.state == COOP_FETCH_LOADING) {
        set_state(COOP_SES_DOWNLOADING, 0);
        pthread_mutex_lock(&m);
        st.percent = f.total ? (int)((uint64_t)f.done * 100 / f.total) : 0;
        pthread_mutex_unlock(&m);
    } else if (f.state == COOP_FETCH_DONE) {
        int error = 0;
        set_state(COOP_SES_PREPARING, 0);
        if (!prepare(&ini, &error)) { set_state(COOP_SES_OFF, error); return; }
        set_state(COOP_SES_READY, 0);
    }
}

// ------------------------------------------------------------------ in it: the network, leaving
static uint64_t in_since, heard_ns, next_try_ns, started_ns;
static int tries;
static bool told_lost, by_addr;
static void rejoin_tick(uint64_t now) {
    if (coop_net_was_removed()) return;
    bool on = coop_net_on(), up = on && (coop_net_players(5.0) & 1);
    if (up) {
        if (told_lost) LOG("[coop] session: the host is back\n");
        heard_ns = now, told_lost = false;
        return;
    }
    if (heard_ns && !told_lost && now - heard_ns > 20000000000ull) told_lost = true, say(COOP_SES_N_HOST_LOST, ini.host);
    if (on && by_addr && now - started_ns > 15000000000ull && strcmp(ini.addr, ini.peer)) {  // (the address that worked doesn't: the one given)
        coop_net_stop();
        on = false, next_try_ns = 0;
    }
    if (on || now < next_try_ns) return;
    next_try_ns = now + 5000000000ull;
    CoopNetConfig c;
    memset(&c, 0, sizeof c);
    c.mode = COOP_MODE_JOIN;
    by_addr = !tries && ini.addr[0];
    c.port = tries < 3 ? ini.port : 0;  // (our port of before: the same hole in both NATs)
    tries++;
    snprintf(c.peer, sizeof c.peer, "%s", by_addr ? ini.addr : ini.peer);
    snprintf(c.code, sizeof c.code, "%s", ini.code);
    memcpy(c.name, ini.name, sizeof c.name);
    bool ok = coop_net_start(&c);
    started_ns = now;
    LOG("[coop] session: rejoining %s: %s\n", by_addr ? "the host's address" : "by the address given", ok ? "started" : coop_net_error());
}
static void leave_tick(void) {
    static uint64_t asked_ns;
    pthread_mutex_lock(&m);
    bool go = want_leave;
    pthread_mutex_unlock(&m);
    if (!go) { asked_ns = 0; return; }
    if (!asked_ns) {
        asked_ns = plat_now_ns();
        ini.state = INI_LEAVING;
        ini_store(&ini);
        LOG("[coop] session: leaving\n");
    }
    if (fs_save_pending()) return;  // (the game is writing the session's save: that one counts)
    pthread_mutex_lock(&m);
    want_leave = false;
    pthread_mutex_unlock(&m);
    coop_net_stop();
    rt_request_reboot(REBOOT_GAME);
}
static void auto_tick(uint64_t now) {
    static int on = -1;
    static double leave_s;
    static bool done;
    static uint64_t up_since;
    if (on < 0) {
        const char *e = getenv("LARECOMP_COOP_SESSION_AUTO"), *l = getenv("LARECOMP_COOP_SESSION_LEAVE");
        on = e && !strcmp(e, "1"), leave_s = l ? atof(l) : 0;
    }
    if (!on) return;
    CoopSessionStatus s;
    coop_session_status(&s);
    if (active) {
        if (leave_s > 0 && s.state == COOP_SES_IN && now - in_since > (uint64_t)(leave_s * 1e9)) coop_session_leave();
        return;
    }
    if (!s.connected) up_since = 0;
    else if (!up_since) up_since = now;
    if (!done && s.state == COOP_SES_OFF && up_since && now - up_since > 3000000000ull) done = coop_session_enter();
}

// Tests over the internet without the menu and the clipboard: LARECOMP_COOP_CODE_OUT=<file>: the host's invite code, a
// guest's reply code, written there once known; LARECOMP_COOP_REPLY_IN=<file>: the host takes a reply code from it.
static void code_tick(void) {
    const char *out = getenv("LARECOMP_COOP_CODE_OUT"), *in = getenv("LARECOMP_COOP_REPLY_IN");
    static bool asked, wrote, took;
    static uint64_t next;
    uint64_t now = plat_now_ns();
    if ((!out && !in) || now < next || !coop_net_on()) return;
    next = now + 1000000000ull;
    char code[256];
    if (out && !wrote) {
        if (!asked) asked = true, coop_net_internet(true);
        CoopInternetStatus is;
        coop_net_internet_status(&is);
        bool ok = is.state == COOP_INET_READY && (coop_net_is_host() ? coop_net_invite(code, sizeof code) : coop_net_reply(code, sizeof code));
        FILE *f = ok ? fopen(out, "w") : NULL;
        if (f) {
            fprintf(f, "%s\n", code);
            fclose(f);
            wrote = true;
            LOG("[coop] session: the %s code is written (NAT: %s)\n", coop_net_is_host() ? "invite" : "reply",
                is.nat_hard ? "hard" : is.nat_unknown ? "unknown" : "plain");
        }
    }
    if (in && !took && coop_net_is_host()) {
        FILE *f = fopen(in, "r");
        if (f) {
            took = fgets(code, sizeof code, f) != NULL;
            fclose(f);
            if (took) LOG("[coop] session: reply code %s\n", coop_net_accept_reply(code) ? "accepted" : "refused");
        }
    }
}
void coop_session_tick(void) {
    pthread_mutex_lock(&turn);
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&m);
    bool in = active, leaving = st.state == COOP_SES_LEAVING;
    pthread_mutex_unlock(&m);
    if (in) {
        coop_net_session_set(ini.world, fs_save_loads());
        if (leaving) leave_tick();
        else rejoin_tick(now);
    } else {
        coop_net_session_set(0, 0);
        if (coop_net_on() && coop_net_is_host()) {
            if (coop_net_offer_wanted()) host_offer();
            journal_tick();
        } else enter_tick();
    }
    auto_tick(now);
    code_tick();
    hold_tick(now);
    pthread_mutex_unlock(&turn);
}
static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec ts = {0, 100000000};
        nanosleep(&ts, NULL);
        coop_session_tick();
    }
    return NULL;
}
void coop_session_start(void) {
    static bool started;
    pthread_t tid;
    if (started) return;
    started = true;
    if (pthread_create(&tid, NULL, worker, NULL)) LOG("[coop] session: no worker thread\n"), started = false;
    else pthread_detach(tid);
}

// ------------------------------------------------------------------ each boot
static void merge_back(bool asked) {
    const CoopSaveTable *t = table_get();
    char why[300] = "the game's files can't be read", where[COOP_NAME_LEN];
    CoopSaveInfo info;
    snprintf(where, sizeof where, "%s", ini.host);
    bool ok = t && coop_save_session_leave(t, own_root, session_dir, save_now(), &info, why, sizeof why);
    if (ok) {
        LOG("[coop] session: left: %s (slot %d, %d items left there, %d of ours kept%s%s)\n",
            info.written ? "the Link is back in the own save" : "nothing changed", info.slot, info.dropped_items, info.kept_items,
            info.backup[0] ? ", the save before it: " : "", info.backup);
        unlink(ini_path);
        say(!asked ? COOP_SES_N_KEPT : info.written ? COOP_SES_N_LEFT : COOP_SES_N_LEFT_SAME, where);
    } else {
        LOG("[coop] session: NOT merged back: %s (it stays in %s; tried again at the next start)\n", why, session_dir);
        say(COOP_SES_N_FAILED, where);
    }
}
// What we last sent of the game that ended (its enemies' damage totals...) is not the next one's: a host would take them
// as a new guest's
static void net_forget(void) {
    CoopState none;
    CoopEnemyDamage e;
    CoopObject o;
    CoopBomb b;
    memset(&none, 0, sizeof none), memset(&e, 0, sizeof e), memset(&o, 0, sizeof o), memset(&b, 0, sizeof b);
    coop_net_set_local(&none);
    coop_net_set_enemies(&e, 0), coop_net_set_objects(&o, 0), coop_net_set_bombs(&b, 0);
    coop_net_set_shot_views(NULL, 0), coop_net_set_horse(NULL), coop_net_set_pose(NULL);
    coop_net_set_hour(-1);
}
void coop_session_boot(void) {
    paths_init();
    extern bool g_benchmark;  // (hle/benchmark.c: a benchmark is on - its save, no co-op)
    pthread_mutex_lock(&turn);  // (a turn of the worker going on ends first)
    pthread_mutex_lock(&m);
    bool was = active, asked = enter_asked;
    enter_asked = want_enter = want_cancel = want_leave = false;
    pthread_mutex_unlock(&m);
    bool now_active = false;
    if (rt_game_version() == 190 && !g_benchmark) {
        bool have = ini_load(&ini), pending = coop_save_session_pending(session_dir);
        bool go_on = pending && have && rt_coop_wanted() && ((ini.state == INI_ENTERING && asked) || (ini.state == INI_IN && was));
        if (go_on) {
            bool enters = ini.state == INI_ENTERING;
            ini.state = INI_IN;
            now_active = ini_store(&ini);
            if (now_active && enters) say(COOP_SES_N_ENTERED, ini.host);
            LOG("[coop] session: %s %s's world\n", !now_active ? "can't write its state: not in" : enters ? "entering" : "still in", ini.host);
        }
        if (!now_active && pending) merge_back(have && ini.state == INI_LEAVING && was);
        else if (!now_active && have) unlink(ini_path);
    }
    net_forget();
    if (now_active && coop_net_on()) coop_net_stop();  // (a new session with the host: this is another save; the worker rejoins)
    pthread_mutex_lock(&m);
    active = now_active;
    memset(&st, 0, sizeof st);
    if (active) {
        st.state = COOP_SES_IN;
        memcpy(st.host, ini.host, sizeof st.host);
        in_since = plat_now_ns(), heard_ns = next_try_ns = 0, tries = 0, told_lost = by_addr = false;
    }
    pthread_mutex_unlock(&m);
    pthread_mutex_unlock(&turn);
    if (rt_game_version() == 190 && rt_coop_wanted()) coop_session_start();
}
