// Part of runtime/coop.c (included there, same translation unit): shared cutscenes, shrine entrance / tower gates /
// leaving a shrine, and the other players' figures during our events.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/story.inc, evcalm.inc and the parts of gate.inc coop_share.inc does not have (the tower
// pedestal gate, the shrine door flag, the shrine ride, leaving a shrine).
//
// Everything here is polling and guest calls: no function hook (hle_override does nothing in Native mode).
//
// SAFETY RULE: nothing that STARTS an event or moves Link in our game is on by default. A cutscene, an elevator ride or a
// pedestal scene started for the other player at the wrong moment can hold a save in an event that never ends. What is
// passive is on: reading which event runs, telling the other players about it, hiding a figure that plays the same
// cutscene as our Link, and setting the Open_DungeonNNN flag of a shrine door the other player opened (the map reacts to
// the flag by itself: the reference does the same when it cannot play the scene).
//
// Switches (the reference's names; = 0 turns off, except where marked =1 turns ON):
//   SAVAGEWIND_COOP_STORY=0         nothing of the story part (no watching, no telling)
//   SAVAGEWIND_COOP_STORY_START=1   OFF by default: start the other player's shared cutscene here (event_start)
//   SAVAGEWIND_COOP_MONK=1          OFF by default (needs STORY_START): the shrine monk's scene together (the barrier signal)
//   SAVAGEWIND_COOP_DEMOCALM=0      the figures of players who play the same cutscene as our Link stay out of sight
//   SAVAGEWIND_COOP_GATE=0          the gate part: no scan, no telling (tower activation, leaving a shrine, a door scene)
//   SAVAGEWIND_COOP_GATE_ACT=1      OFF by default: act on what the others tell: follow a tower activation, play the door
//                                   scene, ride the shrine elevator together (all of them start an event here)
//   SAVAGEWIND_COOP_GATE_LOCK=1     OFF by default: a tower pedestal stays frozen until every player of the area is near it
//   SAVAGEWIND_COOP_SHRINEDOOR=0    no Open_DungeonNNN sharing (the flag, with players within the share radius)
//   SAVAGEWIND_COOP_DOORSCENE=0, _DOORSTART=0, _RIDETOGETHER=0   the parts of GATE_ACT, one by one
//   LARECOMP_COOP_NO_SHRINEBRING=1  off: one player riding into a shrine takes every other player of the overworld along (the
//                                   user's wish, 2026-12-01): each is put on that elevator with the travel effect and rides too
//
// Not ported, and why:
//  - story_hold (our game waits in a sleep loop for the other game to start the cutscene): it blocks the game thread and
//    pumps the net queue by hand; a cutscene started by the other game starts a little later here instead (STORY_WAIT_NS
//    of retries), and the acknowledgement events (13) are not sent.
//  - castle.inc / memories.inc: the castle's and the Captured Memories' cutscenes are classified as each player's own here
//    (story_shared says no), the reference shares them with special rules this tree does not have.
//  - leave_follow: after the other player left a shrine the reference teleported our Link onto the exit elevator (poking the
//    player position). A forced move is not done: only the log says "the other player left <area>".
//  - the avatars' collision bodies parked during events (objects.inc collide_frame: coop_collide.inc does it, from story_calm.held,
//    by polling) and EVANIM (the figures keep animating during our events: an actor job swap): needs function hooks; the figures'
//    own animation is driven by polling here.
//  - the dev commands (event, evdump, evscan, storybusy).
//
// Game side (1.9.0): evt::Manager slot 0x7001e3a638, its active event at +0x1d2b8, whose flow name is a char * at +0x68 and
// entry name a char * at +0xc0. Starting an event by name: Metadata ctor / setNames, a request {the actor's matrix (0x30
// bytes), u32 0x101 at +0x30, &meta at +0x38, 0 at +0x40, the actor at +0x48}, evt::Manager::callEvent(mgr, &request) (the
// game's own map-unit event AI does exactly that). A cutscene called inside a running event (Demo_CallDemo) is not a new
// event: the event's list keeps the preloaded flows (u32 count at +8, array at +0x10: flow char * at entry+0x18, entry name
// char * at +0x70) and a stack of entry indices (u8 at +0x1e8 + depth, depth u32 at +0x1f0). Tower pedestals
// (FldObj_DownloadTerminal_A_01) and shrine elevators (DgnObj_EntranceElevator*): the output signal bit is the u32 at
// +0x71c, set with 0x70015335d8(actor, bit, on): the pedestal's BasicSig -> LinkTagAnd -> EventTag Demo004_0 (the shrine
// pedestal DgnObj_EntranceTerminal: Demo008_0, the monk's barrier DgnObj_GoalShield_A: Demo033_0).
//
// Integration (see the report): story_frame_all(c, pinfo, p) once per frame in net_frame after share_frame;
// story_event(...) from share_frame's event loop; story_calm_hide(f, pos) where each figure's position is written;
// story_not_in_world(), story_reset().
const char *framepace_event_name(void);  // hle/framepace.c
#define STORY_EV_RIDE 3    // (the reference's EV_GATE_RIDE: our tower pedestal was activated)
#define STORY_EV_LEAVE 4   // (EV_GATE_LEAVE: we left a shrine another player is still in)
#define STORY_EV_STORY 7   // (EV_STORY: a shared cutscene started in the sender's game)
#define STORY_EV_ACK 13    // (EV_STORY_ACK: not sent here; a received one is only logged)
#define A_EVT_MGR_SLOT 0x7001e3a638ull
#define A_EVT_META_CTOR 0x7001112508ull
#define A_EVT_META_NAMES 0x7001112794ull
#define A_EVT_META_DTOR 0x70011128b4ull
#define A_EVT_CALL 0x700110d590ull
#define A_EVT_EMPTY_STR 0x70015e615bull
#define A_SET_OUT_SIGNAL 0x70015335d8ull  // (actor, bit, bool on)
#define STORY_RADIUS 50.0f
#define STORY_WAIT_NS 150000000000ull  // the other player's cutscene waits this long for a free moment here
#define STORY_DEDUP_NS 60000000000ull
#define STORY_CALM_R 80.0f             // figures within this of our Link hide during a shared cutscene
#define STORY_PARK_M 60.0f             // ... put this far under their place
#define GATE_RADIUS 20.0f
#define GATE_MAX 8
#define GATE_REGION 500.0f
#define GATE_SIGNAL 0x71c
#define SHRINE_DECK_R 1.8f
#define SHRINE_RIDE_WAIT_NS 10000000000ull
typedef struct { char flow[48], entry[48]; float pos[3]; uint32_t area; } StoryEv;
typedef struct { char flow[48], entry[48]; uint32_t started; } StoryAck;
typedef struct { float pos[3]; char event[32]; } GateRide;
typedef struct { uint32_t area; char name[64]; } GateLeave;
_Static_assert(sizeof(StoryEv) <= COOP_EVENT_DATA && sizeof(StoryAck) <= COOP_EVENT_DATA &&
               sizeof(GateRide) <= COOP_EVENT_DATA && sizeof(GateLeave) <= COOP_EVENT_DATA, "story events fit an event");
_Static_assert(sizeof(StoryEv) == 112 && sizeof(GateRide) == 44 && sizeof(GateLeave) == 68, "wire format (the reference's)");

