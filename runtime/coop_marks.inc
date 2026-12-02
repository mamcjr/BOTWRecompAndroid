// Part of runtime/coop.c (included there, same translation unit, after coop_map.inc: it uses its map manager helpers
// star_delete / star_refresh_free / star_is_tagged): shared map markers. Ported from SavageWind-Coop (github.com/Jaumjvrs/
// SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors): runtime/coop/mapmark.inc part B
// (mapmark_list, mapmark_place, mapmark_remove, mapmark_send, mapmark_ev, mapmark_poll).
//
// What it does: the stamps (No 27..35) and the coloured pins (No 37..41) our player places on the map go to the other
// players as reliable events (COOP_EV_MAPMARK, protocol 96, already in coop_net.h with its validation coop_mapmark_ok; the
// host relays it to every world player), and the other players' markers are placed on our map with the game's own placing
// function (0x7000d8a960: x0 = the map icon manager, w1 = the picker index, x2 = &Vec3f, w3 = 0). Our own markers are polled
// every 6th frame in the manager's two pools: a new one is sent (ADD), a shared one that vanished is sent as DEL. The first
// poll of a world only records what is there. Guest calls only on the game thread, no hook; nothing is placed during a
// load or an event (events wait in a small queue).
//
// Difference from the reference, and why this is off by default: the reference places a received marker as a real stamp /
// pin "saved like ours": it takes one of the player's 100 stamps, moves the player's own pin of that colour, and stays in
// the save when the session ends. Here a received marker is a COPY and never the player's own:
//   - its height is a tag no real marker has (-8888.25 - the sender's id; the map is 2D, as coop_map.inc's stars), so every
//     marker of ours is told from a received one, received ones are never sent back, and the leftovers of an earlier session
//     (the game saves the pools) are found and deleted with the game's own delete (star_delete): in the first seconds of a
//     world, and every 2 s from then on while any is there (even with sharing off: a tagged marker is never the player's);
//   - it is removed when its owner removes it (DEL), when its owner has not been heard of for 15 s, when nobody has been for
//     5 s (the session is over), and by the cleanup above after a crash or a save with the session still running;
//   - a received pin is placed only if the player's own pin of that colour is not on the map (placing it would move that
//     pin); one that is there is left alone (logged). A received stamp is placed only while the free stamps are more than
//     MARKS_RESERVE, and at most MARKS_RECV_MAX copies are kept: the player's own stamps are never used up.
// A marker of someone who joined later is not sent again (as the reference). The player's own pin that a received pin was
// "next to" is unharmed, but while a received copy of colour X is there, the game's one pin of colour X is that copy: the
// player placing their own X pin moves it (it then counts as theirs and is sent).
//
// Off unless SAVAGEWIND_COOP_SHAREMARKS=1 (all markers) or =2 (pins only): the whole file is then one cached bool plus the
// leftover cleanup above. The map icon manager only exists while a world is up. 1.9.0 only (the addresses are the reference's).
#define A_MAPMARK_PLACE 0x7000d8a960ull  // (x0 mgr, w1 picker index, x2 &Vec3f, w3 0): the stamp UI's place
// picker index: 0..5 -> stamps No 27..32, 6..10 -> pins No 37..41 (moves that colour's pin), 11..13 -> stamps No 33..35
#define MARKS_MAX 128           // our own markers tracked
#define MARKS_RECV_MAX 24       // received copies kept
#define MARKS_RESERVE 8         // free stamps that stay free for the player
#define MARKS_QUEUE 16
#define MARKS_TAG_Y (-8888.25f)  // minus the owner's id
#define MARKS_OWNER_GONE_NS 15000000000ull
#define MARKS_SESSION_GONE_NS 5000000000ull

static int marks_pick_of(int no) {
    if (no >= 27 && no <= 32) return no - 27;
    if (no >= 37 && no <= 41) return 6 + (no - 37);
    if (no >= 33 && no <= 35) return 11 + (no - 33);
    return -1;
}
static bool marks_is_pin(int no) { return no >= 37 && no <= 41; }
static float marks_tag(int owner) { return MARKS_TAG_Y - (float)owner; }
static int marks_tag_owner(float y) {  // -1: not a received copy's tag
    for (int p = 0; p < COOP_MAX_PLAYERS; p++)
        if (y == marks_tag(p)) return p;
    return -1;
}
static bool marks_near(const float a[3], const float b[3]) { return fabsf(a[0] - b[0]) < 0.5f && fabsf(a[2] - b[2]) < 0.5f; }