static bool story_sw(const char *env, int *cache, bool def) {  // (def: the value without the variable; "0" / "1" otherwise)
    if (*cache < 0) {
        const char *e = getenv(env);
        *cache = e && *e ? *e != '0' : def;
    }
    return *cache;
}
static bool story_on(void) { static int on = -1; return story_sw("SAVAGEWIND_COOP_STORY", &on, true); }
static bool story_start_on(void) { static int on = -1; return story_on() && story_sw("SAVAGEWIND_COOP_STORY_START", &on, false); }
static bool story_monk_on(void) { static int on = -1; return story_start_on() && story_sw("SAVAGEWIND_COOP_MONK", &on, false); }
static bool story_calm_on(void) { static int on = -1; return story_sw("SAVAGEWIND_COOP_DEMOCALM", &on, true); }
static bool gate_on(void) { static int on = -1; return story_sw("SAVAGEWIND_COOP_GATE", &on, true); }
static bool gate_act_on(void) { static int on = -1; return gate_on() && story_sw("SAVAGEWIND_COOP_GATE_ACT", &on, false); }
static bool gate_lock_on(void) { static int on = -1; return gate_on() && story_sw("SAVAGEWIND_COOP_GATE_LOCK", &on, false); }
static bool sdoor_on(void) { static int on = -1; return gate_on() && story_sw("SAVAGEWIND_COOP_SHRINEDOOR", &on, true); }
static bool sdoor_scene_on(void) { static int on = -1; return gate_act_on() && story_sw("SAVAGEWIND_COOP_DOORSCENE", &on, true); }
static bool sdoor_start_on(void) { static int on = -1; return gate_act_on() && story_sw("SAVAGEWIND_COOP_DOORSTART", &on, true); }
static bool ride_on(void) { static int on = -1; return gate_act_on() && story_sw("SAVAGEWIND_COOP_RIDETOGETHER", &on, true); }
static bool bring_on(void) { static int off = -1; return gate_on() && !env_off_once("LARECOMP_COOP_NO_SHRINEBRING", &off); }

static uint64_t story_mem;  // guest scratch: metadata 0x200, request 0x60, two names 0x80 each (reset on reboot)
static uint64_t story_pinfo(void) {
    uint64_t p = LD64(G(A_PLAYER_INFO));
    return in_window(p) ? p : 0;
}
static bool story_world(void) { return share_in_world() && !load_on; }
static bool story_text(uint64_t p, char *out, size_t cap) {  // (a printable C string at a guest pointer)
    if (!in_window(p) || !in_window(p + 64)) return false;
    const char *s = (const char *)(uintptr_t)p;
    size_t n = 0;
    while (n < cap - 1 && s[n] >= 0x20 && s[n] < 0x7f) n++;
    if (!n || n >= cap - 1 || s[n]) return false;
    memcpy(out, s, n + 1);
    return true;
}
static uint64_t story_event_ptr(void) {  // the manager's active event, 0 when none
    uint64_t mgr = LD64(G(A_EVT_MGR_SLOT));
    uint64_t ev = in_window(mgr) ? LD64(mgr + 0x1d2b8) : 0;
    return in_window(ev) && in_window(ev + 0x100) ? ev : 0;
}
static bool story_event_names(uint64_t ev, char flow[48], char entry[48]) {
    if (!ev || !story_text(LD64(ev + 0x68), flow, 48)) return false;
    if (!story_text(LD64(ev + 0xc0), entry, 48)) snprintf(entry, 48, "%s", flow);
    return true;
}
static bool story_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static float story_dist(const float a[3], const float b[3]) { return proj_dist3(a, b); }

// Starts an event by name with `actor` as its actor (game thread). The registers are the caller's: kept as they were.
static bool story_event_start(Cpu *c, uint64_t actor, const char *flow, const char *entry) {
    if (!story_mem) story_mem = (uint64_t)(uintptr_t)hle_alloc(0x400);
    uint64_t slot = LD64(G(A_EVT_MGR_SLOT)), mgr = in_window(slot) ? slot : 0;
    if (!story_mem || !mgr || !in_window(actor) || !in_window(actor + ACTOR_MTX + 0x30) || strlen(flow) >= 0x80 ||
        strlen(entry) >= 0x80)
        return false;
    uint64_t meta = story_mem, req = story_mem + 0x200, fn = story_mem + 0x280, en = story_mem + 0x300;
    memset((void *)(uintptr_t)story_mem, 0, 0x400);
    memcpy((void *)(uintptr_t)fn, flow, strlen(flow) + 1);
    memcpy((void *)(uintptr_t)en, entry, strlen(entry) + 1);
    Cpu saved = *c;
    c->x[0] = meta;
    guest_call(c, G(A_EVT_META_CTOR));
    *c = saved;
    c->x[0] = meta, c->x[1] = fn, c->x[2] = en, c->x[3] = G(A_EVT_EMPTY_STR);
    guest_call(c, G(A_EVT_META_NAMES));
    *c = saved;
    memcpy((void *)(uintptr_t)req, (const void *)(uintptr_t)(actor + ACTOR_MTX), 0x30);
    ST32(req + 0x30, 0x101);
    ST64(req + 0x38, meta);
    ST64(req + 0x40, 0);
    ST64(req + 0x48, actor);
    c->x[0] = mgr, c->x[1] = req;
    guest_call(c, G(A_EVT_CALL));
    bool ok = c->x[0] & 1;
    *c = saved;
    c->x[0] = meta;
    guest_call(c, G(A_EVT_META_DTOR));
    *c = saved;
    return ok;
}
static bool story_signal(Cpu *c, uint64_t actor) {  // an actor's output signal bit 0 on (the map links do the rest)
    if (!in_window(actor)) return false;
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = 0, c->x[2] = 1;
    guest_call(c, G(A_SET_OUT_SIGNAL));
    *c = saved;
    return true;
}

// ---- which cutscenes are shared
// Each player's own events (the reference's test logs, 2026-11-08 / 13 / 15 / 20): chest (Demo000), item fanfare (Demo002),
// rune terminal (Demo003), game over (Demo006), shrine entrances and elevators (Demo008), shrine signal camera cuts (Demo024),
// arriving after a load (Demo025, Demo318), the shrine monk (Demo033: the clear is shared), the game's "system demos" (Demo001
// cooking, Demo005 warp, Demo010 first telescope use, Demo017 hidden Korok, Demo042 first-time demo, Demo048 fall into the
// void), an inn's night (Demo007, Demo011), a great fairy's armour upgrade (Demo029, Demo045), Hestu's dance (Demo707).
// Here also the castle and the Captured Memories (their special rules are not ported): HyruleCastle, Demo126..148, Demo309,
// Demo712, Demo720, RememberTag.
static bool story_own(const char *flow, const char *entry) {
    static const char *const own[] = {"Demo000_", "Demo001_", "Demo002_", "Demo003_", "Demo004_", "Demo005_", "Demo006_",
                                      "Demo007_", "Demo008_", "Demo010_", "Demo011_", "Demo017_", "Demo024_", "Demo025_",
                                      "Demo029_", "Demo033_", "Demo042_", "Demo043_", "Demo045_", "Demo048_", "Demo164_",
                                      "Demo318_", "Demo707_", "Demo710_",
                                      "Demo139_", "Demo141_", "Demo142_", "Demo143_", "Demo145_", "Demo146_", "Demo147_",
                                      "Demo148_", "Demo309_", "Demo712_", "Demo720_"};
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        if (story_starts(flow, own[i])) return true;
    int n = 0;
    char tail = 0;
    if (strlen(flow) == 9 && sscanf(flow, "Demo%3d_%c", &n, &tail) == 2 && tail == '0' && n >= 126 && n <= 138) return true;
    if (!strcmp(flow, "HyruleCastle") || !strcmp(flow, "RememberTag")) return true;
    (void)entry;
    return false;
}
static bool story_monk_cut(const char *flow, const char *entry) {
    return !strcmp(flow, "Demo033_0") && !strcmp(entry, "Demo033_0") && story_monk_on();
}
static bool story_shared(const char *flow, const char *entry) {
    if (story_monk_cut(flow, entry)) return true;
    { int cc = castle_story_class(flow, entry); if (cc) return cc == 1; }
    // a Divine Beast terminal (Demo044_0 Access00..04) lowers the terminal count: played for the other player too it would
    // count twice (its flag is shared instead)
    if (!strncmp(flow, "Demo044_", 8) && !strncmp(entry, "Access", 6)) return false;
    // (a conversation - entry "Talk*" - stays each player's own: they press A at the NPC themselves)
    return (story_starts(flow, "Demo") || story_starts(flow, "SDemo_") || story_starts(flow, "Npc_King_")) &&
           !story_own(flow, entry) && strncmp(entry, "Talk", 4);
}
static float story_range(const char *flow, const char *entry) {
    return castle_story_range(flow, entry, story_monk_cut(flow, entry) ? 100000.0f : STORY_RADIUS);  // (the monk: anywhere in the same shrine)
}

// ---- cutscenes called inside a running event (a talk that ends in a cutscene)
static bool story_calldemo_shape(uint64_t l) {
    if (!in_window(l) || !in_window(l + 0x200)) return false;
    uint32_t n = LD32(l + 8), depth = LD32(l + 0x1f0);
    uint64_t arr = LD64(l + 0x10);
    if (n < 1 || n > 32 || depth > 7 || !in_window(arr)) return false;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t e = LD64(arr + i * 8);
        char t[48];
        if (!in_window(e) || !story_text(LD64(e + 0x18), t, sizeof t)) return false;
    }
    return true;
}
// true (with its names) when a called cutscene starts: the depth of the called-demo stack went up
static bool story_calldemo_watch(uint64_t ev, char flow[48], char entry[48]) {
    static uint64_t w_ev;
    static uint32_t w_depth;
    if (ev != w_ev) w_ev = ev, w_depth = 0;
    if (!story_calldemo_shape(ev)) return false;
    uint32_t depth = LD32(ev + 0x1f0), was = w_depth;
    w_depth = depth;
    if (depth <= was) return false;
    uint8_t idx = LD8(ev + 0x1e8 + depth);
    if (idx >= LD32(ev + 8)) return false;
    uint64_t e = LD64(LD64(ev + 0x10) + idx * 8);
    if (!story_text(LD64(e + 0x18), flow, 48)) return false;
    if (!story_text(LD64(e + 0x70), entry, 48)) snprintf(entry, 48, "%s", flow);
    LOG("[coop] story: cutscene %s / %s called inside the running event (depth %u)\n", flow, entry, depth);
    return true;
}

// ---- state
static struct { StoryEv e; bool pending; uint64_t at; } story_in;          // the other player's cutscene, to start here
static struct { char flow[48], entry[48]; uint64_t at; } story_done[8];    // events that ran here (dedup)
static struct { char flow[48], entry[48]; uint64_t at; } story_mine;       // the one we started for them (not sent back)
static struct { bool held, scene; char flow[48], entry[48]; } story_calm;  // (this frame) an event holds our Link / shared cutscene
static struct { uint64_t actor, unit; uint32_t unit_id, hash; float pos[3]; bool frozen, tower, activated; } gates[GATE_MAX];
static int gate_n;
static CoopShrineRide ride_boarded;
static struct { bool on; uint64_t until_ns; CoopShrineRide r; } ride_wait;  // a ride request that came during our scene
static uint64_t ride_follow_ns;
static struct { bool on; uint64_t until_ns, moved_ns; int moves; CoopShrineRide r; } ride_bring;  // we are being taken into a shrine
static bool ride_riding;
static struct { bool on; uint64_t until_ns; GateRide r; } gate_pending;     // a tower activation to follow once our scene ends
static struct { bool on; uint64_t until_ns; GateLeave l; } leave_pending;
static uint64_t door_sent_ns[140];                                           // (when each shrine door was last sent)
static struct { int d; uint64_t until_ns; } door_retry;                      // a door opened while we were not in the world
static uint64_t door_scene_from_partner_ns;
static struct { uint32_t dungeon; uint64_t at_ns; } door_check;              // the scene did not start: set the flag
static struct { uint64_t obj[140]; uint32_t crc[140]; uint8_t val[140]; bool mapped, seeded; uint64_t next_ns; } doorw;
static uint64_t story_monk_sent_ns;

// ---- a cutscene started here (a new event, or one called from inside the running event)
static bool beast_join_quiet(void);  // (coop_beast.inc)
static void story_started(const char *flow, const char *entry, uint64_t now, uint32_t here) {
    bool replayed = story_mine.at && now - story_mine.at < 30000000000ull && !strcmp(flow, story_mine.flow) &&
                    !strcmp(entry, story_mine.entry);
    if (replayed) story_mine.at = 0;
    // the other player's same cutscene, still waiting to start here: it just did on its own
    if (story_in.pending && !strcmp(story_in.e.flow, flow) && !strcmp(story_in.e.entry, entry)) story_in.pending = false;
    int k = 0;
    for (int i = 1; i < 8; i++)
        if (story_done[i].at < story_done[k].at) k = i;
    snprintf(story_done[k].flow, sizeof story_done[k].flow, "%s", flow);
    snprintf(story_done[k].entry, sizeof story_done[k].entry, "%s", entry);
    story_done[k].at = now;
    if (!replayed && beast_join_quiet()) {  // (coop_beast.inc: our late start of another player's boss fight)
        LOG("[coop] story: cutscene %s / %s here: our own catch-up of another player's boss fight, not sent\n", flow, entry);
        return;
    }
    if (replayed || !story_shared(flow, entry) || !coop_net_players(5.0)) return;
    uint64_t pi = story_pinfo();
    if (!pi) return;
    StoryEv e;
    memset(&e, 0, sizeof e);
    snprintf(e.flow, sizeof e.flow, "%s", flow);
    snprintf(e.entry, sizeof e.entry, "%s", entry);
    memcpy(e.pos, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    e.area = here;
    bool sent = coop_net_send_event(STORY_EV_STORY, &e, sizeof e);
    LOG("[coop] story: cutscene %s / %s here: %s\n", flow, entry, sent ? "told the other players" : "queue full");
}

// The pedestal scene of ours starts: a free partner near us plays theirs at once (door number 0xffff)
static uint32_t gate_players_near(const float me[3], uint32_t here, uint32_t *which);
static void sdoor_scene_started(const char *flow, uint32_t here) {
    if (!sdoor_start_on() || strncmp(flow, "Demo008_", 8)) return;
    uint64_t now = plat_now_ns();
    if (door_scene_from_partner_ns && now - door_scene_from_partner_ns < 15000000000ull) return;  // (theirs, not ours)
    float me[3];
    if (!player_pos(me) || local_area() != here || share_area(NULL, 0) != crc32_text("MainField")) return;
    CoopShrineDoor door = {COOP_SHRINE_DOOR_SCENE, {me[0], me[1], me[2]}};
    uint32_t which = 0, n = gate_players_near(me, here, &which);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++)
        if (which >> pid & 1) coop_net_send_event_to(pid, COOP_EV_SHRINE_DOOR, &door, sizeof door);
    LOG("[coop] shrine: our door scene %s started: told %u nearby players\n", flow, n);
}

// The monk's barrier (DgnObj_GoalShield_A): its signal reaches the EventTag Demo033_0 as when Link walks into it
static uint64_t story_monk_shield;
static int story_monk_want(const char *n) { return story_starts(n, "DgnObj_GoalShield") ? 0 : -1; }
static void story_monk_seen(uint64_t a, const char *n) {
    (void)n;
    if (!story_monk_shield) story_monk_shield = a;
}
static bool story_monk_signal(Cpu *c, uint64_t pa) {
    story_monk_shield = 0;
    walk_actors(c, pa, story_monk_want, story_monk_seen);
    return story_monk_shield && story_signal(c, story_monk_shield);
}