// 0 off, 1 everything, 2 pins only
static int marks_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_SHAREMARKS");
        mode = e && *e ? atoi(e) : 0;
        if (mode < 0 || mode > 2) mode = 0;
    }
    return mode;
}

typedef struct { uint64_t obj; int no, owner; float pos[3]; } MarkNow;
// The enabled markers now: pool 0 stamps (our player stars left out), pool 1 pins. owner -1: the player's own, else the
// sender of the received copy. Returns the count, -1: no manager.
static int marks_list(MarkNow *out, int max) {
    uint64_t mgr = LD64(G(A_MAPICON_MGR));
    if (!in_window(mgr)) return -1;
    int n = 0;
    for (int pool = 0; pool < 2; pool++) {
        uint64_t arr = LD64(mgr + (pool ? 0x660 : 0x618));
        int cap = (int)LD32(mgr + (pool ? 0x658 : 0x610));
        if (!in_window(arr) || cap <= 0 || cap > 1024) continue;
        for (int i = 0; i < cap && n < max; i++) {
            uint64_t o = LD64(arr + 8 * (uint64_t)i);
            if (!in_window(o) || !in_window(LD64(o)) || !(LD32(o + 0x3c) & 0x10)) continue;
            int no = (int)LD32(o + 0x1c);
            if (pool) {
                if (!marks_is_pin(no)) {
                    uint32_t col = LD32(o + 0x40);
                    if (col > 4) continue;
                    no = 37 + (int)col;
                }
            } else if (no < 27 || no > 35 || star_is_tagged(o, NULL)) {
                continue;
            }
            float p[3] = {LDF32(o + 0x28), LDF32(o + 0x2c), LDF32(o + 0x30)};
            if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || p[0] <= -99999.0f) continue;
            out[n].obj = o, out[n].no = no, out[n].owner = marks_tag_owner(p[1]);
            memcpy(out[n].pos, p, 12);
            n++;
        }
    }
    return n;
}
// Free stamps in the pool (the capacity less the enabled objects, our player stars too), -1: no manager
static int marks_free_stamps(void) {
    uint64_t mgr = LD64(G(A_MAPICON_MGR));
    uint64_t arr = in_window(mgr) ? LD64(mgr + 0x618) : 0;
    int cap = in_window(mgr) ? (int)LD32(mgr + 0x610) : 0;
    if (!in_window(arr) || cap <= 0 || cap > 1024) return -1;
    int used = 0;
    for (int i = 0; i < cap; i++) {
        uint64_t o = LD64(arr + 8 * (uint64_t)i);
        used += in_window(o) && in_window(LD64(o)) && (LD32(o + 0x3c) & 0x10);
    }
    return cap - used;
}

// ---- our own markers (what we sent / know), polled
static struct MarkKnown { int8_t no; bool shared; float pos[3]; } mk_known[MARKS_MAX];
static int mk_known_n;
static bool mk_primed;  // (the first poll in a world only records what is there)
static void mk_known_add(int no, const float pos[3], bool shared) {
    if (mk_known_n >= MARKS_MAX) return;
    struct MarkKnown *k = &mk_known[mk_known_n++];
    k->no = (int8_t)no, k->shared = shared;
    memcpy(k->pos, pos, 12);
}
static void mk_known_del(int i) { mk_known[i] = mk_known[--mk_known_n]; }

// ---- the copies we placed for the others
static struct MarkRecv { bool used; int8_t no, owner; float pos[3]; } mk_recv[MARKS_RECV_MAX];  // pos: the sender's
static uint64_t mk_owner_seen_ns[COOP_MAX_PLAYERS], mk_session_seen_ns, mk_mem;
static int mk_sent, mk_got;
static struct MarkEv { uint8_t what, no, owner; float pos[3]; } mk_q[MARKS_QUEUE];
static int mk_q_n;