// ---- once a frame: the running event, the cutscene calm, the other player's cutscene to start
static void story_frame(Cpu *c, uint64_t pinfo) {
    static uint64_t last_ev;
    static unsigned logged;
    uint64_t now = plat_now_ns(), ev = story_event_ptr();
    uint32_t here = local_area();
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    char my_as[48] = "";
    if (in_window(pa)) snprintf(my_as, sizeof my_as, "%s", as_layer_name(as_layer_rec(pa, 0, 0)));
    // -- the calm: an event holds our Link (talk, fanfare, cutscene: a scene / Demo* / Talk* AS plays on him); a shared one
    bool held = false, scene = false;
    char f[48] = "", en[48] = "";
    if (story_calm_on() && ev && story_world()) {
        // (no AS: a load; a background event leaves him on his usual ASes: not held)
        held = my_as[0] && (story_starts(my_as, "Demo") || story_starts(my_as, "Talk") || (as_count > 1 && !as_index(my_as)));
        if (held && story_event_names(ev, f, en)) {
            scene = story_shared(f, en);
            if (!scene && story_calldemo_shape(ev)) {  // (a cutscene called inside a talk)
                uint32_t depth = LD32(ev + 0x1f0);
                uint8_t idx = depth ? LD8(ev + 0x1e8 + depth) : 0xff;
                uint64_t e = idx < LD32(ev + 8) ? LD64(LD64(ev + 0x10) + idx * 8) : 0;
                char cf[48], ce[48];
                if (in_window(e) && story_text(LD64(e + 0x18), cf, sizeof cf)) {
                    if (!story_text(LD64(e + 0x70), ce, sizeof ce)) snprintf(ce, sizeof ce, "%s", cf);
                    if (story_shared(cf, ce)) scene = true, memcpy(f, cf, sizeof f), memcpy(en, ce, sizeof en);
                }
            }
        }
    }
    if (held != story_calm.held && logged < 400)
        logged++, LOG("[coop] story: %s (AS %s)\n", held ? "an event holds our Link" : "our Link is free again", my_as);
    if ((scene != story_calm.scene || (scene && strcmp(f, story_calm.flow))) && logged < 400)
        logged++, LOG("[coop] story: %s%s%s%s\n", scene ? "shared cutscene " : "shared cutscene over: figures shown again",
                      scene ? f : "", scene ? " / " : "", scene ? en : "");
    story_calm.held = held, story_calm.scene = scene;
    snprintf(story_calm.flow, sizeof story_calm.flow, "%s", f);
    snprintf(story_calm.entry, sizeof story_calm.entry, "%s", en);
    if (!story_on()) return;
    // -- an event started here
    if (ev != last_ev) {
        last_ev = ev;
        char flow[48], entry[48];
        if (story_event_names(ev, flow, entry)) {
            if (logged < 400) logged++, LOG("[coop] story: event now %s / %s\n", flow, entry);
            story_started(flow, entry, now, here);
            sdoor_scene_started(flow, here);
        }
    }
    {   // a cutscene called from inside the running event (not inside flows each player runs on their own)
        static const char *const solo[] = {"ClearRemains", "DisplayShop", "ArmorProcessing", "HorseAssociation"};
        char flow[48], entry[48], of[48] = "", oe[48] = "";
        bool ok = story_calldemo_watch(ev, flow, entry) && story_event_names(ev, of, oe);
        if (ok && (story_starts(of, "Demo") || story_starts(of, "SDemo_"))) ok = story_shared(of, oe);
        for (size_t i = 0; ok && i < sizeof solo / sizeof *solo; i++)
            if (story_starts(of, solo[i])) ok = false;
        if (ok) story_started(flow, entry, now, here);
    }
    if (!story_start_on()) {  // (the cutscene of another player is only logged, see story_event)
        story_in.pending = false;
        return;
    }
    // -- the monk's barrier was signalled and nothing started: start the scene directly
    if (story_monk_sent_ns && now - story_monk_sent_ns > 5000000000ull && !ev && story_world()) {
        story_monk_sent_ns = 0;
        if (story_mine.at && !strcmp(story_mine.flow, "Demo033_0")) {
            bool ok = story_event_start(c, pa, "Demo033_0", "Demo033_0");
            story_mine.at = ok ? now : 0;
            LOG("[coop] story: the monk's barrier started nothing here; scene started directly: %s\n", ok ? "yes" : "no");
        }
    }
    // -- the other player's cutscene
    if (!story_in.pending) return;
    StoryEv *e = &story_in.e;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    float d = story_dist(me, e->pos);
    const char *why = NULL;
    for (int i = 0; i < 8 && !why; i++)
        if (story_done[i].at && now - story_done[i].at < STORY_DEDUP_NS && !strcmp(story_done[i].flow, e->flow) &&
            !strcmp(story_done[i].entry, e->entry))
            why = "it ran here already";
    if (!why && e->area != here) why = "another area";
    if (!why && !story_shared(e->flow, e->entry)) why = "not shared here now";
    if (!why && d > story_range(e->flow, e->entry)) why = "too far";
    if (!why && ev && story_starts(my_as, "Demo006_")) why = "our Link is dead";  // (the game over scene)
    if (!why && now - story_in.at > STORY_WAIT_NS) why = "no moment free of other events";
    if (why) {
        story_in.pending = false;
        castle_missed(e->flow, e->entry, why);
        LOG("[coop] story: not starting %s / %s here (%s; %.0f m)\n", e->flow, e->entry, why, d);
        return;
    }
    if (ev || !story_world() || share_paused()) return;  // (wait: an event runs, a load, a menu)
    bool monk = story_monk_cut(e->flow, e->entry) && story_monk_signal(c, pa);
    if (monk) story_monk_sent_ns = now, LOG("[coop] story: the monk's barrier signalled here (the other player talks to the monk)\n");
    if (monk || story_event_start(c, memories_actor(c, e->flow, e->entry, pa), e->flow, e->entry) ||
        story_event_start(c, pa, e->flow, e->entry)) {
        story_in.pending = false;
        // (the event becomes the manager's active one a frame or more later: recognised by its names, never sent back)
        snprintf(story_mine.flow, sizeof story_mine.flow, "%s", e->flow);
        snprintf(story_mine.entry, sizeof story_mine.entry, "%s", e->entry);
        story_mine.at = now;
        LOG("[coop] story: started the other player's cutscene %s / %s here (%.0f m from where it began there)\n", e->flow,
            e->entry, d);
    }
}

// The other player's cutscene (game thread): only started here with STORY_START=1; else it is just said
static void story_ev(const uint8_t *data, int len) {
    static unsigned said;
    if (len != (int)sizeof(StoryEv)) return;
    StoryEv e;
    memcpy(&e, data, sizeof e);
    e.flow[sizeof e.flow - 1] = e.entry[sizeof e.entry - 1] = 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(e.pos[i]) || fabsf(e.pos[i]) > 100000.0f) return;
    if (!story_on() || !story_shared(e.flow, e.entry)) return;
    if (!story_start_on()) {
        if (said++ < 40) LOG("[coop] story: the other player's cutscene %s / %s (not started here: STORY_START is off)\n", e.flow, e.entry);
        return;
    }
    story_in.e = e, story_in.pending = true, story_in.at = plat_now_ns();
    LOG("[coop] story: the other player's cutscene %s / %s\n", e.flow, e.entry);
}