static struct MarkRecv *mk_recv_find(int owner, int no, const float pos[3]) {
    for (int i = 0; i < MARKS_RECV_MAX; i++)
        if (mk_recv[i].used && mk_recv[i].owner == owner && mk_recv[i].no == no && marks_near(mk_recv[i].pos, pos)) return &mk_recv[i];
    return NULL;
}
// Deletes one received copy the game's way (stamps: and the free object refreshed). The marker's object looked up now.
static bool marks_delete_copy(Cpu *c, int owner, int no, const float pos[3]) {
    MarkNow now[256];
    int n = marks_list(now, 256);
    for (int i = 0; i < n; i++) {
        if (now[i].owner != owner || now[i].no != no || !marks_near(now[i].pos, pos)) continue;
        star_delete(c, now[i].obj);
        if (!marks_is_pin(no)) star_refresh_free(c, LD64(G(A_MAPICON_MGR)));
        return true;
    }
    return false;
}
// Every tagged copy on the map deleted, those of `only` (a player id) or, -1, all. Returns how many.
static int marks_delete_tagged(Cpu *c, int only) {
    MarkNow now[256];
    int n = marks_list(now, 256), gone = 0;
    bool stamps = false;
    for (int i = 0; i < n; i++) {
        if (now[i].owner < 0 || (only >= 0 && now[i].owner != only)) continue;
        star_delete(c, now[i].obj);
        stamps |= !marks_is_pin(now[i].no);
        gone++;
    }
    if (stamps) star_refresh_free(c, LD64(G(A_MAPICON_MGR)));
    for (int i = 0; i < MARKS_RECV_MAX; i++)
        if (mk_recv[i].used && (only < 0 || mk_recv[i].owner == only)) mk_recv[i].used = false;
    return gone;
}
// Places a received marker (owner's tag as its height). False: not placed (reason logged by the caller via *why).
static bool marks_place(Cpu *c, int owner, int no, const float pos[3], const char **why) {
    int pick = marks_pick_of(no);
    uint64_t mgr = LD64(G(A_MAPICON_MGR));
    *why = "no map";
    if (pick < 0 || !in_window(mgr)) return false;
    MarkNow now[256];
    int n = marks_list(now, 256);
    if (marks_is_pin(no)) {
        for (int i = 0; i < n; i++)
            if (now[i].no == no && now[i].owner < 0) { *why = "the player's own pin of that colour is on the map"; return false; }
    } else {
        int fr = marks_free_stamps();
        if (fr >= 0 && fr <= MARKS_RESERVE) { *why = "the free stamps are kept for the player"; return false; }
        if (!in_window(LD64(mgr + 0x650))) star_refresh_free(c, mgr);
        if (!in_window(LD64(mgr + 0x650))) { *why = "no free stamp"; return false; }
    }
    if (!mk_mem) mk_mem = (uint64_t)(uintptr_t)hle_alloc(0x20);
    if (!mk_mem) return false;
    float at[3] = {pos[0], marks_tag(owner), pos[2]};
    memcpy((void *)(uintptr_t)mk_mem, at, 12);
    Cpu saved = *c;
    c->x[0] = mgr, c->x[1] = (uint64_t)pick, c->x[2] = mk_mem, c->x[3] = 0;
    guest_call(c, G(A_MAPMARK_PLACE));
    *c = saved;
    n = marks_list(now, 256);  // (placed? the copy is there with its tag)
    for (int i = 0; i < n; i++)
        if (now[i].owner == owner && now[i].no == no && marks_near(now[i].pos, at)) return true;
    *why = "the game did not take it";
    return false;
}

static void marks_send(int what, int no, const float pos[3]) {
    CoopMapMark e;
    memset(&e, 0, sizeof e);
    e.what = (uint8_t)what, e.no = (uint8_t)no;
    memcpy(e.pos, pos, 12);
    if (coop_mapmark_ok(&e) && coop_net_send_event(COOP_EV_MAPMARK, &e, sizeof e)) mk_sent++;
}

// (share_frame's event loop, game thread, in the world) a marker event: validated and queued
static void marks_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)c;
    if (type != COOP_EV_MAPMARK) return;
    if (len != (int)sizeof(CoopMapMark) || origin < 0 || origin >= COOP_MAX_PLAYERS || origin == coop_net_my_id()) return;
    CoopMapMark e;
    memcpy(&e, data, sizeof e);
    if (!coop_mapmark_ok(&e)) { LOG("[coop] marks: a bad marker event dropped\n"); return; }
    if (!marks_mode()) return;
    if (mk_q_n >= MARKS_QUEUE) { LOG("[coop] marks: queue full, a marker event dropped\n"); return; }
    struct MarkEv *q = &mk_q[mk_q_n++];
    q->what = e.what, q->no = e.no, q->owner = (uint8_t)origin;
    memcpy(q->pos, e.pos, 12);
}

static void marks_apply(Cpu *c, const struct MarkEv *q) {
    mk_got++;
    struct MarkRecv *r = mk_recv_find(q->owner, q->no, q->pos);
    if (q->what == COOP_MAPMARK_ADD) {
        if (marks_is_pin(q->no))  // (a player has one pin per colour: its new spot replaces the old copy)
            for (int i = 0; i < MARKS_RECV_MAX; i++)
                if (mk_recv[i].used && mk_recv[i].owner == q->owner && mk_recv[i].no == q->no && &mk_recv[i] != r) {
                    marks_delete_copy(c, mk_recv[i].owner, mk_recv[i].no, mk_recv[i].pos);
                    mk_recv[i].used = false;
                }
        if (r) return;  // (have it)
        int k = 0;
        while (k < MARKS_RECV_MAX && mk_recv[k].used) k++;
        const char *why = "";
        if (k == MARKS_RECV_MAX) why = "too many received markers";
        else if (marks_place(c, q->owner, q->no, q->pos, &why)) {
            mk_recv[k].used = true, mk_recv[k].no = (int8_t)q->no, mk_recv[k].owner = (int8_t)q->owner;
            memcpy(mk_recv[k].pos, q->pos, 12);
            mk_owner_seen_ns[q->owner] = plat_now_ns();
            LOG("[coop] marks: player %d's marker No %d at %.1f %.1f placed (a copy, tagged)\n", q->owner, q->no, q->pos[0], q->pos[2]);
            return;
        }
        LOG("[coop] marks: player %d's marker No %d not placed: %s\n", q->owner, q->no, why);
    } else if (r) {
        bool ok = marks_delete_copy(c, r->owner, r->no, r->pos);
        r->used = false;
        LOG("[coop] marks: player %d removed marker No %d: %s\n", q->owner, q->no, ok ? "copy removed here" : "copy not on the map");
    }
}

// Our own markers: new ones sent, gone shared ones sent as DEL (every 6th frame)
static void marks_poll(Cpu *c) {
    (void)c;
    MarkNow now[256];
    int n = marks_list(now, 256);
    if (n < 0) return;
    int m = 0;  // (the player's own, in place)
    for (int i = 0; i < n; i++)
        if (now[i].owner < 0) now[m++] = now[i];
    n = m;
    if (!mk_primed) {
        mk_known_n = 0;
        for (int i = 0; i < n; i++) mk_known_add(now[i].no, now[i].pos, false);
        mk_primed = true;
        LOG("[coop] marks: %d marker(s) on our map (not sent: they were there before)\n", n);
        return;
    }
    int mode = marks_mode();
    bool peers = coop_net_players(10.0) != 0;
    bool seen[MARKS_MAX] = {0};
    for (int i = 0; i < n; i++)
        for (int k = 0; k < mk_known_n; k++)
            if (!seen[k] && mk_known[k].no == now[i].no && marks_near(mk_known[k].pos, now[i].pos)) { seen[k] = true; break; }
    for (int k = mk_known_n - 1; k >= 0; k--) {  // gone first (a moved pin = its old spot gone, then the new one)
        if (seen[k]) continue;
        if (mk_known[k].shared && peers) {
            marks_send(COOP_MAPMARK_DEL, mk_known[k].no, mk_known[k].pos);
            LOG("[coop] marks: shared marker No %d at %.1f %.1f removed: sent\n", mk_known[k].no, mk_known[k].pos[0], mk_known[k].pos[2]);
        }
        seen[k] = seen[mk_known_n - 1];
        mk_known_del(k);
    }
    for (int i = 0; i < n; i++) {
        bool known = false;
        for (int k = 0; k < mk_known_n && !known; k++)
            known = mk_known[k].no == now[i].no && marks_near(mk_known[k].pos, now[i].pos);
        if (known) continue;
        bool share = peers && (mode == 1 || (mode == 2 && marks_is_pin(now[i].no)));
        if (share) marks_send(COOP_MAPMARK_ADD, now[i].no, now[i].pos);
        mk_known_add(now[i].no, now[i].pos, share);
        LOG("[coop] marks: new marker No %d at %.1f %.1f: %s\n", now[i].no, now[i].pos[0], now[i].pos[2],
            share ? "sent to the others" : "kept (not shared)");
    }
}