// ---- gates: shrine elevators and tower pedestals around us (MainField), found once a second
static bool gate_alive(const typeof(gates[0]) *g) {
    return in_window(g->actor) && in_window(g->unit) && LD32(g->unit + UNIT_ID) == g->unit_id &&
           LD64(g->unit + UNIT_ACTOR) == g->actor && LD8(g->actor + PROC_STATE) != 3;
}
static void gate_freeze(typeof(gates[0]) *g, bool on) {
    uint8_t f = LD8(g->actor + ENEMY_FLAGS);
    ST8(g->actor + ENEMY_FLAGS, on ? (uint8_t)(f | ENEMY_SKIP_AI) : (uint8_t)(f & ~ENEMY_SKIP_AI));
    g->frozen = on;
}
static bool gate_elevator_name(const char *n) { return !strncmp(n, "DgnObj_EntranceElevator", 23); }
static bool gate_tower_name(const char *n) { return !strcmp(n, "FldObj_DownloadTerminal_A_01"); }
static int gate_want(const char *n) { return gate_elevator_name(n) || gate_tower_name(n) ? 0 : -1; }
static float gate_me[3];
static void gate_seen(uint64_t a, const char *name) {
    float p[3];
    if (enemy_dist(a, gate_me, p) > 60.0f) return;
    int k = 0;
    while (k < gate_n && gates[k].actor != a) k++;
    if (k < gate_n || gate_n >= GATE_MAX) return;
    bool tower = gate_tower_name(name);
    gates[gate_n].actor = a, gates[gate_n].unit = LD64(a + PROC_UNIT), gates[gate_n].unit_id = LD32(a + PROC_ID);
    gates[gate_n].hash = tower ? 0 : actor_hash(share_c, a);
    memcpy(gates[gate_n].pos, p, 12);
    gates[gate_n].frozen = false, gates[gate_n].tower = tower;
    gates[gate_n].activated = tower && (LD32(a + GATE_SIGNAL) & 1) != 0;
    gate_n++;
    LOG("[coop] gate: %s %s at %.1f %.1f %.1f\n", tower ? "tower pedestal" : "shrine elevator", name, p[0], p[1], p[2]);
}
static void gate_scan(Cpu *c, uint64_t pa, const float me[3]) {
    share_c = c;
    memcpy(gate_me, me, 12);
    walk_actors(c, pa, gate_want, gate_seen);
}
// A load or an area change: the actors are gone (or found again); a frozen flag is runtime only, nothing is written
static void gate_forget(void) {
    gate_n = 0;
    ride_boarded.hash = 0;
    ride_follow_ns = 0, ride_riding = false, ride_wait.on = false, gate_pending.on = false;
    ride_bring.on = false;
}

// Players in our area, within the share radius of `me`, fresh and in the world: how many, and which (a bit per player id)
static uint32_t gate_players_near(const float me[3], uint32_t here, uint32_t *which) {
    uint32_t peers = coop_net_world_players(1.0), n = 0;
    float radius = share_radius();
    *which = 0;
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        if (!(peers >> pid & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&rs, &age) && age < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here;
        coop_net_view(-1);
        if (ok && story_dist(me, rs.pos) < radius) *which |= 1u << pid, n++;
    }
    return n;
}
// A pedestal is open when every world player of its region (same area, within GATE_REGION m) is within GATE_RADIUS of it
static bool gate_open(const float pos[3], uint32_t here) {
    uint32_t w = coop_net_world_players(5.0);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        if (!(w >> pid & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool ok = coop_net_get_remote(&rs, &age) && age < 5.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == here;
        coop_net_view(-1);
        if (!ok) continue;
        float dx = rs.pos[0] - pos[0], dy = rs.pos[1] - pos[1], dz = rs.pos[2] - pos[2];
        if (dx * dx + dz * dz > GATE_REGION * GATE_REGION) continue;  // (another region)
        if (dx * dx + dy * dy + dz * dz >= GATE_RADIUS * GATE_RADIUS) return false;
    }
    return true;
}

// ---- tower activation together (GATE_ACT): the other player's pedestal was activated; ours gets the same signal
static void gate_follow(Cpu *c, const GateRide *r, uint64_t pinfo) {
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    float d = story_dist(r->pos, me);
    char area[96];
    share_area(area, sizeof area);
    bool overworld = !strcmp(area, "MainField");
    if (!story_world() || !overworld || d > GATE_RADIUS + 15.0f) {
        gate_pending.until_ns = 0;
        LOG("[coop] gate: the other player started a tower %.0f m away; not following%s\n", d,
            overworld ? "" : " (we are not in the overworld)");
        return;
    }
    const char *evn = framepace_event_name();
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (!strcmp(evn, "Demo004_0") || !strcmp(evn, "Demo164_0") ||
        (in_window(pa) && story_starts(as_layer_name(as_layer_rec(pa, 0, 0)), "Demo004_"))) {
        gate_pending.until_ns = 0;
        LOG("[coop] gate: tower cutscene already running here (%s)\n", evn);
        return;
    }
    if (framepace_in_event() || share_paused()) {
        if (!gate_pending.until_ns) {
            gate_pending.until_ns = plat_now_ns() + 15000000000ull;
            LOG("[coop] gate: the other player started a tower; following when the scene here ends\n");
        }
        gate_pending.on = true, gate_pending.r = *r;
        return;
    }
    typeof(gates[0]) *g = NULL;
    for (int pass = 0; pass < 2 && !g; pass++) {
        for (int i = 0; i < gate_n; i++) {
            float ex = gates[i].pos[0] - r->pos[0], ez = gates[i].pos[2] - r->pos[2];
            if (gates[i].tower && ex * ex + ez * ez < 25.0f && gate_alive(&gates[i])) g = &gates[i];
        }
        if (!g && !pass) gate_scan(c, pa, me);
    }
    if (!g) {  // (not loaded yet: asked again for a few seconds)
        uint64_t now = plat_now_ns();
        if (!gate_pending.until_ns || now > gate_pending.until_ns) gate_pending.until_ns = now + 15000000000ull;
        gate_pending.on = true, gate_pending.r = *r;
        return;
    }
    gate_pending.until_ns = 0;
    if (g->frozen) gate_freeze(g, false);
    g->activated = true;
    story_signal(c, g->actor);  // (BasicSig -> LinkTagAnd -> EventTag Demo004_0)
    LOG("[coop] gate: activating tower pedestal at %.1f %.1f %.1f with the other player\n", g->pos[0], g->pos[1], g->pos[2]);
}
static void gate_pending_frame(Cpu *c, uint64_t now, uint64_t pinfo) {
    if (!gate_pending.on) return;
    if (now > gate_pending.until_ns) {
        gate_pending.on = false, gate_pending.until_ns = 0;
        LOG("[coop] gate: not following the tower activation (a scene kept running or the pedestal is not loaded)\n");
        return;
    }
    if (framepace_in_event() || share_paused()) return;
    gate_pending.on = false;
    gate_follow(c, &gate_pending.r, pinfo);
}
static void gate_follow_ev(Cpu *c, const uint8_t *data, int len) {
    if (len != (int)sizeof(GateRide) || !gate_on()) return;
    GateRide r;
    memcpy(&r, data, sizeof r);
    if (memcmp(r.event, "Demo004_0", sizeof "Demo004_0")) return;
    for (int i = 0; i < 3; i++)
        if (!isfinite(r.pos[i]) || fabsf(r.pos[i]) > 100000.0f) return;
    uint64_t pi = story_pinfo();
    if (!pi || !story_world()) return;
    if (!gate_act_on()) {
        float me[3];
        memcpy(me, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
        LOG("[coop] gate: the other player activated a tower %.0f m away (not followed: GATE_ACT is off)\n",
            story_dist(r.pos, me));
        return;
    }
    gate_follow(c, &r, pi);
}

// ---- shrine door (Demo008_0 sets Open_DungeonNNN; the map's links react to the flag: shutter and travel point)
static bool sdoor_close(const float a[3], const float b[3]) { return story_dist(a, b) < share_radius(); }
static void sdoor_tell(const CoopShrineDoor *door, uint32_t here, const float me[3], uint32_t *n_out) {
    uint32_t which = 0, n = gate_players_near(me, here, &which), sent = 0;
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++)
        if ((which >> pid & 1) && coop_net_send_event_to(pid, COOP_EV_SHRINE_DOOR, door, sizeof *door)) sent++;
    *n_out = n ? sent : 0;
}
static void sdoor_send(const char *flag, const float me[3]) {
    if (!sdoor_on()) return;
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    int d = atoi(flag + 12);
    if (!story_world() || strcmp(area, "MainField")) {
        // (the flag turns on as the door scene ends, while our Link is not "in the world" for 3 s: kept, sent again later)
        if (d >= 0 && d < 140 && door_retry.until_ns < plat_now_ns()) {
            door_retry.d = d, door_retry.until_ns = plat_now_ns() + 20000000000ull;
            LOG("[coop] shrine: %s opened here; sent once we are back in the world (area %s)\n", flag, area);
        }
        return;
    }
    door_retry.until_ns = 0;
    if (d < 0 || d > COOP_SHRINE_MAX) return;
    CoopShrineDoor door = {(uint32_t)d, {me[0], me[1], me[2]}};
    door_sent_ns[d] = plat_now_ns();
    uint32_t n = 0;
    sdoor_tell(&door, here, me, &n);
    LOG("[coop] shrine: %s opened here, told %u nearby players\n", flag, n);
}
// The 140 Open_DungeonNNN flag objects, found once by name crc, each checked every 250 ms. A flag that turns on here (not one a
// partner's event set: applied[]) is told to the players near. (coop_share.inc's flag diff does not know these flags.)
static void sdoor_watch(uint64_t now, uint64_t pinfo) {
    if (!sdoor_on() || now < doorw.next_ns) return;
    doorw.next_ns = now + 250000000ull;
    if (door_retry.until_ns) {
        if (now > door_retry.until_ns) {
            LOG("[coop] shrine: Open_Dungeon%03d never sent: not back in the world within 20 s\n", door_retry.d);
            door_retry.until_ns = 0;
        } else if (story_world()) {
            char flag[24];
            snprintf(flag, sizeof flag, "Open_Dungeon%03d", door_retry.d);
            door_retry.until_ns = 0;
            sdoor_send(flag, (const float *)(uintptr_t)(pinfo + PINFO_POS));
        }
    }
    uint64_t mgr = LD64(G(A_GDT_MGR)), tp = in_window(mgr) ? LD64(mgr + 0xc00) : 0;
    if (!in_window(tp)) return;
    uint32_t count = LD32(tp + 0x08);
    uint64_t ptrs = LD64(tp + 0x10);
    if (!count || count > FLAG_MAX || !in_window(ptrs)) return;
    if (!doorw.mapped) {
        char n[24];
        memset(doorw.obj, 0, sizeof doorw.obj);
        doorw.seeded = false;
        for (int d = 0; d < 140; d++) snprintf(n, sizeof n, "Open_Dungeon%03d", d), doorw.crc[d] = crc_of(n);
        for (uint32_t i = 0; i < count; i++) {
            uint64_t f = LD64(ptrs + 8ull * i);
            if (!in_window(f)) continue;
            uint32_t crc = LD32(f + 0xc);
            for (int d = 0; d < 140; d++)
                if (doorw.crc[d] == crc) doorw.obj[d] = f;
        }
        doorw.mapped = true;
    }
    bool seed = !doorw.seeded;
    doorw.seeded = true;
    for (int d = 0; d < 140; d++) {
        uint64_t f = doorw.obj[d];
        if (!in_window(f)) continue;
        if (LD32(f + 0xc) != doorw.crc[d]) {  // (the flag store was made again: a save load) found again next time
            doorw.mapped = false;
            return;
        }
        uint8_t v = LD8(f + 0xb) & 1;
        if (!seed && v && !doorw.val[d]) {
            char flag[24];
            snprintf(flag, sizeof flag, "Open_Dungeon%03d", d);
            uint32_t crc = crc_of(flag);
            bool ours = true;
            for (int k = 0; k < 64; k++)
                if (applied[k].crc == crc && now - applied[k].at_ns < 30000000000ull) ours = false;
            if (ours && now - door_sent_ns[d] >= 30000000000ull)
                sdoor_send(flag, (const float *)(uintptr_t)(pinfo + PINFO_POS));
        }
        doorw.val[d] = v;
    }
}
// (GATE_ACT) the pedestal nearest the other player's spot is pressed with its own signal: the scene starts and sets the flag
static float sdoor_at[3];
static float sdoor_best;
static uint64_t sdoor_actor;
static int sdoor_want(const char *n) { return !strncmp(n, "DgnObj_EntranceTerminal", 23) ? 0 : -1; }
static void sdoor_seen(uint64_t a, const char *n) {
    (void)n;
    float p[3], d = enemy_dist(a, sdoor_at, p);
    if (d < sdoor_best) sdoor_best = d, sdoor_actor = a;
}
static bool sdoor_scene(Cpu *c, const CoopShrineDoor *door, const float me[3], uint64_t pa) {
    if (!sdoor_scene_on() || share_paused() || framepace_in_event()) return false;
    memcpy(sdoor_at, door->pos, 12);
    sdoor_best = 12.0f, sdoor_actor = 0;
    walk_actors(c, pa, sdoor_want, sdoor_seen);
    if (!sdoor_actor) {
        LOG("[coop] shrine: no pedestal near the other player's spot; only the door flag\n");
        return false;
    }
    story_signal(c, sdoor_actor);
    door_scene_from_partner_ns = plat_now_ns();
    if (door->dungeon <= COOP_SHRINE_MAX) door_check.dungeon = door->dungeon, door_check.at_ns = plat_now_ns() + 6000000000ull;
    LOG("[coop] shrine: pedestal %.1f m from the other player's spot signalled (we are %.1f m away)\n", sdoor_best,
        story_dist(me, door->pos));
    return true;
}
static void sdoor_check_frame(Cpu *c, uint64_t now) {  // (the scene did not set the flag: set it)
    if (!door_check.at_ns || now < door_check.at_ns || framepace_in_event() || share_paused()) return;
    char flag[24];
    snprintf(flag, sizeof flag, "Open_Dungeon%03u", door_check.dungeon);
    door_check.at_ns = 0;
    if (gdt_get_bool(flag) == 0 && gdt_set_bool(c, flag, true)) LOG("[coop] shrine: the door scene did not set %s; set it\n", flag);
}
static void sdoor_ev(Cpu *c, const uint8_t *data, int len) {
    uint64_t pi = story_pinfo();
    if (len != (int)sizeof(CoopShrineDoor) || !sdoor_on() || !pi || !story_world()) return;
    CoopShrineDoor door;
    memcpy(&door, data, sizeof door);
    if (!coop_shrine_door_ok(&door)) return;
    char area[96];
    share_area(area, sizeof area);
    const float *me = (const float *)(uintptr_t)(pi + PINFO_POS);
    if (strcmp(area, "MainField") || !sdoor_close(me, door.pos)) return;
    uint64_t pa = LD64(pi + PINFO_PLAYER);
    if (door.dungeon == COOP_SHRINE_DOOR_SCENE) {  // (the other player's pedestal scene just started: ours with it)
        if (sdoor_scene(c, &door, me, pa)) LOG("[coop] shrine: the other player's door scene started: ours too\n");
        return;
    }
    char flag[24];
    snprintf(flag, sizeof flag, "Open_Dungeon%03u", door.dungeon);
    if (gdt_get_bool(flag) != 0) return;
    applied[applied_next].crc = crc_of(flag), applied[applied_next].at_ns = plat_now_ns();
    applied_next = (applied_next + 1) % 64;
    if (sdoor_scene(c, &door, me, pa)) {
        LOG("[coop] shrine: %s opening here with the door scene, for a nearby player\n", flag);
        return;
    }
    if (gdt_set_bool(c, flag, true)) LOG("[coop] shrine: %s opened here for a nearby player\n", flag);
}

// ---- the shrine elevator ride together (GATE_ACT): on the deck within SHRINE_DECK_R (the blue disc and a little lag)
static bool ride_on_deck(const typeof(gates[0]) *g, const float pos[3]) {
    float dx = pos[0] - g->pos[0], dz = pos[2] - g->pos[2];
    return dx * dx + dz * dz <= SHRINE_DECK_R * SHRINE_DECK_R && fabsf(pos[1] - g->pos[1]) <= 1.0f;
}
static bool ride_peer_on_deck(const typeof(gates[0]) *g, uint32_t area) {  // (the current view)
    CoopState rs;
    double age;
    return coop_net_get_remote(&rs, &age) && age < 0.5 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == area &&
           ride_on_deck(g, rs.pos);
}
static void ride_frame(uint32_t area, const float me[3], uint64_t now) {
    bool riding = !strcmp(framepace_event_name(), "Demo008_1");
    if (riding && !ride_riding) {
        for (int i = 0; i < gate_n; i++) {
            typeof(gates[0]) *g = &gates[i];
            if (!ride_boarded.hash || g->hash != ride_boarded.hash || now < ride_follow_ns) continue;
            int sent = 0;
            uint32_t peers = coop_net_world_players(0.5);
            for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
                if (!(peers >> pid & 1)) continue;
                coop_net_view(pid);
                bool aboard = ride_peer_on_deck(g, area) || bring_on();  // (bring: wherever it is in the overworld)
                coop_net_view(-1);
                if (aboard && coop_net_send_event_to(pid, COOP_EV_SHRINE_RIDE, &ride_boarded, sizeof ride_boarded)) sent++;
            }
            LOG("[coop] shrine: native ride started at elevator %u, %d players aboard\n", g->hash, sent);
            break;
        }
    } else if (!riding) {
        ride_boarded.hash = 0;
        for (int i = 0; i < gate_n; i++) {
            typeof(gates[0]) *g = &gates[i];
            if (!g->tower && g->hash && ride_on_deck(g, me)) {
                ride_boarded.hash = g->hash;
                memcpy(ride_boarded.pos, me, sizeof ride_boarded.pos);
            }
        }
    }
    ride_riding = riding;
}
static void bring_start(const CoopShrineRide *r, uint64_t now);
static void ride_try(Cpu *c, const CoopShrineRide *r, bool late) {
    uint64_t now = plat_now_ns(), pi = story_pinfo();
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    if (!pi || strcmp(area, "MainField")) return;
    const float *me = (const float *)(uintptr_t)(pi + PINFO_POS);
    for (int i = 0; i < gate_n; i++) {
        typeof(gates[0]) *g = &gates[i];
        if (g->tower || g->hash != r->hash || !gate_alive(g) || !ride_on_deck(g, me) || !ride_on_deck(g, r->pos) ||
            (!late && !ride_peer_on_deck(g, here)))
            continue;
        // the local elevator is the event's actor so the map references resolve (RequestEventFromMapUnit)
        if (story_event_start(c, g->actor, "Demo008_1", "Demo008_1")) {
            ride_follow_ns = now + 2000000000ull;
            LOG("[coop] shrine: started the ride with another player on elevator %u\n", g->hash);
        }
        return;
    }
}
// (a request that comes while a message / scene holds our Link waits up to SHRINE_RIDE_WAIT_NS and starts once he is free)
static void ride_ev(Cpu *c, const uint8_t *data, int len) {
    uint64_t now = plat_now_ns();
    if (len != (int)sizeof(CoopShrineRide) || now < ride_follow_ns || !(ride_on() || bring_on()) || !story_world()) return;
    CoopShrineRide ride;
    memcpy(&ride, data, sizeof ride);
    if (!coop_shrine_ride_ok(&ride)) return;
    if (bring_on()) {
        if (!ride_bring.on && !ride_riding) bring_start(&ride, now);
        return;
    }
    if (share_paused() || framepace_in_event()) {
        ride_wait.on = true, ride_wait.until_ns = now + SHRINE_RIDE_WAIT_NS, ride_wait.r = ride;
        LOG("[coop] shrine: another player rides elevator %u; waiting for our message/scene to end\n", ride.hash);
        return;
    }
    ride_try(c, &ride, false);
}
// ---- brought along: put on the elevator the other player rides (held there until it is loaded here), then the same ride
#define BRING_WAIT_NS 60000000000ull
#define BRING_RIDE_NS 1500000000ull  // after the effect
static void bring_start(const CoopShrineRide *r, uint64_t now) {
    memset(&ride_bring, 0, sizeof ride_bring);
    ride_bring.on = true, ride_bring.until_ns = now + BRING_WAIT_NS, ride_bring.r = *r;
    LOG("[coop] shrine: another player enters a shrine (elevator %u at %.0f %.0f %.0f): we go along\n", r->hash, r->pos[0], r->pos[1], r->pos[2]);
}
static void bring_frame(Cpu *c, uint64_t now, uint64_t pinfo) {
    if (!ride_bring.on) return;
    char area[96];
    share_area(area, sizeof area);
    if (now > ride_bring.until_ns || strcmp(area, "MainField")) {
        ride_bring.on = false;
        LOG("[coop] shrine: not taken along (%s)\n", strcmp(area, "MainField") ? "not in the overworld" : "it took too long");
        return;
    }
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    const char *as = in_window(pa) ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    if (share_paused() || framepace_in_event() || !story_world() || revive_holding() || !as[0]) return;
    // (mounted: not while the horse or the cycle has our Link)
    if (strstr(as, "Horse") || !strncmp(as, "Motorcycle", 10) || !strncmp(as, "WakeBoard", 9) || strstr(as, "Zora")) return;
    const float *me = (const float *)(uintptr_t)(pinfo + PINFO_POS);
    const typeof(gates[0]) *g = NULL;
    for (int i = 0; i < gate_n && !g; i++)
        if (!gates[i].tower && gates[i].hash == ride_bring.r.hash && gate_alive(&gates[i])) g = &gates[i];
    bool there = g && ride_on_deck(g, me);
    uint64_t cell = player_pos_cell(pinfo);
    if (!there && cell && (!g || !ride_bring.moved_ns || now - ride_bring.moved_ns > 3000000000ull)) {
        // (until the elevator is loaded here he is kept at its place every frame: the ground may not be there yet)
        float to[3] = {ride_bring.r.pos[0], (g ? g->pos[1] : ride_bring.r.pos[1]) + 0.2f, ride_bring.r.pos[2]};
        memcpy((void *)(uintptr_t)cell, to, 12);
        if (!ride_bring.moved_ns || g) {
            if (!ride_bring.moves++) LOG("[coop] shrine: put on elevator %u\n", ride_bring.r.hash);
            ride_bring.moved_ns = now;
        }
        if (g) entry_mine();
        if (ride_bring.moves > 6) ride_bring.until_ns = now;
        return;
    }
    if (!there || now - ride_bring.moved_ns < BRING_RIDE_NS) {
        if (there && !ride_bring.moved_ns) ride_bring.moved_ns = now;  // (he stood on it already)
        return;
    }
    ride_bring.on = false;
    ride_try(c, &ride_bring.r, true);
}
static void ride_wait_frame(Cpu *c, uint64_t now) {
    if (!ride_wait.on) return;
    if (now > ride_wait.until_ns) {
        ride_wait.on = false;
        LOG("[coop] shrine: not riding with the other player (our message/scene lasted too long)\n");
        return;
    }
    if (share_paused() || framepace_in_event() || !story_world()) return;
    ride_wait.on = false;
    ride_try(c, &ride_wait.r, true);
}