// The copies still there? Those whose owner left, a session that is over, and copies the game dropped (a save's rebuild).
static void marks_upkeep(Cpu *c, uint64_t now) {
    uint32_t heard = coop_net_players(10.0);
    if (heard) mk_session_seen_ns = now;
    else if (!mk_session_seen_ns) mk_session_seen_ns = now;
    for (int p = 0; p < COOP_MAX_PLAYERS; p++)
        if (heard >> p & 1) mk_owner_seen_ns[p] = now;
    bool over = now - mk_session_seen_ns > MARKS_SESSION_GONE_NS;
    for (int p = 0; p < COOP_MAX_PLAYERS; p++) {
        bool any = false;
        for (int i = 0; i < MARKS_RECV_MAX; i++) any |= mk_recv[i].used && mk_recv[i].owner == p;
        if (!any || (!over && now - mk_owner_seen_ns[p] <= MARKS_OWNER_GONE_NS)) continue;
        int n = marks_delete_tagged(c, p);
        LOG("[coop] marks: %s: %d copy(ies) of player %d removed\n", over ? "the session is over" : "the player is gone", n, p);
    }
    MarkNow list[256];
    int n = marks_list(list, 256);
    for (int i = 0; i < MARKS_RECV_MAX; i++) {  // (a copy that is not on the map any more is forgotten, not placed again)
        if (!mk_recv[i].used || n < 0) continue;
        bool there = false;
        for (int k = 0; k < n && !there; k++)
            there = list[k].owner == mk_recv[i].owner && list[k].no == mk_recv[i].no && marks_near(list[k].pos, mk_recv[i].pos);
        if (!there) mk_recv[i].used = false;
    }
}

// Every frame (game thread, from coop.c's net frame after map_frame)
static void marks_frame(Cpu *c) {
    static int tick;
    uint64_t now = plat_now_ns();
    if (!share_in_world() || load_on) {  // (loading, title: the pools are rebuilt; the copies are gone with them)
        mk_primed = false, mk_known_n = 0, mk_q_n = 0;
        memset(mk_recv, 0, sizeof mk_recv);
        return;
    }
    if (framepace_in_event()) return;
    ++tick;
    if (!marks_mode()) {  // (sharing off: only the leftovers of an earlier session are cleaned, 2 s apart)
        if (tick % 120 == 0) {
            int n = marks_delete_tagged(c, -1);
            if (n) LOG("[coop] marks: %d copy(ies) of an earlier session removed from the map\n", n);
        }
        return;
    }
    for (int i = 0; i < 2 && mk_q_n > 0; i++) {  // (a few a frame, in order)
        struct MarkEv q = mk_q[0];
        memmove(mk_q, mk_q + 1, sizeof mk_q[0] * (size_t)--mk_q_n);
        marks_apply(c, &q);
    }
    if (tick % 6) return;
    if (!mk_primed) {  // (the first poll of this world: leftovers of an earlier session first)
        int n = marks_delete_tagged(c, -1);
        if (n) LOG("[coop] marks: %d copy(ies) of an earlier session removed from the map\n", n);
        mk_session_seen_ns = 0;
    }
    marks_poll(c);
    if (tick % 30 == 0) marks_upkeep(c, now);
}
// (coop_reset: the game rebooted: guest memory is gone)
static void marks_reset(void) { mk_mem = 0; }