// ---- leaving a shrine: when we leave one (any way: the exit elevator, the monk's warp, fast travel) while another player is
// still in it, they are told. The reference then put their Link on the exit elevator; here they only get a log line.
static void leave_watch(void) {  // (every frame, also while loading: the area name changes when the load starts)
    static uint32_t was;
    static char was_name[96];
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    if (here == was) return;
    bool beast = !strncmp(was_name, "MainFieldDungeon/Remains", 24);
    if (was && (!strncmp(was_name, "CDungeon", 8) || beast) && gate_on() && coop_net_on()) {
        uint32_t players = coop_net_players(5.0);
        bool inside = false;
        for (int pid = 0; pid < 32 && !inside; pid++) {
            if (!(players >> pid & 1)) continue;
            CoopState rs;
            double age = 99;
            coop_net_view(pid);
            inside = coop_net_get_remote(&rs, &age) && age < 5.0 && rs.area == was;
            coop_net_view(-1);
        }
        if (inside) {
            GateLeave l = {was, ""};
            snprintf(l.name, sizeof l.name, "%s", was_name);
            bool sent = coop_net_send_event(STORY_EV_LEAVE, &l, sizeof l);
            LOG("[coop] gate: we left %s, another player is still in it%s\n", was_name, sent ? ": told" : " (NOT sent)");
        }
    }
    was = here;
    snprintf(was_name, sizeof was_name, "%s", area);
}
static void leave_ev(const uint8_t *data, int len) {
    if (len != (int)sizeof(GateLeave) || !gate_on()) return;
    memcpy(&leave_pending.l, data, sizeof leave_pending.l);
    leave_pending.l.name[sizeof leave_pending.l.name - 1] = 0;
    leave_pending.on = true, leave_pending.until_ns = plat_now_ns() + 30000000000ull;
}
static void leave_frame(uint64_t now) {  // (only said: no Link is moved)
    if (!leave_pending.on) return;
    if (now > leave_pending.until_ns) { leave_pending.on = false; return; }
    if (framepace_in_event() || share_paused()) return;
    leave_pending.on = false;
    if (share_area(NULL, 0) == leave_pending.l.area)
        LOG("[coop] gate: another player left %s; we are still in it (leave it by the exit to come along)\n", leave_pending.l.name);
}

// ---- once a frame in the overworld and elsewhere: the gate part
static void gate_frame(Cpu *c, uint64_t now, uint64_t pinfo, const float me[3]) {
    static uint64_t scan_ns;
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    bool overworld = !strcmp(area, "MainField");
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (gate_act_on()) gate_pending_frame(c, now, pinfo), ride_wait_frame(c, now), sdoor_check_frame(c, now);
    if (bring_on()) bring_frame(c, now, pinfo);
    sdoor_watch(now, pinfo);
    if (!overworld || !coop_net_on()) return;
    if (now >= scan_ns) {
        scan_ns = now + 1000000000ull;
        gate_scan(c, pa, me);
    }
    for (int i = 0; i < gate_n; i++) {
        typeof(gates[0]) *g = &gates[i];
        if (!gate_alive(g)) { gates[i--] = gates[--gate_n]; continue; }
        if (!g->tower) continue;
        // never freeze it mid-ride: our own ride's event is running
        if (gate_lock_on()) {
            bool open = gate_open(g->pos, here);
            if (!open && !g->frozen && !framepace_in_event()) {
                gate_freeze(g, true);
                LOG("[coop] gate: tower pedestal at %.0f %.0f %.0f closed (another player is not near it)\n", g->pos[0],
                    g->pos[1], g->pos[2]);
            } else if (open && g->frozen) {
                gate_freeze(g, false);
                LOG("[coop] gate: tower pedestal at %.0f %.0f %.0f open\n", g->pos[0], g->pos[1], g->pos[2]);
            }
        }
        if (!g->activated && (LD32(g->actor + GATE_SIGNAL) & 1)) {
            g->activated = true;
            GateRide r;
            memset(&r, 0, sizeof r);
            memcpy(r.pos, g->pos, 12);
            memcpy(r.event, "Demo004_0", sizeof "Demo004_0");
            bool sent = coop_net_players(5.0) && coop_net_send_event(STORY_EV_RIDE, &r, sizeof r);
            LOG("[coop] gate: our tower pedestal at %.1f %.1f %.1f activated%s\n", g->pos[0], g->pos[1], g->pos[2],
                sent ? ", the other players are told" : "");
        }
    }
    if (ride_on() || bring_on()) ride_frame(here, me, now);
}

// The reliable events of this file (share_frame's loop; game thread; the world is up). origin: who sent it (unused: every
// check is by area and distance)
static void story_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    (void)origin;
    if (data == NULL || len < 0 || len > COOP_EVENT_DATA) return;
    switch (type) {
    case STORY_EV_STORY: story_ev(data, len); break;
    case STORY_EV_ACK:
        if (len == (int)sizeof(StoryAck)) LOG("[coop] story: an answer for a cutscene (not used here)\n");
        break;
    case STORY_EV_RIDE: gate_follow_ev(c, data, len); break;
    case STORY_EV_LEAVE: leave_ev(data, len); break;
    case COOP_EV_SHRINE_RIDE: ride_ev(c, data, len); break;
    case COOP_EV_SHRINE_DOOR: sdoor_ev(c, data, len); break;
    default: break;
    }
}

// The figure of player f is put out of sight (its place lowered STORY_PARK_M by the caller) while our Link plays a shared
// cutscene and that player's Link plays a scene AS too (its body AS is a scene AS: sent as 0, Demo* or Talk*): else a second
// Link stood in the scene doing something else. A free player stays visible.
static bool story_calm_hide(int f, const float pos[3]) {
    static bool was[FIGURES];
    if (f < 0 || f >= FIGURES) return false;
    bool hide = false;
    uint64_t pi = story_pinfo();
    if (story_calm.scene && pi) {
        uint16_t idx = fig[f].as[0];
        const char *n = idx < (uint16_t)as_count ? as_names[idx] : NULL;
        bool in_ev = !idx || !n || story_starts(n, "Demo") || story_starts(n, "Talk");
        hide = in_ev && story_dist(pos, (const float *)(uintptr_t)(pi + PINFO_POS)) < STORY_CALM_R;
    }
    if (hide != was[f]) LOG("[coop] story: figure of player %d %s\n", fig[f].pid, hide ? "hidden: it plays the cutscene too" : "shown");
    was[f] = hide;
    return hide;
}

static void story_reset_world(void) {
    gate_forget();
    memset(&story_in, 0, sizeof story_in), memset(&story_calm, 0, sizeof story_calm);
    memset(&leave_pending, 0, sizeof leave_pending), memset(&door_check, 0, sizeof door_check);
    door_retry.until_ns = 0, story_monk_sent_ns = 0;
    doorw.mapped = doorw.seeded = false;  // (the flags are read again, and seeded: the save's open doors are not news)
}

// Every frame (game thread, world up), after share_frame
static void story_frame_all(Cpu *c, uint64_t pinfo, const float me[3]) {
    static uint32_t loads_seen, area_was;
    uint64_t now = plat_now_ns();
    uint32_t here = local_area();
    bool reset = load_count != loads_seen || here != area_was || load_on || !share_in_world();
    loads_seen = load_count, area_was = here;
    leave_watch();
    if (reset) {  // (a load or an area change: the actors are gone, nothing is touched until the world is settled again)
        story_reset_world();
        if (load_on || !share_in_world()) return;
    }
    share_c = c;
    story_frame(c, pinfo);
    if (gate_on()) gate_frame(c, now, pinfo, me);
    leave_frame(now);
}

// (rt_coop_frame: no world: loading, or the title screen)
static void story_not_in_world(void) {
    leave_watch();
    story_reset_world();
}
// (coop_reset: the game rebooted: guest memory is gone, only host state)
static void story_reset(void) {
    story_reset_world();
    memset(story_done, 0, sizeof story_done), memset(&story_mine, 0, sizeof story_mine);
    memset(&ride_boarded, 0, sizeof ride_boarded), memset(door_sent_ns, 0, sizeof door_sent_ns);
    door_scene_from_partner_ns = 0;
    story_mem = 0;
}
