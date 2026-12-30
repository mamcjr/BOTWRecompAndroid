// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, runtime/coop_net.c), MIT License,
// Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors. Kept as upstream wrote it (same wire format as
// the PC mod); BOTWRecompAndroid's changes are marked "(BOTWRecompAndroid)".
// Co-op networking (experimental): one UDP link between two game instances, each sending its player's state and
// receiving the other's. Off unless SAVAGEWIND_COOP_PORT or SAVAGEWIND_COOP_PEER is set.
//
//   SAVAGEWIND_COOP_PORT=<port>      UDP port to listen on (default 47000 when only the peer is given: any port)
//   SAVAGEWIND_COOP_PEER=<ip>:<port> where the other instance listens. Without it this side waits and answers whoever
//                                    sends to it first (the host: only the guest needs the host's address, e.g. its
//                                    Tailscale IP).
//   SAVAGEWIND_COOP_SIM=<delay ms>[,<jitter ms>[,<loss %>]]   (tests only) a bad network on the receiving side:
//                                    each packet is lost with that chance, else held for delay +- jitter ms (so
//                                    some arrive out of order), e.g. 150,50,10. Set it on both sides for both ways.
//   (BOTWRecompAndroid, 2026-11-30: coop_wire.inc, coop_stun.inc, see coop_net.h) SAVAGEWIND_COOP_PLAIN=1 the old unpacked
//                                    datagrams; _V4ONLY=1 an AF_INET socket; _STUN / _STUN2=host:port the STUN servers;
//                                    tests only: _WIRE_FRAG=<bytes> smaller frames, _DROP_PACKED=1 behave like an old peer.
//
// A thread sends the local snapshot (written by the game thread, coop_net_set_local) 20 times a second and keeps the
// newest valid packet from the peer (coop_net_get_remote). Packets carry a sequence number; older ones are dropped.
// Nothing here touches guest memory.
#ifdef _WIN32
#include <stdatomic.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET CoopSocket;
#define COOP_BAD_SOCKET INVALID_SOCKET
#define coop_close closesocket
#else
#include <arpa/inet.h>
#include <poll.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int CoopSocket;
#define COOP_BAD_SOCKET (-1)
#define coop_close close
#endif
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "coop_net.h"
#include "coop_upnp.h"
#include "rt.h"

#define COOP_MAGIC 0x4f435753u  // "SWCO"
#define COOP_VERSION_OWN 104 // 104: the host's enemy life percent per extra player in the name packet's pad2 (ENEMYHP); 103: COOP_EV_LIGHTNING from every player, gear pad[1] (the sparks before lightning); 102: reliable event COOP_EV_THROW_FLY 39 (thrown weapons and sword beams in flight), arrow STOP reasons, gear pad[0] (weapon glow); 101: held items' scale (in the name's last 4 bytes); 4: session identity and reciprocal acknowledgement; 5: enemy positions; 6: enemy AS; 7: body pos+rot;
                        // 8: sword attack anims; 9: enemy ownership flags; 10: hour of day;
                        // 11: weapon name in the state packet; 12: run-time enemies (names), reliable events;
                        // 13: world events carry their area; 14: shared physics objects (branch coop) / the avatar's
                        // gear, armor and more anim states (branch coop-avatar); 15: both merged;
                        // 16: floor switch events (EV_SWITCH 5: pressed/released in the sender's game); 17: hit switch events
                        // (EV_SWITCH_HIT 6); 18: shared cutscenes (EV_STORY 7);
                        // 19: animation overhaul (action-instance counter anim_seq, expanded combat combos/parry/dodge/death anims);
                        // 20: weapon throw aim/throw and object carry/throw anims, micro tap-walk sliding fix;
                        // 21: visible carried props (remote bombs, barrels, pots, rocks carried overhead in COOP_GEAR_CARRIED);
                        // 22: multi-layer skeletal slot blending (anim_upper in slot 1 concurrently with locomotion);
                        // 23: movement anim states (shield surf, ladder, slide, tumble, wall jump, push, tired, brake);
                        // 24: item and Sheikah Slate anim states, rune/item upper-body states;
                        // 25: face AS index (face) in the state packet's tail padding;
                        // 26: more anim states (talk, doors, mount, sand seal, warp, frozen, knocked down, swim/climb extras);
                        // 27: idle anim states (random fidgets, hot/cold, lock-on stance, hurt);
                        // 28: more anim states (jump / horseback attacks, horse extras, put down, climb extras, selfie, turns);
                        // 29: tree mode: AS input table + AS per slot/layer in a fifth datagram kind ("SWCA", CoopAsTree)
                        // 30: carried shared objects (COOP_OBJ_CARRIED flag) + EV_OBJ 8 (release pose/velocity, broken)
                        // 31: friendly fire / area effects: EV 9 COOP_EV_AREAFX (a remote bomb's blast)
                        // 32: dropped / thrown items shared (EV 10 COOP_EV_DROP, EV 11 COOP_EV_DROP_GONE), thrown
                        //     weapon hits (COOP_EV_AREAFX kind 3)
                        // 33: the sender's lying / rolling remote bombs in the state packet (CoopBomb bombs[2], 712 B)
                        // 34: CoopBomb + vel[3] (the receiver extrapolates; 64 B each, state packet 736 B); CoopDrop +
                        //     flags/pad (80 B): a drop sent before it came to rest (menu drop, in the air) and its update
                        // 35: arrow hits on the other player (COOP_EV_AREAFX kind 1, flags = arrow type); same sizes
                        // 36: Divine Beast moving parts (EV 12 COOP_EV_BEAST_ROT: a rotate tag's angle, 12 B)
                        // 37: waiting for the partner before a shared cutscene (EV 13 EV_STORY_ACK, 100 B)
                        // 38: (castle branch)
                        // 39: the player's effect-set (ELink) properties in the tree packet (CoopAsTree 256 B, SWCA 288 B);
                        //     (coop-polish, same number: unmerged) the rider's horse in the state packet (CoopHorse
                        //     296 B, state packet 1032 B)
                        // 40: (reserved for a parallel branch)
                        // 41: motion-control shrine platforms (EV 15 COOP_EV_GYRO: a DungeonRotateTagGyro's rotation, 48 B)
                        // 42: (skipped: numbered while three branches were built in parallel)
                        // 43: runes: COOP_OBJ_STASIS (a shared object frozen by the sender's Stasis) and Cryonis ice
                        //     blocks (EV 17 COOP_EV_ICE: create with matrix / gone, 60 B)
                        // 44: horse flags COOP_HORSE_HAND_L / HAND_R (which hands hold the reins; same layout)
                        // 45: CoopHorse pad -> coat (coat frame + 1) / socks (socks frame + 1, colour AS kind << 5);
                        //     state packet pad_tail -> aim_pitch / aim_yaw / aim_flags (upper-body aim)
                        // 47: CoopAsTree pad -> charge (spin-attack charge level 0..2, for the ChargeLvUp sparks; same size)
                        // 46: CoopAsTree pad -> horse_aim (the horseback bow body-twist clip's frame * 64 + 1; same size)
                        // 48: ragdoll pose: a sixth datagram kind ("SWCR", CoopPose 200 B, packet 232 B) while the
                        //     sender's Link is knocked down (Havok ragdoll)
                        // 49: gear slot COOP_GEAR_SLATE (the Sheikah Slate) + held[5] (items held in the hands from the
                        //     inventory, relative to the CarryBox): state packet 1032 -> 1344 B
                        // 50: COOP_EV_AREAFX kind 4 = an enemy's arrow (run in the sender's game) hit the other
                        //     player's avatar (flags = arrow type); state flag COOP_FLAG_HURT; same sizes
                        // 51: COOP_EV_AREAFX kind 5 = an enemy's shot (rock / fireball / ice / shock ball) hit the
                        //     other player's avatar (flags = COOP_SHOT_* class | COOP_SHOT_KNOCK); same sizes
                        // 52: enemy shots flying in the sender's game, shown by the other game (CoopShotView shots[3]
                        //     in the state packet: 1344 -> 1424 B)
                        // 53: the join code: every datagram ends with an 8-byte SipHash tag keyed by SAVAGEWIND_COOP_CODE
                        //     (all sizes + 8 on the wire; a wrong tag is dropped before parsing)
                        // 54: trees cut down (event 18 COOP_EV_TREE, 24 B: HashId, area, fall direction, instant)
                        // 55: enemy entry flags COOP_ENEMY_LOOK / _LOOK_PARTNER / _LOOK_BATTLE (whom its head looks at)
                        // 56: enemy entry flag COOP_ENEMY_MTXPOS (animal without a body: matrix position); event 19
                        //     COOP_EV_CRITTER (a placed bird / fish / insect caught or killed)
                        // 57: (coop-multi) more than two players: state packet + origin / your_id / role / players
                        //     (+4 pad: 1424 -> 1432 B); SWCA and SWCR reserved8 -> origin; the host relays guests'
                        //     state / tree / pose
                        // 58: (coop-n2) the world shared with every player: role bit COOP_ROLE_WORLD; the host keeps
                        //     enemies and events per guest and sends each guest a merged enemy packet (the others'
                        //     damage summed, the runner's position relayed); CoopEvent.type's high byte = the origin
                        //     player of a relayed event; run-time ids (enemies, drops, ice) carry the guest's id
                        // 59: (coop-n3) physics objects shared with every world player: CoopObject.pad -> pid (the
                        //     owner); the host sends each guest a merged object view (up to two SWCB datagrams) and
                        //     relays EV_OBJ (release / broken) to every world guest with its origin
                        // 60: (coop-n4) events aimed at one player (a hit on that player's avatar): a guest's event
                        //     whose CoopEvent.type high byte names another player is passed by the host to that player
                        //     only (with the sender as origin), never applied by the host; same datagram sizes
                        // 61: (coop-n6) enemy entry flags COOP_ENEMY_LOOK_PID + player id (bits 12..15): the player an
                        //     enemy looks at, by id, the same for every receiver (the host relays it unchanged); and
                        //     the host's per-guest enemy packet lists what that guest has loaded first; same sizes
                        // 62: (coop-menu) player names + ping: a seventh datagram kind "SWCN" (CoopNamePacket, 272 B)
                        //     twice a second; the co-op menu starts the network on demand (no wire change)
                        // 63: guest state carries a short-lived return-address proof; SWCV sends the challenge
                        // 64: the state carries the sender's Magnesis beam contact point
                        // 65: (coop-looks) the name entry's flags byte is that player's tunic colour (COOP_TINT_*,
                        //     < COOP_TINT_COUNT); same sizes
                        // 66: (coop-stasis) the state carries the sender's Stasis lock and strike arrow (1456 -> 1464)
                        // 67: (coop-sounds; 66 is stasis) reliable event COOP_EV_TRUNK (felled tree trunks lie the same way in both games)
                        // 68: reliable event COOP_EV_TREE_HIT (remaining life of a standing tree)
                        // 69: host weather, climate and blood moon counter (also the enemy damage generation)
                        // 72: (coop-avlook) gear bone COOP_BONE_ARM_R (a held two-handed sword / hammer rides the
                        //     forearm: the player's right wrist is not where its animation puts it); same sizes
                        // 73: host bloody-day state replaces the climate byte (state packet still 1464 bytes)
                        // 74: (coop-grass2) reliable event COOP_EV_ARROW_FLY (partner's arrows visible in flight); same sizes
                        // 75: (coop-objects2) reliable event COOP_EV_CHEST_SHUT 23 (a chest closed again with its item
                        //     refused); a chest's items are shared as soon as they reach the pouch; same sizes
                        // 76: ecosystem catchables, guest catch IDs and host roster in reliable events
                        // 80: (coop-fauna) host fauna snapshot datagram "SWCF" (birds, fish, insects near the guest)
                        //     and reliable event COOP_EV_FAUNA_GONE 26 (one caught / killed)
                        // 81: (coop-eat) the tree carries what the sender eats / drinks from the menu (eat, eat_seq; was fx_pad)
                        // 82: (coop-fire) reliable event COOP_EV_FIRE 27 (a campfire / cooking pot / torch stand
                        //     lit or put out) and state flag COOP_FLAG_BURNING (the weapon in hand burns); same sizes
                        // 83: (coop-grassfire) reliable event COOP_EV_GRASSFIRE 28 (grass set on fire there); same sizes
                        // 84: enemy snapshots carry elemental status flags; same sizes
                        // 85: enemy Stasis remaining time in the Stasis snapshot's spare byte
                        // 86: (coop-water) reliable event COOP_EV_WATERPUZ 29 (shrine water wheels / capstans,
                        //     dynamic water / lava levels, and timed switches: SwitchTimer / SwitchTimeLimited /
                        //     SwitchTimeLag); same datagram sizes
                        // 89: (coop-champ) CoopAsTree eat_pad -> champ (Champion abilities: Daruk's shield shown,
                        //     Urbosa / Mipha / Revali / shield-break use counters); same datagram sizes
                        // 90: (coop-beams) reliable event COOP_EV_BEAM 33 (a Guardian's targeting laser and beam
                        //     shot, drawn / flown in the other games); same datagram sizes
                        // 92: (coop-horse2) CoopHorse may carry a sand seal / Sidon / Master Cycle / wild deer or
                        //     bear (kind from the body name, AS index into that kind's table); same layout and sizes
                        // 93: (coop-storm, was 88) host-only COOP_EV_LIGHTNING 30 (native strike position and impact time)
                        // 94: COOP_OBJ_RAIL 8: the host's shrine rail lifts (their phase) in the object list; same sizes
                        // 95: state flags for Link's friendly elemental arrow reactions; same datagram sizes
                        // 96: (coop-mapmark, was 95) reliable event COOP_EV_MAPMARK 34 (a map stamp / pin placed or
                        //     removed, shared by the placer's "Shared map markers" setting); same datagram sizes
                        // 97: (coop-dishgive, was 95) COOP_EV_DISH 35 / DISH_RESULT 36 (cooked dish transfers, receipts); same datagram sizes
                        //     and (DISHINV): player names are UTF-8 (name packet check); a dish offer /
                        //     result names giver and receiver ids (old pad bytes) and goes to one player only
                        //     (guest -> guest through the host); same datagram and event sizes
                        // 98: COOP_FLAG_BLUE_FIRE qualifies COOP_FLAG_BURNING; same datagram and event sizes
                        // 99: addressed shrine door progress and native elevator rides for partners already aboard
                        // 100: (public 0.1.0, security review 3) the room-code key is stretched (2^20 SipHash rounds): a
                        //      captured datagram no longer lets someone guess the 8-letter code offline in hours;
                        //      same datagram sizes (a 99 peer just looks like a wrong code)
// (BOTWRecompAndroid, 2026-12-04; 2026-12-11; 2026-12-13; 2026-12-23) PC compatibility mode: this build talks to a PC running
// Savage Wind Co-op 0.6 or 0.7, whose protocols 125 (0.6.0 .. 0.6.2), 126 (0.6.3 .. 0.6.6.1), 127 (0.6.7, 0.6.8), 128 (0.6.9 ..
// 0.7.0) and 129 (0.7.1 ..) are not ours (101..104 mean other things there). The version on the wire is then the PC's and the datagrams are translated at the
// edges (pc_out / pc_in / pc_event_*, below): everything above them stays in our own format. The PC checks the version byte
// for equality; 126 only adds what we ignore (reliable event 55, enemy flag bits 21..31), and 127 / 128 change no struct, only
// what two item names in a shared chest's EV_ITEM mean (127 FOUNDRUPEES: "CurrentRupee" is wallet rupees; 128 SMALLKEY:
// "SmallKey" is the map's small-key count; an older PC would put either in the pouch, so pc_event_out keeps them from it);
// 129 only adds reliable event 56 (BEASTWP: Dark Beast Ganon's weak points), which we ignore.
// So we answer each PC in the version it sent (pc_ver); before a PC was heard, 129 .. 125 take turns. 0.3.5 (protocol 111) is no longer spoken: a 0.6 PC does not connect to it either
// (its wire structs are the same sizes; what 112..126 added is listed at "the differences" below).
#define COOP_VERSION_PC 129      // (0.7.1 ..: BEASTWP)
#define COOP_VERSION_PC_SMALLKEY 128  // (0.6.9 .. 0.7.0)
#define COOP_VERSION_PC_RUPEES 127  // (0.6.7, 0.6.8: FOUNDRUPEES)
#define COOP_VERSION_PC_EWLOOSE 126  // (0.6.3 .. 0.6.6.1)
#define COOP_VERSION_PC_OLD 125      // (0.6.0 .. 0.6.2)
#define PC_VERSION(v) ((v) >= COOP_VERSION_PC_OLD && (v) <= COOP_VERSION_PC)
static uint8_t pc_ver[COOP_MAX_PLAYERS];  // the version each PC link speaks (0: not heard yet)
static uint8_t pc_ver_last;               // the last one heard from any PC (an address not admitted yet)
static uint8_t pc_only;  // SAVAGEWIND_COOP_PC_ONLY=125..129 with the quirks (tools/coop_bot -P): a PC of that version only
static bool pc_mode;    // Joining a PC, or emulating the PC in the test bot.
static bool pc_wanted;  // coop_net_set_pc_mode
static bool pc_quirks;  // SAVAGEWIND_COOP_PC_QUIRKS=1 (tools/coop_bot -P, tests): send what a PC sends that we never would
static bool accept_pc;  // a coded Android host can admit both dialects
#define SEND_INTERVAL_MS 50

typedef struct {
    uint32_t magic;
    uint8_t version, flags;
    uint16_t anim;
    uint32_t seq;
    float pos[3], yaw, speed;
    uint32_t area;
    uint8_t anim_seq;          // (19) action-instance counter (increments on every action/attack start)
    uint8_t anim_upper_seq;    // (22) upper-body action counter
    uint16_t anim_upper;       // (22) upper-body action state (COOP_ANIM_UPPER_*)
    uint64_t session, echo;
    char weapon[32];  // (11) NUL-terminated actor name of the held weapon, letters/digits/_ only, or ""
    CoopGear gear[COOP_GEAR_COUNT];    // (14) same name rules; bone < COOP_BONE_COUNT; rel finite, |x| < 100
    char armor[COOP_ARMOR_SLOTS][32];  // (14) same name rules
    uint8_t face;                      // (25) face AS index, < COOP_FACE_COUNT
    int8_t aim_pitch, aim_yaw;         // (45) upper-body aim (CoopState): pitch -90..90, yaw from the body
    uint8_t aim_flags;                 // (45) COOP_AIM_*
    CoopBomb bombs[COOP_BOMBS];        // (33) coop_bomb_ok each
    CoopHorse horse;                   // (39, coop-polish) coop_horse_ok
    CoopHeldItem held[COOP_HELD_ITEMS];  // (49) held_ok each
    CoopShotView shots[COOP_SHOT_VIEWS];  // (52) coop_shot_view_ok each
    // (56, in what was the tail padding) origin: the id of the player this state describes (a guest's state relayed
    // by the host carries the guest's id); your_id / role / players: from the host only (origin 0): the receiver's
    // id, COOP_ROLE_PARTNER when the receiver is the host's world partner, bit mask of the ids connected now.
    uint8_t origin, your_id, role, players;
    uint8_t weather;  // (69) 0 unknown, otherwise game index + 1
    uint8_t moon_day;  // (73) COOP_MOON_DAY_*
    uint16_t bloodmoon;  // (69) host's running count of blood moon cutscenes
    uint64_t challenge;  // (63) guest's proof for its current endpoint, never relayed
    float magbeam_tip[3];  // (64) world-space contact on the object when COOP_FLAG_MAGBEAM is set
    CoopStasisFx stasisfx;  // (66) replaces pad64 and keeps the tagged packet within 1472 bytes
} CoopPacket;  // little-endian, same ABI on supported 64-bit hosts
#define COOP_ROLE_PARTNER 1u
#define COOP_ROLE_WORLD 2u  // (58) the host shares the world with every guest (SAVAGEWIND_COOP_MULTIWORLD, default on)
_Static_assert(sizeof(CoopGear) == 84, "co-op gear layout");
_Static_assert(sizeof(CoopBomb) == 64, "co-op bomb layout");
_Static_assert(sizeof(CoopHorse) == 296, "co-op horse layout");
_Static_assert(sizeof(CoopHeldItem) == 44, "co-op held item layout");
_Static_assert(sizeof(CoopShotView) == 28, "co-op shot view layout");
_Static_assert(sizeof(CoopStasisFx) == 12 && sizeof(CoopPacket) == 1464, "co-op state wire layout (66)");

static bool name_ok_n(const char *w, int cap) {
    for (int i = 0; i < cap; i++) {
        char ch = w[i];
        if (!ch) return true;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false;
}
static bool mtx_ok(const float m[12], float pos_max) {
    for (int i = 0; i < 12; i++) {
        float lim = (i & 3) == 3 ? pos_max : 1.5f;
        if (!isfinite(m[i]) || fabsf(m[i]) > lim) return false;
    }
    return true;
}
bool coop_horse_ok(const CoopHorse *h) {
    if (!h->flags) {  // (no horse: everything zero)
        static const CoopHorse zero;
        return !memcmp(h, &zero, sizeof zero);
    }
    if ((h->flags & ~COOP_HORSE_FLAGS) || !(h->flags & COOP_HORSE_SHOWN) || h->n_in > COOP_HORSE_INPUTS) return false;
    if ((h->socks >> 5) >= COOP_HORSE_COAT_KINDS) return false;
    if (!h->body[0] || !name_ok_n(h->body, sizeof h->body) || !name_ok_n(h->mane, sizeof h->mane) ||
        !name_ok_n(h->saddle, sizeof h->saddle) || !name_ok_n(h->reins, sizeof h->reins))
        return false;
    if (!mtx_ok(h->mtx, 100000) || !mtx_ok(h->rel, 10)) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(h->vel[i]) || fabsf(h->vel[i]) > 20) return false;
    for (int i = 0; i < COOP_HORSE_SLOTS; i++)
        if (h->as[i] >= COOP_HORSE_AS_COUNT) return false;
    for (int i = 0; i < COOP_HORSE_INPUTS; i++) {
        int k = h->in_kind[i];
        if (i >= h->n_in) {
            if (k || h->in_val[i]) return false;
            continue;
        }
        if (k >= 66 || k == 21 || (k >= 44 && k <= 62) || k == 64) return false;  // (float / int kinds only)
        if (k < 30) {
            float f;
            memcpy(&f, &h->in_val[i], 4);
            if (!isfinite(f) || fabsf(f) > 100000) return false;
        }
    }
    return true;
}

bool coop_shot_view_ok(const CoopShotView *v) {
    if (v->kind >= COOP_SHOTV_KINDS || v->pad[0] || v->pad[1] || v->pad[2]) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(v->pos[i]) || fabsf(v->pos[i]) > 100000 || !isfinite(v->vel[i]) || fabsf(v->vel[i]) > 200)
            return false;
    return true;
}

bool coop_bomb_ok(const CoopBomb *b) {
    if (b->kind >= COOP_BOMB_KINDS || b->pad[0] || b->pad[1] || b->pad[2]) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(b->pos[i]) || fabsf(b->pos[i]) > 100000 || !isfinite(b->vel[i]) || fabsf(b->vel[i]) > 100)
            return false;
    for (int i = 0; i < 9; i++)
        if (!isfinite(b->rot[i]) || fabsf(b->rot[i]) > 1.5f) return false;
    return true;
}

// (The receiver builds a file name from it: only an actor-name alphabet, terminated within the field.)
static bool weapon_name_ok(const char *w) {
    for (int i = 0; i < 32; i++) {
        char ch = w[i];
        if (!ch) return true;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false;
}

static bool gear_ok(const CoopGear *g) {
    if (!weapon_name_ok(g->name) || g->bone >= COOP_BONE_COUNT) return false;
    for (int i = 0; i < 12; i++)
        if (!isfinite(g->rel[i]) || fabsf(g->rel[i]) > 100) return false;
    return true;
}
static bool held_ok(const CoopHeldItem *h) {
    if (!memchr(h->name, 0, sizeof h->name) || !weapon_name_ok(h->name) || !(h->scale >= 0 && h->scale <= 4)) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(h->pos[i]) || fabsf(h->pos[i]) > 5) return false;
    return true;
}

// The shared enemies' damage totals and positions: a second datagram kind, same session rules as the state packet.
#define COOP_ENEMY_MAGIC 0x45435753u  // "SWCE"
typedef struct {
    uint32_t magic;
    uint8_t version, count;
    uint16_t generation;
    uint32_t seq;
    float hour;  // (protocol 10) the sender's hour of day 0..24, negative: unknown (was reserved)
    uint64_t session, echo;
    CoopEnemyDamage e[COOP_ENEMY_MAX];
    CoopSpawnName names[COOP_SPAWN_NAMES];  // (12) actor names of run-time enemies (id 0: unused)
} CoopEnemyPacket;
_Static_assert(sizeof(CoopEnemyPacket) == 32 + 72 * COOP_ENEMY_MAX + 48 * COOP_SPAWN_NAMES, "co-op enemy wire layout");
#define REMOTE_ENEMIES 256  // (full: the longest-unheard entry is replaced)

// Reliable events: a third datagram kind. Each packet carries the oldest unacknowledged events (resent every
// packet until acknowledged) and the id of the last event received in order from the peer.
#define COOP_EVENT_MAGIC 0x56435753u  // "SWCV"
#define EVENTS_PER_PACKET 8
typedef struct { uint32_t id; uint16_t type, len; uint8_t data[COOP_EVENT_DATA]; } CoopEvent;
typedef struct {
    uint32_t magic;
    uint8_t version, count;
    uint16_t reserved;
    uint32_t ack;  // the last event id received in order from the peer (0: none)
    uint32_t pad;
    uint64_t session, echo;
    CoopEvent e[EVENTS_PER_PACKET];
} CoopEventPacket;
_Static_assert(sizeof(CoopEvent) == 124 && sizeof(CoopEventPacket) == 32 + 124 * EVENTS_PER_PACKET, "co-op event wire layout");
// Shared physics objects (protocol 14): a fourth datagram kind, same session rules.
#define COOP_OBJ_MAGIC 0x42435753u  // "SWCB"
typedef struct {
    uint32_t magic;
    uint8_t version, count;
    uint16_t reserved;
    uint32_t seq;
    uint32_t pad;
    uint64_t session, echo;
    CoopObject o[COOP_OBJ_MAX];
} CoopObjPacket;
_Static_assert(sizeof(CoopObject) == 48 && sizeof(CoopObjPacket) == 32 + 48 * COOP_OBJ_MAX, "co-op object wire layout");
#define REMOTE_OBJECTS 256
// (protocol 29) Tree mode: a fifth datagram kind, same session rules; newest seq wins.
#define COOP_ASTREE_MAGIC 0x41435753u  // "SWCA"
typedef struct {
    uint32_t magic;
    uint8_t version, origin;  // (56) origin: the player id it describes (was reserved8)
    uint16_t reserved;
    uint32_t seq;
    uint32_t pad;
    uint64_t session, echo;
    CoopAsTree t;
} CoopAsTreePacket;
_Static_assert(sizeof(CoopAsTree) == 256 && sizeof(CoopAsTreePacket) == 32 + 256, "co-op AS tree wire layout");
_Static_assert(sizeof(CoopAsTreePacket) != sizeof(CoopObjPacket) && sizeof(CoopAsTreePacket) != sizeof(CoopEventPacket) &&
               sizeof(CoopAsTreePacket) != sizeof(CoopEnemyPacket) && sizeof(CoopAsTreePacket) != sizeof(CoopPacket), "distinct sizes");
_Static_assert(sizeof(CoopPacket) != sizeof(CoopObjPacket) && sizeof(CoopPacket) != sizeof(CoopEventPacket) &&
               sizeof(CoopPacket) != sizeof(CoopEnemyPacket), "distinct sizes (protocol 33 state packet)");
// (protocol 48) Ragdoll pose: a sixth datagram kind, same session rules; newest seq wins.
#define COOP_POSE_MAGIC 0x52435753u  // "SWCR"
typedef struct {
    uint32_t magic;
    uint8_t version, origin;  // (56) origin: the player id it describes (was reserved8)
    uint16_t reserved;
    uint32_t seq;
    uint32_t pad;
    uint64_t session, echo;
    CoopPose pose;
} CoopPosePacket;
_Static_assert(sizeof(CoopPose) == 200 && sizeof(CoopPosePacket) == 32 + 200, "co-op ragdoll pose wire layout");
_Static_assert(sizeof(CoopPosePacket) != sizeof(CoopObjPacket) && sizeof(CoopPosePacket) != sizeof(CoopEventPacket) &&
               sizeof(CoopPosePacket) != sizeof(CoopEnemyPacket) && sizeof(CoopPosePacket) != sizeof(CoopPacket) &&
               sizeof(CoopPosePacket) != sizeof(CoopAsTreePacket), "distinct sizes (protocol 48 pose packet)");
// (protocol 62) Player names and ping: a seventh datagram kind, same session rules (coop_net.h CoopLobbyEntry).
#define COOP_NAME_MAGIC 0x4e435753u  // "SWCN"
typedef struct {
    uint8_t pid;        // the player this entry names (< COOP_MAX_PLAYERS; a guest's own entry: its id, or 0xff unknown)
    uint8_t tint;       // (65) that player's tunic colour, COOP_TINT_* (< COOP_TINT_COUNT)
    uint16_t ping_ms;   // from the host: that player's round trip to it (0xffff unknown)
    char name[COOP_NAME_LEN];  // NUL-terminated UTF-8 (coop_name_ok)
} CoopNameEntry;
typedef struct {
    uint32_t magic;
    uint8_t version, count, pad[2];  // count <= COOP_MAX_PLAYERS entries
    uint64_t session, echo;
    uint64_t t_ns;          // the sender's clock as it sent this
    uint64_t echo_t_ns;     // the receiver's t_ns heard last (0: none)
    uint32_t echo_hold_us;  // how long the sender held that one before this send
    uint32_t pad2;
    CoopNameEntry e[COOP_MAX_PLAYERS];
} CoopNamePacket;
_Static_assert(sizeof(CoopNameEntry) == 28 && sizeof(CoopNamePacket) == 48 + 28 * COOP_MAX_PLAYERS, "co-op name wire layout");
_Static_assert(sizeof(CoopNamePacket) != sizeof(CoopObjPacket) && sizeof(CoopNamePacket) != sizeof(CoopEventPacket) &&
               sizeof(CoopNamePacket) != sizeof(CoopEnemyPacket) && sizeof(CoopNamePacket) != sizeof(CoopPacket) &&
               sizeof(CoopNamePacket) != sizeof(CoopAsTreePacket) && sizeof(CoopNamePacket) != sizeof(CoopPosePacket),
               "distinct sizes (protocol 62 name packet)");
#define COOP_CHALLENGE_MAGIC 0x56435753u  // "SWCV"
typedef struct {
    uint32_t magic;
    uint8_t version, pad[3];
    uint64_t session, cookie;
} CoopChallenge;
_Static_assert(sizeof(CoopChallenge) == 24 && sizeof(CoopChallenge) < sizeof(CoopPacket) &&
               sizeof(CoopChallenge) < sizeof(CoopEnemyPacket) && sizeof(CoopChallenge) < sizeof(CoopObjPacket) &&
               sizeof(CoopChallenge) < sizeof(CoopEventPacket) && sizeof(CoopChallenge) < sizeof(CoopNamePacket) &&
               sizeof(CoopChallenge) < sizeof(CoopPosePacket) && sizeof(CoopChallenge) < sizeof(CoopAsTreePacket),
               "challenge is distinct and smaller than a state datagram");
// (BOTWRecompAndroid, 2026-11-28) The host refuses a guest: a small tagged datagram ("SWCX", 32 B, host -> guest). A
// build that does not know it ignores it (its size matches no other kind), so a PC Savage Wind Co-op peer still
// interoperates; such a guest is simply not told why (and a PC host does not check names at all).
#define COOP_REFUSE_MAGIC 0x58435753u  // "SWCX"
enum { COOP_REFUSE_NAME_TAKEN = 1, COOP_REFUSE_REMOVED = 2 };
typedef struct {
    uint32_t magic;
    uint8_t version, reason, pad[2];  // reason: COOP_REFUSE_*
    uint64_t session, echo;           // the host's session, and the refused guest's (it ignores any other)
    uint64_t pad2;
} CoopRefuse;
_Static_assert(sizeof(CoopRefuse) == 32 && sizeof(CoopRefuse) != sizeof(CoopChallenge), "co-op refusal wire layout");
// LAN room beacon ("SWCR": the same four letters as the ragdoll pose, but it only travels to UDP COOP_DISCOVERY_PORT,
// untagged: a listener does not know the room's code, and the code is never sent, only whether there is one).
#define COOP_BEACON_MAGIC 0x52435753u  // "SWCR"
#define COOP_BEACON_CODE 1u            // flags: the room needs a join code
typedef struct {
    uint32_t magic;
    uint8_t version, players, max_players, flags;
    uint16_t port, pad;
    char name[COOP_NAME_LEN];  // the room's name (the host's player name when it has none), NUL-terminated UTF-8 (coop_name_ok)
} CoopBeacon;
_Static_assert(sizeof(CoopBeacon) == 12 + COOP_NAME_LEN, "co-op beacon wire layout");
// (protocol 80, coop-fauna) The host's small animals near the guest: an eighth datagram kind, host -> partner only.
#define COOP_FAUNA_MAGIC 0x46435753u  // "SWCF"
typedef struct {
    uint32_t magic;
    uint8_t version, reserved8;
    uint16_t reserved;
    uint32_t seq;
    uint32_t pad;
    uint64_t session, echo;
    CoopFauna f;
} CoopFaunaPacket;
_Static_assert(sizeof(CoopFaunaAnimal) == 20 && sizeof(CoopFauna) == 24 + 20 * COOP_FAUNA_MAX &&
               sizeof(CoopFaunaPacket) == 32 + sizeof(CoopFauna), "co-op fauna wire layout");
_Static_assert(sizeof(CoopFaunaPacket) != sizeof(CoopObjPacket) && sizeof(CoopFaunaPacket) != sizeof(CoopEventPacket) &&
               sizeof(CoopFaunaPacket) != sizeof(CoopEnemyPacket) && sizeof(CoopFaunaPacket) != sizeof(CoopPacket) &&
               sizeof(CoopFaunaPacket) != sizeof(CoopAsTreePacket) && sizeof(CoopFaunaPacket) != sizeof(CoopPosePacket) &&
               sizeof(CoopFaunaPacket) != sizeof(CoopNamePacket) && sizeof(CoopFaunaPacket) != sizeof(CoopChallenge),
               "distinct sizes (protocol 80 fauna packet)");
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
// (49: the state packet, 1344 B, is now the largest kind)
#define MAX_DATAGRAM MAX2(sizeof(CoopPacket), MAX2(sizeof(CoopEnemyPacket), sizeof(CoopEventPacket)))
_Static_assert(MAX_DATAGRAM >= sizeof(CoopPacket), "the receive buffer holds a state packet");
_Static_assert(MAX_DATAGRAM >= sizeof(CoopFaunaPacket), "the receive buffer holds a fauna packet");
#define EVENT_QUEUE 128

static uint64_t local_session, peer_session;
static uint64_t challenge_key[2], guest_challenge;

// (protocol 53, 2026-11-15, user: playing over the internet with a forwarded port, no VPN) The join code. Every
// datagram ends with an 8-byte tag: SipHash-2-4 of the datagram under a key made from SAVAGEWIND_COOP_CODE (the
// same word typed on both PCs; empty = no code, then both must have none). A datagram whose tag does not match is
// dropped before anything reads it, so a stranger who finds the open port cannot join or send the game anything.
// (It does not hide the traffic and does not stop someone who can see and replay it; the session ids, sequence
// numbers and field checks stay as before.)
#define COOP_TAG 8
static uint64_t code_k0, code_k1;
static inline uint64_t rotl64(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }
#define SIPROUND do { v0 += v1; v1 = rotl64(v1, 13); v1 ^= v0; v0 = rotl64(v0, 32); v2 += v3; v3 = rotl64(v3, 16); \
    v3 ^= v2; v0 += v3; v3 = rotl64(v3, 21); v3 ^= v0; v2 += v1; v1 = rotl64(v1, 17); v1 ^= v2; v2 = rotl64(v2, 32); } while (0)
static uint64_t siphash24(uint64_t k0, uint64_t k1, const unsigned char *in, size_t len) {
    uint64_t v0 = 0x736f6d6570736575ull ^ k0, v1 = 0x646f72616e646f6dull ^ k1;
    uint64_t v2 = 0x6c7967656e657261ull ^ k0, v3 = 0x7465646279746573ull ^ k1;
    size_t end = len & ~(size_t)7;
    for (size_t i = 0; i < end; i += 8) {
        uint64_t m = 0;
        for (int j = 7; j >= 0; j--) m = (m << 8) | in[i + j];
        v3 ^= m; SIPROUND; SIPROUND; v0 ^= m;
    }
    uint64_t b = (uint64_t)len << 56;
    for (size_t j = 0; j < (len & 7); j++) b |= (uint64_t)in[end + j] << (8 * j);
    v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
    v2 ^= 0xff; SIPROUND; SIPROUND; SIPROUND; SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}
// The key from the code: two SipHashes of it under fixed keys (spaces around it and letter case do not matter).
static void code_key_derive(const char *code, uint64_t *out0, uint64_t *out1) {
    unsigned char c[64];
    size_t n = 0;
    while (code && (*code == ' ' || *code == '\t')) code++;
    for (; code && *code && n < sizeof c; code++) c[n++] = (unsigned char)(*code >= 'A' && *code <= 'Z' ? *code + 32 : *code);
    while (n && (c[n - 1] == ' ' || c[n - 1] == '\t' || c[n - 1] == '\r' || c[n - 1] == '\n')) n--;
    uint64_t k0 = siphash24(0x5361766167655769ull, 0x6e64436f6f704b30ull, c, n);
    uint64_t k1 = siphash24(0x5361766167655769ull, 0x6e64436f6f704b31ull, c, n);
    // (protocol 100) Stretch it: about 2^20 SipHashes (tens of ms once per start) per guess, so the 40-bit generated
    // code can't be brute-forced offline from one captured datagram. Worked out in locals: a running network thread
    // never sees a half-stretched key (the unit test re-keys while it runs; that failed on a slow CI machine).
    for (uint32_t i = 0; i < (1u << 20); i++) {
        uint64_t next = siphash24(k0, k1, c, n);
        k1 = siphash24(k1, k0, c, n) ^ i;
        k0 = next;
    }
    *out0 = k0, *out1 = k1;
}
static void code_key_init(const char *code) { code_key_derive(code, &code_k0, &code_k1); }
static void tag_put(unsigned char *p, uint64_t t) { for (int i = 0; i < 8; i++) p[i] = (unsigned char)(t >> (8 * i)); }

// ---- (BOTWRecompAndroid, 2026-11-30) IPv6. The game socket is AF_INET6 and dual stack when it can be (a v4-mapped peer is
// an ordinary sockaddr_in again), and everything else in this file keeps using struct sockaddr_in: a true IPv6 peer is
// stood for by a synthetic one, 240.0.0.0/8 (reserved, never routed) + an index into this "address book", whose entry
// holds the real sockaddr_in6. Entries are made only for addresses whose datagram carried a right tag, or that we
// ourselves aim at (a peer, a probe candidate); the least recently used goes first, never one a connection still uses.
// Only raw_sendto() below turns a synthetic address back, so every sendto on the game socket goes through it.
static bool sock_v6;  // the game socket is AF_INET6 (dual stack)
#define BOOK_N 64
#define BOOK_PREFIX 0xf0000000u
static struct { bool used; struct sockaddr_in6 a; uint64_t stamp; } book[BOOK_N];
static uint64_t book_clock;
static pthread_mutex_t book_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t book_live_mask(void);  // (below: the entries a connection or a probe uses; takes locks: not under `lock`)
static bool addr_synth(const struct sockaddr_in *a) { return (ntohl(a->sin_addr.s_addr) & 0xff000000u) == BOOK_PREFIX; }
// the synthetic address of a true IPv6 peer (live: bit per entry that must stay); false: the book is full of live ones
static bool book_add(const struct sockaddr_in6 *a6, uint64_t live, struct sockaddr_in *out) {
    pthread_mutex_lock(&book_lock);
    int slot = -1, free_i = -1, lru = -1;
    for (int i = 0; i < BOOK_N && slot < 0; i++) {
        if (!book[i].used) { if (free_i < 0) free_i = i; continue; }
        if (book[i].a.sin6_port == a6->sin6_port && book[i].a.sin6_scope_id == a6->sin6_scope_id &&
            !memcmp(&book[i].a.sin6_addr, &a6->sin6_addr, 16)) slot = i;
        else if (!((live >> i) & 1) && (lru < 0 || book[i].stamp < book[lru].stamp)) lru = i;
    }
    if (slot < 0) slot = free_i >= 0 ? free_i : lru;
    if (slot < 0) { pthread_mutex_unlock(&book_lock); return false; }
    if (!book[slot].used || memcmp(&book[slot].a.sin6_addr, &a6->sin6_addr, 16) || book[slot].a.sin6_port != a6->sin6_port ||
        book[slot].a.sin6_scope_id != a6->sin6_scope_id) {
        book[slot].a = *a6;
        book[slot].a.sin6_flowinfo = 0;
        book[slot].used = true;
    }
    book[slot].stamp = ++book_clock;
    memset(out, 0, sizeof *out);
    out->sin_family = AF_INET;
    out->sin_port = a6->sin6_port;  // (the real port too, so two peers behind one address differ as before)
    out->sin_addr.s_addr = htonl(BOOK_PREFIX | (uint32_t)(slot + 1));
    pthread_mutex_unlock(&book_lock);
    return true;
}
static bool book_get(const struct sockaddr_in *syn, struct sockaddr_in6 *out) {
    if (!addr_synth(syn)) return false;
    uint32_t i = (ntohl(syn->sin_addr.s_addr) & 0xffffffu) - 1;
    bool ok = false;
    pthread_mutex_lock(&book_lock);
    if (i < BOOK_N && book[i].used) *out = book[i].a, book[i].stamp = ++book_clock, ok = true;
    pthread_mutex_unlock(&book_lock);
    return ok;
}
static void book_clear(void) {
    pthread_mutex_lock(&book_lock);
    memset(book, 0, sizeof book);
    pthread_mutex_unlock(&book_lock);
}
static void v4_to_mapped(const struct sockaddr_in *a, struct sockaddr_in6 *o) {
    memset(o, 0, sizeof *o);
    o->sin6_family = AF_INET6, o->sin6_port = a->sin_port;
    memset(&o->sin6_addr, 0, 10);
    ((uint8_t *)&o->sin6_addr)[10] = ((uint8_t *)&o->sin6_addr)[11] = 0xff;
    memcpy((uint8_t *)&o->sin6_addr + 12, &a->sin_addr, 4);
}
// What a received source address stands for in the rest of this file (add: make a book entry for a true IPv6 one,
// only after its tag was right). false: not representable.
static bool addr_from_storage(const struct sockaddr_storage *ss, bool add, struct sockaddr_in *out) {
    if (ss->ss_family == AF_INET) { memcpy(out, ss, sizeof *out); return !addr_synth(out); }  // (240/8: ours, above)
    if (ss->ss_family != AF_INET6) return false;
    const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)ss;
    if (IN6_IS_ADDR_V4MAPPED(&a6->sin6_addr)) {
        memset(out, 0, sizeof *out);
        out->sin_family = AF_INET, out->sin_port = a6->sin6_port;
        memcpy(&out->sin_addr, (const uint8_t *)&a6->sin6_addr + 12, 4);
        return !addr_synth(out);
    }
    return add && book_add(a6, book_live_mask(), out);
}
// "1.2.3.4:47000" or "[2001:db8::1]:47000": the real address (a rotating buffer, for the log)
static const char *addr_str(const struct sockaddr_in *a) {
    static _Thread_local char buf[4][80];
    static _Thread_local unsigned k;
    char *b = buf[k++ & 3], ip[INET6_ADDRSTRLEN] = "?";
    struct sockaddr_in6 a6;
    if (book_get(a, &a6)) {
        inet_ntop(AF_INET6, &a6.sin6_addr, ip, sizeof ip);
        snprintf(b, sizeof buf[0], "[%s]:%u", ip, (unsigned)ntohs(a6.sin6_port));
    } else {
        inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
        snprintf(b, sizeof buf[0], "%s:%u", ip, (unsigned)ntohs(a->sin_port));
    }
    return b;
}
static const char *storage_str(const struct sockaddr_storage *ss) {  // (an address not in the book yet: the log of a refused datagram)
    static _Thread_local char b[80];
    char ip[INET6_ADDRSTRLEN] = "?";
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)ss;
        inet_ntop(AF_INET6, &a6->sin6_addr, ip, sizeof ip);
        snprintf(b, sizeof b, "[%s]:%u", ip, (unsigned)ntohs(a6->sin6_port));
    } else {
        const struct sockaddr_in *a4 = (const struct sockaddr_in *)ss;
        inet_ntop(AF_INET, &a4->sin_addr, ip, sizeof ip);
        snprintf(b, sizeof b, "%s:%u", ip, (unsigned)ntohs(a4->sin_port));
    }
    return b;
}
// The one place that sends on the game socket (all of it: datagrams, probes, STUN, the LAN beacon).
static int raw_sendto_ss(CoopSocket s, const void *buf, int len, const struct sockaddr_storage *to) {
    if (!sock_v6) {
        if (to->ss_family != AF_INET) return -1;
        return (int)sendto(s, (const char *)buf, len, 0, (const struct sockaddr *)to, sizeof(struct sockaddr_in));
    }
    struct sockaddr_in6 a6;
    if (to->ss_family == AF_INET) v4_to_mapped((const struct sockaddr_in *)to, &a6);
    else memcpy(&a6, to, sizeof a6);
    return (int)sendto(s, (const char *)buf, len, 0, (const struct sockaddr *)&a6, sizeof a6);
}
static int raw_sendto(CoopSocket s, const void *buf, int len, const struct sockaddr_in *to) {
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    struct sockaddr_in6 a6;
    if (addr_synth(to)) {
        if (!book_get(to, &a6)) return -1;  // (evicted, or never ours)
        memcpy(&ss, &a6, sizeof a6);
    } else memcpy(&ss, to, sizeof *to);
    return raw_sendto_ss(s, buf, len, &ss);
}

#include "coop_wire.inc"
static uint64_t wire_tx_plain, wire_tx_wire;  // bytes handed to coop_sendto, bytes sent (tags included)
static uint32_t wire_tx_msgs, wire_tx_frames;
static uint16_t wire_next_id;
static int rx_wire_n;  // the datagram being handled arrived in this many bytes (an answer must not be larger)
// Send one datagram with its tag. Packed and, when still above WIRE_LIMIT, in fragments (coop_wire.inc), unless the
// peer speaks the old plain form (then: len + COOP_TAG bytes, as before). Returns len, or -1.
static const void *pc_out(const void *buf, int len, void *scratch);  // (PC mode: below)
static bool destination_pc(const struct sockaddr_in *to);
static uint8_t pc_version_to(const struct sockaddr_in *to);
static int coop_send_dialect(CoopSocket s, const void *buf, int len, const struct sockaddr_in *to, bool pc) {
    if (len < 1 || len > (int)MAX_DATAGRAM) return -1;
    uint64_t pcw[(MAX_DATAGRAM + 7) / 8];
    if (pc) {
        const void *translated = pc_out(buf, len, pcw);
        if (translated != pcw) memcpy(pcw, translated, (size_t)len);
        if (len >= 5) ((unsigned char *)pcw)[4] = pc_version_to(to);
        buf = pcw;
    }
    uint64_t now = plat_now_ns();
    wire_tx_plain += (uint64_t)len, wire_tx_msgs++;
    if (pc || wire_send_plain(to->sin_addr.s_addr, to->sin_port, now)) {
        unsigned char w[MAX_DATAGRAM + COOP_TAG];
        memcpy(w, buf, (size_t)len);
        tag_put(w + len, siphash24(code_k0, code_k1, w, (size_t)len));
        wire_tx_wire += (uint64_t)len + COOP_TAG, wire_tx_frames++;
        return raw_sendto(s, w, len + COOP_TAG, to) == len + COOP_TAG ? len : -1;
    }
    WireOut o;
    if (!wire_encode(buf, len, ++wire_next_id, &o)) return -1;
    bool ok = true;
    for (int i = 0; i < o.n; i++) {
        unsigned char w[WIRE_LIMIT];
        memcpy(w, o.buf[i], (size_t)o.len[i]);
        tag_put(w + o.len[i], siphash24(code_k0, code_k1, w, (size_t)o.len[i]));
        wire_tx_wire += (uint64_t)o.len[i] + COOP_TAG, wire_tx_frames++;
        ok &= raw_sendto(s, w, o.len[i] + COOP_TAG, to) == o.len[i] + COOP_TAG;
    }
    return ok ? len : -1;
}
static int coop_sendto(CoopSocket s, const void *buf, int len, const struct sockaddr_in *to) {
    return coop_send_dialect(s, buf, len, to, destination_pc(to));
}

void coop_net_wire_stats(uint64_t *plain_bytes, uint64_t *wire_bytes, uint32_t *frames, uint32_t *rx_dropped) {
    *plain_bytes = wire_tx_plain, *wire_bytes = wire_tx_wire, *frames = wire_tx_frames, *rx_dropped = wire_rx_dropped;
}
// The received datagram's length without its tag, or -1 when the tag is wrong (another join code, or not ours).
static int tag_check(const unsigned char *w, int n) {
    if (n < COOP_TAG + 8) return -1;
    unsigned char t[8];
    tag_put(t, siphash24(code_k0, code_k1, w, (size_t)(n - COOP_TAG)));
    return memcmp(t, w + n - COOP_TAG, 8) ? -1 : n - COOP_TAG;
}
static uint32_t code_rejected;  // (tests, log)
_Static_assert(MAX_DATAGRAM + COOP_TAG <= 2048, "coop_sendto's buffer holds the largest datagram and its tag");
// Process lifetime: never accept delayed packets from a replaced session (the last ones; a list that grew with every join
// and refusal let anyone with the room's code fill the memory and slow every packet)
#define RETIRED_N 256
static uint64_t retired[RETIRED_N];
static unsigned retired_next;

static bool magbeam_ok(const CoopPacket *p) {
    if (!(p->flags & COOP_FLAG_MAGBEAM))
        return !p->magbeam_tip[0] && !p->magbeam_tip[1] && !p->magbeam_tip[2];
    if (!(p->flags & COOP_FLAG_IN_WORLD) || !p->area) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(p->magbeam_tip[i]) || fabsf(p->magbeam_tip[i]) > 100000) return false;
    return coop_magbeam_dist2(p->magbeam_tip, p->pos) <= COOP_MAGBEAM_RANGE * COOP_MAGBEAM_RANGE;
}

static bool stasisfx_ok(const CoopPacket *p) {
    const CoopStasisFx *s = &p->stasisfx;
    if (s->flags & ~(COOP_STASISFX_ARROW | COOP_STASISFX_VISIBLE | COOP_STASISFX_START)) return false;
    if (s->hash) {
        if (!s->serial || !p->area || !(p->flags & COOP_FLAG_IN_WORLD)) return false;
    } else if (s->serial || s->flags || s->foe_ticks) return false;
    int x = s->direction[0], y = s->direction[1], z = s->direction[2];
    if (!(s->flags & COOP_STASISFX_ARROW)) return !(s->flags & COOP_STASISFX_VISIBLE) && !s->charge && !x && !y && !z;
    int length2 = x * x + y * y + z * z;
    return s->charge >= 1 && s->charge <= 100 && x >= -127 && y >= -127 && z >= -127 &&
           length2 >= 126 * 126 && length2 <= 128 * 128;
}

static bool packet_valid(const CoopPacket *p) {
    if (p->magic != COOP_MAGIC || p->version != COOP_VERSION_OWN || !p->session ||
        ((p->flags & COOP_FLAG_BLUE_FIRE) &&
         (p->flags & (COOP_FLAG_BURNING | COOP_FLAG_IN_WORLD)) != (COOP_FLAG_BURNING | COOP_FLAG_IN_WORLD)) ||
        ((p->flags & COOP_FLAG_LINK_ELEM) && !(p->flags & COOP_FLAG_IN_WORLD)) || p->anim >= COOP_ANIM_COUNT ||
        p->anim_upper >= COOP_ANIM_UPPER_COUNT || p->face >= COOP_FACE_COUNT || !weapon_name_ok(p->weapon) ||
        (p->aim_flags & ~COOP_AIM_FLAGS) || p->aim_pitch < -90 || p->aim_pitch > 90 || p->aim_yaw < -127 ||
        !weapon_name_ok(p->armor[0]) || !weapon_name_ok(p->armor[1]) || !weapon_name_ok(p->armor[2]) ||
        !isfinite(p->yaw) || fabsf(p->yaw) > 360 || !isfinite(p->speed) || p->speed < 0 || p->speed > 1000 ||
        p->weather > COOP_WEATHER_TYPES || p->moon_day > COOP_MOON_DAY_ON ||
        (p->origin && (p->weather || p->moon_day || p->bloodmoon)) || p->origin >= COOP_MAX_PLAYERS ||
        p->your_id >= COOP_MAX_PLAYERS || (p->role & ~(COOP_ROLE_PARTNER | COOP_ROLE_WORLD)))  // (56, 58)
        return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(p->pos[i]) || fabsf(p->pos[i]) > 100000) return false;
    if (!magbeam_ok(p) || !stasisfx_ok(p)) return false;
    for (int i = 0; i < COOP_GEAR_COUNT; i++)
        if (!gear_ok(&p->gear[i])) return false;
    for (int i = 0; i < COOP_BOMBS; i++)
        if (!coop_bomb_ok(&p->bombs[i])) return false;
    if (!coop_horse_ok(&p->horse)) return false;
    for (int i = 0; i < COOP_HELD_ITEMS; i++)
        if (!held_ok(&p->held[i])) return false;
    for (int i = 0; i < COOP_SHOT_VIEWS; i++)
        if (!coop_shot_view_ok(&p->shots[i])) return false;
    return true;
}

static bool session_retired(uint64_t session) {
    for (int i = 0; i < RETIRED_N; i++) if (session && retired[i] == session) return true;
    return false;
}

static bool adopt_session(uint64_t session) {
    if (peer_session == session) return true;
    if (session_retired(session)) return false;
    if (peer_session) {
        retired[retired_next++ % RETIRED_N] = peer_session;
    }
    peer_session = session;
    return true;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static CoopState local;
static uint32_t sent, received;
static uint8_t sent_weather, sent_moon_day;
static _Atomic int refuse_pending;  // guest refusal reason, consumed when the network is reaped
static bool running, have_peer, host_mode;  // host_mode: no SAVAGEWIND_COOP_PEER, the peer is whoever calls
static struct sockaddr_in peer;
static CoopSocket sock = COOP_BAD_SOCKET;

// ---- (BOTWRecompAndroid, 2026-12-04) PC compatibility mode: the differences from Savage Wind Co-op 0.3.5 (protocol 111)
// A PC's 0.3.5 wire differs from ours in:
//  - the version byte (111);
//  - a held item: name[24] + pos[3] + int16 rot[4] (a quaternion; all 0 or unit length, else the PC drops the WHOLE state
//    packet), where ours is name[28] + pos[3] + float scale;
//  - the name packet: our pad[2] are the PC's `respawn` (host: its "after Game Over" mode + 1, <= 3) and `share_opts` (host:
//    KNOWN / shared progression / inventory / rupees, voice range, rest mode; mask 0x7f); pad2 is the host's enemy life
//    percent + 1 (u16) and `revive` (u16: low byte the host's "when a player dies" mode + 1, <= 4; high byte the host options
//    COOP_HOST_OPT2_*: KNOWN 1, story off 2, PvP off 4, Coliseum Lynel level << 3 (0..4); mask 0x3f). An entry's tint carries
//    the player's tunic colour in its low nibble and their look index (0 Link, 1..15 an overlay look) in its high one;
//  - an armor name's byte 30: that piece's dye (1..16) after a shorter name;
//  - event 39 is COOP_EV_REVIVE (ours: COOP_EV_THROW_FLY); COOP_EV_LIGHTNING only from the host; events 40 SHAREDINV, 41 REST,
//    42 SHAREDINV_DISH and 43 KOROK are features we do not have (shared progression / inventory, rest vote, Koroks);
//  - CoopDrop (event 10) is 112 bytes: no yaw but an orientation quaternion rot[4] (x, y, z, w; all 0 = unknown), then the
//    speed vel[3] (m/s, finite, |x| <= 60), the spin angvel[3] (int16, rad/s * 256, |x| <= 32512) and pad2 (0).
// What 0.4.0 .. 0.6.2 (protocols 112..125) added, all optional for a peer that never sends it:
//  - the state packet's aim_flags bit 8 (123 BOLTWARN: a storm warns the sender's gear): cleared here;
//  - the fire event's flags bit 1 (112: a blue flame, the Hateno lanterns): taken as it is;
//  - drop flags 4 TREE / 8 LIVE (124: fruit fallen from a tree / still on it): TREE cleared (a normal item), LIVE ignored;
//  - name packet: share_opts bit 0x80 (118 HOSTSAVE) and host options 2 bits 0x40 LIVEWORLD / 0x80 LWHITS_OFF (117): masks 0xff;
//  - reliable events 47 ENEMY_WEAPON (116 WEAPONSYNC) and 55 ENEMY_WEAPON_REST (126 EWLOOSE): ours too (the same numbers and
//    layouts), taken and sent as they are;
//  - reliable events 44..54 otherwise (bullet time, partners' hearts, "gone" flags, host save, dropped-item lightning, map
//    pings, cutscene start, live trees, fruit) and 56 (129 BEASTWP): acknowledged and ignored;
//  - enemy flag bit 20 NOTICED (116): not taken (take_remote_enemies keeps only the bits we know), never sent;
//  - enemy flag bits 21..31 HITKIND (126: the kind and power of the sender's player's last hit): ours too (the same bits
//    between phones), taken and sent;
//  - "SWCK" chunks (115: a datagram over 1160 B in two parts, only to a peer that seems not to get large ones): joined
//    here (pc_chunk_in); "SWCD" enemy ragdoll poses (124): not used (no branch takes their size and magic);
//  - a guest's COOP_EV_LIGHTNING is taken by the host now (GUESTBOLT): sent.
// Sent: held items as name[24] with no rotation, respawn / share_opts 0 and revive = off as a host (what we do not have),
// event 39 (ours) swallowed, drops with an unknown orientation (rot all 0: the receiver keeps the
// item's own), no speed and no spin. Received: everything above accepted and turned into ours; events 40..43 acknowledged
// and ignored; so are 44..56 (47 and 55 taken: see above).
typedef struct { char name[24]; float pos[3]; int16_t rot[4]; } PcHeldItem;
_Static_assert(sizeof(PcHeldItem) == sizeof(CoopHeldItem) && sizeof(PcHeldItem) == 44, "PC held item layout");
typedef struct {
    uint32_t id, area;
    float pos[3], rot[4];
    int32_t life;
    uint8_t flags, pad[3];
    char name[COOP_DROP_NAME];
    float vel[3];
    int16_t angvel[3];
    uint16_t pad2;
} PcDrop;
_Static_assert(sizeof(PcDrop) == 112 && sizeof(PcDrop) <= COOP_EVENT_DATA, "PC drop layout");
_Static_assert(sizeof(CoopDrop) == 80 && sizeof(CoopThrowFly) == 92, "event sizes the PC mode relies on");
#define PC_LOOK_SHIFT 4  // (a name entry's tint: tunic colour in the low nibble, look index in the high one)
#define PC_DROP_BYTES 112
#define PC_ARMOR_STAIN 30
#define PC_ENEMY_HP_MAX 400
#define PC_RESPAWN_MODES 3
#define PC_REVIVE_MODES 4
#define PC_SHARE_OPT_MASK 0xffu  // (0.6: 0x80 HOSTSAVE)
#define PC_HOST_OPT2_MASK 0xffu  // (0.6: 0x40 LIVEWORLD, 0x80 LWHITS_OFF)
#define PC_HOST_OPT2_ARENA_MASK 0x38u
#define PC_HOST_OPT2_ARENA_SHIFT 3u
#define PC_ARENA_LEVELS 4
// (0.3.5 reliable events with no counterpart here: 40 SHAREDINV, 41 REST, 42 SHAREDINV_DISH, 43 KOROK)
#define PC_EV_SHAREDINV 40
#define PC_EV_KOROK 43
// (0.4 .. 0.6: 44 BULLET, 45 VITALS, 46 GONE, 47 ENEMY_WEAPON, 48 HOSTSAVE, 49 DROPBOLT, 50 PING, 51 STORYREQ, 52 TREE_LIVE,
// 54 FRUIT, 55 ENEMY_WEAPON_REST (126), 56 BEAST_WP (129), 57 DRAGON, 58 FOODBUFF, 59 UPGRADES_OPT (0.7.8.1 .. 0.7.8.3, still 129): none here either)
#define PC_EV_NEW_FIRST 44
#define PC_EV_NEW_LAST 59
#define PC_AIM_BOLTWARN 8u
#define PC_DROP_F_TREE 4u
#define PC_DROP_F_LIVE 8u
static CoopPcSeen pc_seen[COOP_MAX_PLAYERS];  // translated traffic, by direct connection
static int pc_host_hp = -1, pc_host_revive = -1;  // (what a PC host's name packets say; -1 not heard)
// (104, ENEMYHP) enemy life percent per extra player: ours (a host sends it), the host's (a guest; -1 not heard yet)
static int local_enemy_hp = 0, host_enemy_hp = -1;
// (104) the room's player count for it: ours (the most heard at once in this room, a host sends it), the host's (a guest; 0
// not heard). Every room (a start, a guest's new host session) has a new serial: the count starts again there.
static unsigned local_ehp_players = 1, host_ehp_players;
static uint32_t room_serial;
void coop_net_pc_seen(CoopPcSeen *out) {
    pthread_mutex_lock(&lock);
    *out = (CoopPcSeen){0};
    for (int g = 0; g < COOP_MAX_PLAYERS; g++) {
        out->looks += pc_seen[g].looks;
        out->held_rot += pc_seen[g].held_rot;
        out->dye += pc_seen[g].dye;
        out->settings += pc_seen[g].settings;
        out->revive_events += pc_seen[g].revive_events;
        out->drops += pc_seen[g].drops;
        out->ignored_events += pc_seen[g].ignored_events;
        out->boltwarn += pc_seen[g].boltwarn;
        out->blue_fire += pc_seen[g].blue_fire;
        out->tree_drops += pc_seen[g].tree_drops;
        out->old_items += pc_seen[g].old_items;
    }
    pthread_mutex_unlock(&lock);
}
void coop_net_pc_host_settings(int *enemy_hp, int *revive) {
    pthread_mutex_lock(&lock);
    *enemy_hp = pc_host_hp, *revive = pc_host_revive;
    pthread_mutex_unlock(&lock);
}
void coop_net_set_enemy_hp(int per) {
    pthread_mutex_lock(&lock);
    local_enemy_hp = per < 0 ? 0 : per > COOP_ENEMY_HP_MAX ? COOP_ENEMY_HP_MAX : per;
    pthread_mutex_unlock(&lock);
}
int coop_net_enemy_hp(void) {
    pthread_mutex_lock(&lock);
    int v = running && !host_mode ? host_enemy_hp : local_enemy_hp;
    pthread_mutex_unlock(&lock);
    return v;
}
void coop_net_set_enemy_hp_players(unsigned n) {
    pthread_mutex_lock(&lock);
    local_ehp_players = n < 1 ? 1 : n > COOP_MAX_PLAYERS ? COOP_MAX_PLAYERS : n;
    pthread_mutex_unlock(&lock);
}
unsigned coop_net_enemy_hp_players(void) {
    pthread_mutex_lock(&lock);
    unsigned v = running && !host_mode ? host_ehp_players : 0;
    pthread_mutex_unlock(&lock);
    return v;
}
uint32_t coop_net_room_serial(void) {
    pthread_mutex_lock(&lock);
    uint32_t v = room_serial;
    pthread_mutex_unlock(&lock);
    return v;
}
void coop_net_set_pc_mode(bool on) { pc_wanted = on; }
bool coop_net_pc_mode(void) { return pc_mode; }

static bool weapon_name_ok(const char *w);
// The PC's held_ok (SavageWind-Coop 0.3.0 and 0.3.5, runtime/coop_net.c: unchanged between them)
static bool pc_held_ok(const PcHeldItem *h) {
    if (!memchr(h->name, 0, sizeof h->name) || !weapon_name_ok(h->name)) return false;
    if (h->rot[0] || h->rot[1] || h->rot[2] || h->rot[3]) {
        float n = 0;
        for (int i = 0; i < 4; i++) n += (h->rot[i] / 32767.0f) * (h->rot[i] / 32767.0f);
        if (n < 0.9f || n > 1.1f) return false;
    }
    for (int i = 0; i < 3; i++)
        if (!isfinite(h->pos[i]) || fabsf(h->pos[i]) > 5) return false;
    return true;
}
// (a name that does not fit the PC's 24 bytes is not sent: truncated it would name another item)
static void held_to_pc(const CoopHeldItem *o, PcHeldItem *p) {
    memset(p, 0, sizeof *p);
    size_t n = strnlen(o->name, sizeof o->name);
    if (!n || n > sizeof p->name - 1) return;
    memcpy(p->name, o->name, n);
    memcpy(p->pos, o->pos, sizeof p->pos);
    if (pc_quirks) p->rot[3] = 32767;  // (what a PC sends for an upright item: the identity)
}
static void held_from_pc(const PcHeldItem *p, CoopHeldItem *o, CoopPcSeen *seen) {
    memset(o, 0, sizeof *o);
    memcpy(o->name, p->name, sizeof p->name);
    memcpy(o->pos, p->pos, sizeof o->pos);
    o->scale = 1.0f;  // (the rotation has no place in ours: ignored)
    if (p->rot[0] || p->rot[1] || p->rot[2] || p->rot[3]) seen->held_rot++;
}
// A datagram for a PC: our state / name packet in the PC's form (in `scratch`, MAX_DATAGRAM bytes; others as they are)
static const void *pc_out(const void *buf, int len, void *scratch) {
    uint32_t magic;
    if (len < 4) return buf;
    memcpy(&magic, buf, 4);
    if (magic == COOP_MAGIC && len == (int)sizeof(CoopPacket)) {
        CoopPacket *p = scratch;
        memcpy(p, buf, sizeof *p);
        for (int i = 0; i < COOP_HELD_ITEMS; i++) {
            CoopHeldItem o = p->held[i];
            PcHeldItem h;
            held_to_pc(&o, &h);
            memcpy(&p->held[i], &h, sizeof h);
        }
        for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
            p->armor[i][31] = 0;
            if (strnlen(p->armor[i], PC_ARMOR_STAIN) < PC_ARMOR_STAIN) p->armor[i][PC_ARMOR_STAIN] = pc_quirks && p->armor[i][0] ? 5 : 0;

        }
        return p;
    }
    if (magic == COOP_NAME_MAGIC && len == (int)sizeof(CoopNamePacket)) {
        CoopNamePacket *p = scratch;
        memcpy(p, buf, sizeof *p);
        // (enemy_hp u16, revive u16: percent / mode + 1, 1 = off; a guest sends 0, "not set". respawn / share_opts 0: not known,
        // the PC keeps its own; the revive high byte 0: the host options 2 are not known either)
        p->pad[0] = p->pad[1] = 0;
        p->pad2 = host_mode ? (pc_quirks ? 51u | (4u << 16) : (uint32_t)(local_enemy_hp + 1) | (1u << 16)) : 0;
        if (pc_quirks && host_mode) {  // (a 0.3.5 PC host: respawn 2, shared progression / inventory / rupees, voice range 2,
                                       // rest mode host only; story and PvP off, Lynel level 3, revive window solo)
            p->pad[0] = 3, p->pad[1] = 0x01 | 0x02 | 0x04 | (2 << 3) | 0x20 | 0x40;
            p->pad2 |= ((0x01u | 0x02u | 0x04u | (3u << PC_HOST_OPT2_ARENA_SHIFT)) << 8) << 16;
        }
        if (pc_quirks)
            for (int i = 0; i < p->count && i < COOP_MAX_PLAYERS; i++) p->e[i].tint = (uint8_t)((p->e[i].tint & 0x0f) | ((1 + i % 15) << PC_LOOK_SHIFT));
        return p;
    }
    return buf;
}
// A datagram from a PC (n bytes at w, our copy to change): false: the PC's own receiver would drop it
static bool pc_in(unsigned char *w, int n, int link, bool host_settings) {
    CoopPcSeen *seen = &pc_seen[link];
    uint32_t magic;
    if (n >= 8 && !PC_VERSION(w[4])) return true;  // (another protocol: left alone, so the version log names it)
    if (n < 4) return true;
    memcpy(&magic, w, 4);
    if (magic == COOP_MAGIC && n == (int)sizeof(CoopPacket)) {
        CoopPacket *p = (CoopPacket *)w;
        if (p->aim_flags & PC_AIM_BOLTWARN) seen->boltwarn++;
        p->aim_flags &= (uint8_t)~PC_AIM_BOLTWARN;  // (123: a storm warns the PC player's gear; we draw no sparks for it)
        for (int i = 0; i < COOP_HELD_ITEMS; i++) {
            PcHeldItem h;
            memcpy(&h, &p->held[i], sizeof h);
            if (!pc_held_ok(&h)) return false;
            CoopHeldItem o;
            held_from_pc(&h, &o, seen);
            memcpy(&p->held[i], &o, sizeof o);
        }
        for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
            if (strnlen(p->armor[i], PC_ARMOR_STAIN) < PC_ARMOR_STAIN) {
                if (p->armor[i][PC_ARMOR_STAIN]) seen->dye++;
                p->armor[i][PC_ARMOR_STAIN] = 0;  // (the dye: not drawn here)
            }
        return true;
    }
    if (magic == COOP_NAME_MAGIC && n == (int)sizeof(CoopNamePacket)) {
        CoopNamePacket *p = (CoopNamePacket *)w;
        unsigned hp = p->pad2 & 0xffffu, revive = (p->pad2 >> 16) & 0xffu, opt2 = p->pad2 >> 24;
        // (the PC's coop_name_packet_ok: respawn, share_opts, revive's two bytes; a look in a tint is any index 0..15)
        if (hp > PC_ENEMY_HP_MAX + 1 || revive > PC_REVIVE_MODES || p->pad[0] > PC_RESPAWN_MODES || (p->pad[1] & ~PC_SHARE_OPT_MASK) ||
            (opt2 & ~PC_HOST_OPT2_MASK) || ((opt2 & PC_HOST_OPT2_ARENA_MASK) >> PC_HOST_OPT2_ARENA_SHIFT) > PC_ARENA_LEVELS)
            return false;
        if (hp > 1 || revive > 1 || p->pad[0] || p->pad[1] || opt2) seen->settings++;
        if (host_settings && hp && (int)hp - 1 != pc_host_hp) {
            pc_host_hp = (int)hp - 1;
            if (pc_host_hp > 0) LOG("[coop] PC host: enemy life +%d%% per extra player\n", pc_host_hp);
        }
        if (host_settings && revive && (int)revive - 1 != pc_host_revive) {
            pc_host_revive = (int)revive - 1;
            if (pc_host_revive > 0) LOG("[coop] PC host: when a player dies = %d (0 off, 1 revive window, 2 shared fate, 3 solo window) - downed / revive is not supported on this device\n", pc_host_revive);
        }
        // (the host's death mode, respawn, shared progression / inventory, voice range, rest mode and options 2: not ours;
        // our own name packet check wants these bytes 0. Its enemy life stays where ours has it too: take_names)
        p->pad2 = host_settings ? hp : 0, p->pad[0] = p->pad[1] = 0;
        for (int i = 0; i < p->count && i < COOP_MAX_PLAYERS; i++) {
            if (p->e[i].tint >> PC_LOOK_SHIFT) seen->looks++;  // (a look: only the PC's overlay draws it)
            p->e[i].tint &= 0x0fu;
        }
        return true;
    }
    return true;
}
// Arrows (COOP_EV_ARROW_FLY, 40 B): the PC's coop_arrow_fly_ok wants pad[0] == 0, where our byte 10 is the STOP reason
// (STUCK / HIT): it is zeroed. A SHOT of an id already sent is our drift correction; the PC would make a second arrow of it,
// so it is not sent. (The PC's STOP carries no reason: what comes in has stop 0, "gone", as before.)
#define PC_ARROW_IDS 64
typedef struct {
    uint32_t id;
    int origin;
} PcArrowId;
static struct {
    PcArrowId arrows[PC_ARROW_IDS];
    unsigned next;
} pc_arrows[COOP_MAX_PLAYERS];
static bool pc_arrow_out(int link, int origin, const void **data, int *len, uint8_t *pad) {
    if (*len != (int)sizeof(CoopArrowFly)) return true;
    CoopArrowFly a;
    memcpy(&a, *data, sizeof a);
    int slot = -1;
    for (int i = 0; i < PC_ARROW_IDS; i++)
        if (pc_arrows[link].arrows[i].id == a.id && pc_arrows[link].arrows[i].origin == origin) slot = i;
    if (a.flags == COOP_ARROW_FLY_SHOT) {
        if (slot >= 0) return false;
        pc_arrows[link].arrows[pc_arrows[link].next++ % PC_ARROW_IDS] = (PcArrowId){a.id, origin};
    } else if (slot >= 0) pc_arrows[link].arrows[slot].id = 0;
    a.stop = 0;
    memcpy(pad, &a, sizeof a);
    *data = pad;
    return true;
}
// An event we queue for a PC: false: do not send it (the caller reports success: nothing to retry). Drops get the PC's
// speed field, zero. A shared chest's rupees / small keys (EV_ITEM "CurrentRupee" / "SmallKey") only to a PC whose version
// knows them (127 / 128; one not heard yet counts as too old): an older one would put an item of that name in the pouch.
static bool pc_event_out(int link, int origin, uint16_t type, const void **data, int *len, uint8_t *pad) {
    if (type == COOP_EV_ARROW_FLY) return pc_arrow_out(link, origin, data, len, pad);
    if (type == COOP_EV_ITEM && *len == (int)sizeof(CoopEvItem)) {
        const CoopEvItem *it = (const CoopEvItem *)*data;
        uint8_t v = pc_only ? pc_only : pc_ver[host_mode ? link : 0];
        if (!strncmp(it->name, COOP_ITEM_RUPEES, sizeof it->name) && v < COOP_VERSION_PC_RUPEES) return pc_seen[link].old_items++, false;
        if (!strncmp(it->name, COOP_ITEM_SMALLKEY, sizeof it->name) && v < COOP_VERSION_PC_SMALLKEY) return pc_seen[link].old_items++, false;
    }
    if (type == 39 && *len == (int)sizeof(CoopThrowFly)) return false;  // (ours; the PC's 39 is a 16-byte revive)
    if (type == COOP_EV_DROP && *len == (int)sizeof(CoopDrop)) {
        CoopDrop o;
        PcDrop d;
        memcpy(&o, *data, sizeof o);
        memset(&d, 0, sizeof d);  // (rot all 0: orientation unknown; vel, angvel 0: none)
        d.id = o.id, d.area = o.area, d.life = o.life, d.flags = o.flags;
        memcpy(d.pos, o.pos, sizeof d.pos);
        memcpy(d.name, o.name, sizeof d.name);
        memcpy(pad, &d, sizeof d);
        *data = pad, *len = PC_DROP_BYTES;
    }
    return true;
}
// The PC's coop_drop_ok (0.3.5) for what is not checked on our form of the drop: the orientation, speed, spin, pad2
static bool pc_drop_ok(const PcDrop *d) {
    float qlen = 0;
    for (int i = 0; i < 4; i++) {
        if (!isfinite(d->rot[i]) || fabsf(d->rot[i]) > 1.01f) return false;
        qlen += d->rot[i] * d->rot[i];
    }
    if (qlen > 1e-6f && (qlen < 0.9f || qlen > 1.1f)) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(d->vel[i]) || fabsf(d->vel[i]) > 60 || d->angvel[i] < -32512 || d->angvel[i] > 32512) return false;
    return !d->pad2;
}
// An event from a PC (our copy): false: ignored (acknowledged, not acted on)
static bool pc_event_in(int link, CoopEvent *e) {
    uint16_t type = e->type & 0xff;
    if (type == 39) return pc_seen[link].revive_events++, false;  // (COOP_EV_REVIVE: a downed / revive game we do not have)
    if (type >= PC_EV_SHAREDINV && type <= PC_EV_KOROK) return pc_seen[link].ignored_events++, false;  // (40..43: see above)
    // (47 ENEMY_WEAPON, 55 ENEMY_WEAPON_REST: ours too, the same layout: taken as they are)
    if (type == COOP_EV_ENEMY_WEAPON || type == COOP_EV_ENEMY_WEAPON_REST) return true;
    if (type >= PC_EV_NEW_FIRST && type <= PC_EV_NEW_LAST) return pc_seen[link].ignored_events++, false;  // (44..59: 0.4 .. 0.7.9)
    if (type == COOP_EV_FIRE && e->len == sizeof(CoopFire)) {  // (112: the blue flame of the Hateno lanterns)
        CoopFire f;
        memcpy(&f, e->data, sizeof f);
        if (f.flags & ~COOP_FIRE_BLUE) return false;
        if (f.flags) pc_seen[link].blue_fire++;
    }
    if (type == COOP_EV_DROP && e->len == PC_DROP_BYTES) {
        PcDrop d;
        memcpy(&d, e->data, sizeof d);
        if (d.flags & (PC_DROP_F_TREE | PC_DROP_F_LIVE)) pc_seen[link].tree_drops++;
        if (d.flags & PC_DROP_F_LIVE) return false;  // (124: fruit still on its tree there: the tree here keeps its own)
        d.flags &= (uint8_t)~PC_DROP_F_TREE;        // (124: fruit fallen from a tree: an item like any other here)
        if (!pc_drop_ok(&d)) return false;
        CoopDrop o;
        memset(&o, 0, sizeof o);
        o.id = d.id, o.area = d.area, o.life = d.life, o.flags = d.flags;
        memcpy(o.pos, d.pos, sizeof o.pos);
        memcpy(o.name, d.name, sizeof o.name);
        memcpy(o.pad, d.pad, sizeof o.pad);
        if (d.rot[0] || d.rot[1] || d.rot[2] || d.rot[3]) {  // (our yaw: degrees about up, from the quaternion's matrix terms)
            float x = d.rot[0], y = d.rot[1], z = d.rot[2], w = d.rot[3];
            o.yaw = atan2f(2.0f * (x * z + w * y), 1.0f - 2.0f * (x * x + y * y)) * 180.0f / 3.14159265f;
            if (!isfinite(o.yaw)) o.yaw = 0;
        }
        if (!coop_drop_ok(&o)) return false;
        memset(e->data, 0, sizeof e->data);
        memcpy(e->data, &o, sizeof o);
        e->len = (uint16_t)sizeof(CoopDrop);
        pc_seen[link].drops++;
    }
    return true;
}

// (protocol 56) What we know of each other player, by player id: their newest state packet and what came with it,
// their AS tree and ragdoll pose. The partner's view is views[partner_pid] (the old single "remote").
typedef struct {
    CoopState st;
    CoopBomb bombs[COOP_BOMBS];
    CoopShotView shots[COOP_SHOT_VIEWS];
    CoopHorse horse;
    uint64_t at_ns;  // when the newest state packet arrived (0: none yet)
    uint32_t seq;
    CoopAsTree astree;
    uint32_t astree_seq;
    uint64_t astree_ns;  // 0: none
    CoopPose pose;
    uint32_t pose_seq;
    uint64_t pose_ns;    // 0: none
} PlayerView;
static PlayerView views[COOP_MAX_PLAYERS];
static int my_id = -1;        // host: 0 (coop_net_init); guest: as the host says (your_id)
static int partner_pid = -1;  // the world partner's id: host: its partner guest; guest: 0 while the host says so
static bool guest_partner = true;  // guest: the host's role bit (an extra guest has no world partner)
static bool guest_world_all;       // (58) guest: the host shares the world with every guest (COOP_ROLE_WORLD)
// (58) SAVAGEWIND_COOP_MULTIWORLD=0: the world is shared with the partner only (the phase-1 extras). The host's
// setting decides for everyone; a guest with it off still keeps its world to itself.
static bool multiworld_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_MULTIWORLD") && !strcmp(getenv("SAVAGEWIND_COOP_MULTIWORLD"), "0"));
    return on;
}
static uint8_t players_mask;       // guest: the ids the host says are connected
// host: each guest's connection, by its id (the partner's too: conn[partner_pid] mirrors peer / peer_session)
static struct {
    bool used, pc;
    struct sockaddr_in addr;
    uint64_t session, last_ns, restarted_ns;
} conn[COOP_MAX_PLAYERS];

static bool same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b);
static int connection_at(const struct sockaddr_in *addr) {
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)
        if (conn[g].used && same_addr(&conn[g].addr, addr)) return g;
    return -1;
}
static bool destination_pc(const struct sockaddr_in *to) {
    if (pc_mode) return true;
    int g = host_mode ? connection_at(to) : -1;
    return g > 0 && conn[g].pc;
}
// The version byte a datagram to this PC carries: the one it speaks; a host: else the last any PC spoke, else 129; a guest
// whose PC host has not answered yet: 129 .. 125 in turn, until the host answers in one of them.
static uint8_t pc_version_to(const struct sockaddr_in *to) {
    if (pc_only) return pc_only;
    int g = host_mode ? connection_at(to) : 0;
    if (g >= 0 && pc_ver[g]) return pc_ver[g];
    if (host_mode) return pc_ver_last ? pc_ver_last : COOP_VERSION_PC;
    static unsigned turn;
    return (uint8_t)(COOP_VERSION_PC - turn++ % (COOP_VERSION_PC - COOP_VERSION_PC_OLD + 1));
}
// Optional room status, sent only in 103. Older builds ignore its magic.
#define COOP_ROOM_STATUS_MAGIC 0x4d525753u  // SWRM
typedef struct {
    uint32_t magic;
    uint8_t version, mixed, pad[2];
    uint64_t session, echo, seq;
} CoopRoomStatus;
static bool guest_mixed;
static uint64_t guest_room_status_seq;
static bool world_locked_by_pc(uint64_t now);
static int view_pid = -1;  // (game thread) coop_net_view

// (62) names and ping (lock held): by player id; name_t / name_t_at: the newest t_ns heard from that player (a guest:
// [0] = the host's) and when, echoed back so the sender can time the round trip
static char names[COOP_MAX_PLAYERS][COOP_NAME_LEN];
static int pings[COOP_MAX_PLAYERS] = {-1, -1, -1, -1, -1, -1, -1, -1};
static uint64_t name_t[COOP_MAX_PLAYERS], name_t_at[COOP_MAX_PLAYERS], name_changed_ns[COOP_MAX_PLAYERS];
static char local_name[COOP_NAME_LEN];
static uint8_t tints[COOP_MAX_PLAYERS], local_tint;  // (65) tunic colours by player id, ours
static void view_reset(int pid) {
    if (pid < 0 || pid >= COOP_MAX_PLAYERS) return;
    memset(&views[pid], 0, sizeof views[pid]);
    names[pid][0] = 0, tints[pid] = 0, pings[pid] = -1, name_t[pid] = name_t_at[pid] = name_changed_ns[pid] = 0;
}
// (lock held) The view the partner calls read now: coop_net_view's player, else the partner's (NULL: none).
static PlayerView *view_cur(void) {
    int pid = view_pid >= 0 ? view_pid : partner_pid;
    return pid >= 0 && pid < COOP_MAX_PLAYERS ? &views[pid] : NULL;
}
static double age_of(uint64_t at_ns) { return (plat_now_ns() - at_ns) / 1e9; }

void coop_net_view(int pid) { view_pid = pid >= 0 ? pid : -1; }  // (>= COOP_MAX_PLAYERS: nobody)
int coop_net_my_id(void) {
    pthread_mutex_lock(&lock);
    int id = my_id;
    pthread_mutex_unlock(&lock);
    return id;
}
int coop_net_partner_id(void) {
    pthread_mutex_lock(&lock);
    int id = partner_pid;
    pthread_mutex_unlock(&lock);
    return id;
}
uint32_t coop_net_players(double max_age_s) {
    uint32_t m = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < COOP_MAX_PLAYERS; i++)
        if (i != my_id && views[i].at_ns && age_of(views[i].at_ns) <= max_age_s) m |= 1u << i;
    pthread_mutex_unlock(&lock);
    return m;
}

void coop_net_set_local(const CoopState *s) {
    pthread_mutex_lock(&lock);
    local = *s;
    pthread_mutex_unlock(&lock);
}

static CoopBomb local_bombs[COOP_BOMBS];  // (protocol 33)
void coop_net_set_bombs(const CoopBomb *b, int n) {
    pthread_mutex_lock(&lock);
    memset(local_bombs, 0, sizeof local_bombs);
    for (int i = 0; i < n && i < COOP_BOMBS; i++)
        if (coop_bomb_ok(&b[i])) local_bombs[i] = b[i];
    pthread_mutex_unlock(&lock);
}
bool coop_net_remote_bombs(CoopBomb out[COOP_BOMBS], double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->at_ns != 0;
    if (ok) {
        memcpy(out, v->bombs, sizeof v->bombs);
        if (age_s) *age_s = age_of(v->at_ns);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

static CoopShotView local_shots[COOP_SHOT_VIEWS];  // (protocol 52)
void coop_net_set_shot_views(const CoopShotView *v, int n) {
    pthread_mutex_lock(&lock);
    memset(local_shots, 0, sizeof local_shots);
    for (int i = 0; i < n && i < COOP_SHOT_VIEWS; i++)
        if (coop_shot_view_ok(&v[i])) local_shots[i] = v[i];
    pthread_mutex_unlock(&lock);
}
bool coop_net_remote_shot_views(CoopShotView out[COOP_SHOT_VIEWS], double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->at_ns != 0;
    if (ok) {
        memcpy(out, v->shots, sizeof v->shots);
        if (age_s) *age_s = age_of(v->at_ns);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

static CoopHorse local_horse;  // (39, coop-polish)
void coop_net_set_horse(const CoopHorse *h) {
    pthread_mutex_lock(&lock);
    if (h && coop_horse_ok(h)) local_horse = *h;
    else memset(&local_horse, 0, sizeof local_horse);
    pthread_mutex_unlock(&lock);
}
bool coop_net_remote_horse(CoopHorse *out, double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->at_ns != 0;
    if (ok) {
        *out = v->horse;
        if (age_s) *age_s = age_of(v->at_ns);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool coop_net_get_remote(CoopState *out, double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->at_ns != 0;
    if (ok) {
        *out = v->st;
        if (age_s) *age_s = age_of(v->at_ns);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool coop_net_get_host(CoopState *out, double *age_s, uint64_t *session) {
    pthread_mutex_lock(&lock);
    bool ok = !host_mode && views[0].at_ns;
    if (ok) {
        *out = views[0].st;
        *age_s = age_of(views[0].at_ns);
        *session = peer_session;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void coop_net_stats(uint32_t *s, uint32_t *r, bool *peer_known) {
    pthread_mutex_lock(&lock);
    *s = sent, *r = received, *peer_known = have_peer;
    pthread_mutex_unlock(&lock);
}

bool coop_net_on(void) { return running && !refuse_pending; }

static CoopEnemyDamage local_enemies[COOP_ENEMY_LOCAL_MAX];  // (n6: the host's list may be longer than a packet)
static uint16_t enemy_generation;
static int local_enemy_count, local_enemy_fixed;
// (lock held) our list in the order this packet takes it: the fixed ones, then the others from where the last one stopped
static int enemy_view(CoopEnemyDamage *v, unsigned turn) {
    int n = local_enemy_count, keep = local_enemy_fixed < n ? local_enemy_fixed : n;
    if (n <= COOP_ENEMY_MAX || keep == n) {
        memcpy(v, local_enemies, sizeof *v * (size_t)n);
        return n;
    }
    if (keep > COOP_ENEMY_MAX - COOP_ENEMY_TURNS) keep = COOP_ENEMY_MAX - COOP_ENEMY_TURNS;
    int rest = n - keep, from = (int)(turn * (unsigned)(COOP_ENEMY_MAX - keep) % (unsigned)rest);
    memcpy(v, local_enemies, sizeof *v * (size_t)keep);
    for (int i = 0; i < rest; i++) v[keep + i] = local_enemies[keep + (from + i) % rest];
    return n;
}
static float local_hour = -1, remote_hour = -1;  // hour of day (enemy packet), -1: unknown
static uint64_t remote_hour_ns;
static CoopSpawnName local_names[COOP_SPAWN_NAMES];
#define REMOTE_NAMES 128
static CoopSpawnName remote_names[REMOTE_NAMES];
static int remote_name_next;  // (ring: the oldest name is replaced)

// (58) The world data of one link: a guest: wl[0] = the host; the host: wl[g] = guest g (every guest that shares the
// world: the partner, and with SAVAGEWIND_COOP_MULTIWORLD every guest). Its enemy entries and the reliable events
// to / from it. (Before 58 there was one of each: the partner's.)
typedef struct {
    CoopEnemyDamage en[REMOTE_ENEMIES];  // (full: the longest-unheard entry is replaced)
    uint32_t pos_seq[REMOTE_ENEMIES];    // packet seq of each position (newest wins)
    uint64_t pos_at[REMOTE_ENEMIES];     // when it arrived (0: never)
    uint64_t heard[REMOTE_ENEMIES];      // when the link last sent this enemy at all
    uint32_t flags_seq[REMOTE_ENEMIES];  // packet seq of the flags kept in en[].flags
    int n;
    CoopEvent out[EVENT_QUEUE];  // unacknowledged, oldest first
    int out_count;
    uint32_t out_next_id;        // restarts at 1 for every new session of the link
    uint32_t in_last;            // the last event id taken in order from the link
    uint64_t ack_until_ns;       // keep sending event packets (with our ack) until then
} WorldLink;
static WorldLink wl[COOP_MAX_PLAYERS];
// Reliable events received in order, not yet taken by the game thread (from every link; type's high byte = origin).
static CoopEvent in_events[EVENT_QUEUE];
static int in_count;
static uint32_t relay_dropped;  // (58, host) relayed events another guest's full queue could not take

static void ol_reset(int L);
static void link_reset(int L) {  // (lock held) a new session of the link: its world data starts again
    if (L < 0 || L >= COOP_MAX_PLAYERS) return;
    WorldLink *w = &wl[L];
    w->n = 0, w->out_count = 0, w->out_next_id = 1, w->in_last = 0, w->ack_until_ns = 0;
    ol_reset(L);
}
// host (lock held): does guest g share the world with us?
static bool link_world(int g) {
    return g > 0 && g < COOP_MAX_PLAYERS && conn[g].used && conn[g].session && (g == partner_pid || multiworld_on());
}
// (lock held) the links that hold world data now
static bool link_on(int L) {
    if (!host_mode) return L == 0 && guest_partner;
    return link_world(L);
}

// (58) Which events stay between the host and one guest (the partner) instead of going to every player: a hit on the
// other player's avatar (it names the receiver's own Link), and (only without MULTIWORLD, 59) the shared physics
// objects' events. Everything else is a world event: the host relays it to every other guest, whose
// game checks it like one of the host's (distance to its own Link, area...).
#define EV_NUM_OBJ 8  // (runtime/coop/objects.inc EV_OBJ)
static bool ev_pairwise(uint16_t type, const uint8_t *data, int len) {
    if (type == COOP_EV_WILD_POLL || type == COOP_EV_WILD_ROSTER) return true;
    if (type == COOP_EV_DISH || type == COOP_EV_DISH_RESULT) return true;
    if (type == COOP_EV_SHRINE_RIDE || type == COOP_EV_SHRINE_DOOR) return true;
    if ((type & 0xff) == EV_NUM_OBJ) return !multiworld_on();  // (59: objects shared with every world player)
    if ((type & 0xff) == COOP_EV_AREAFX) return !(len >= 1 && data[0] == COOP_AREAFX_BOMB);
    return false;
}
// (lock held) queue an event on one link; origin: who it comes from (0: us / the host)
static bool link_push(int L, uint16_t type, const void *data, int len, int origin) {
    WorldLink *w = &wl[L];
    if (w->out_count >= EVENT_QUEUE) return false;
    uint8_t converted[COOP_EVENT_DATA];
    // Filter before assigning a reliable sequence number, so the receiver never waits for a skipped event.
    if ((pc_mode || (host_mode && conn[L].pc)) && !pc_event_out(L, origin, type, &data, &len, converted))
        return true;
    if (!w->out_next_id) w->out_next_id = 1;
    CoopEvent *e = &w->out[w->out_count++];
    memset(e, 0, sizeof *e);
    e->id = w->out_next_id++, e->type = (uint16_t)((type & 0xff) | (origin << 8)), e->len = (uint16_t)len;
    memcpy(e->data, data, (size_t)len);
    return true;
}

static bool lightning_payload_ok(const void *data, int len) {
    CoopLightning e;
    if (len != sizeof e) return false;
    memcpy(&e, data, sizeof e);
    return coop_lightning_ok(&e);
}

_Static_assert(sizeof(CoopShrineRide) == 16 && sizeof(CoopShrineDoor) == 16 && 16 <= COOP_EVENT_DATA,
               "co-op shrine event layout");
static bool shrine_pos_ok(const float pos[3]) {
    for (int i = 0; i < 3; i++)
        if (!isfinite(pos[i]) || fabsf(pos[i]) > 10000.0f) return false;
    return true;
}
bool coop_shrine_ride_ok(const CoopShrineRide *ride) {
    return ride->hash && shrine_pos_ok(ride->pos);
}
bool coop_shrine_door_ok(const CoopShrineDoor *door) {
    return (door->dungeon <= COOP_SHRINE_MAX || door->dungeon == COOP_SHRINE_DOOR_SCENE) && shrine_pos_ok(door->pos);
}
static bool shrine_type(uint16_t type) {
    return type == COOP_EV_SHRINE_RIDE || type == COOP_EV_SHRINE_DOOR;
}
static bool shrine_payload_ok(uint16_t type, const void *data, int len) {
    if (type == COOP_EV_SHRINE_RIDE) {
        CoopShrineRide ride;
        if (len != sizeof ride) return false;
        memcpy(&ride, data, sizeof ride);
        return coop_shrine_ride_ok(&ride);
    }
    CoopShrineDoor door;
    if (len != sizeof door) return false;
    memcpy(&door, data, sizeof door);
    return coop_shrine_door_ok(&door);
}

_Static_assert(sizeof(CoopDishOffer) == 96 && sizeof(CoopDishResult) == 32 &&
               sizeof(CoopDishOffer) <= COOP_EVENT_DATA, "co-op dish wire layout");

bool coop_dish_offer_ok(const CoopDishOffer *offer) {
    const CoopDish *dish = &offer->dish;
    const char *end = memchr(dish->name, 0, sizeof dish->name);
    if (!offer->from || offer->from == offer->to || !offer->id || !offer->area || offer->pad[0] || offer->pad[1] ||
        offer->from_pid >= COOP_MAX_PLAYERS || offer->to_pid >= COOP_MAX_PLAYERS || offer->from_pid == offer->to_pid ||
        !end || end == dish->name + 10 || strncmp(dish->name, "Item_Cook_", 10)) return false;
    for (const char *p = dish->name + 10; p < end; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '_')) return false;
    }
    return dish->hearts >= 0 && dish->hearts <= 120 &&
           dish->seconds >= 0 && dish->seconds <= 1800 &&
           dish->price >= 0 && dish->price <= 99999 &&
           dish->effect >= -1 && dish->effect <= 32 &&
           isfinite(dish->level) && dish->level >= 0 && dish->level <= 120 && dish->level == truncf(dish->level);
}

bool coop_dish_result_ok(const CoopDishResult *result) {
    return result->from && result->to && result->from != result->to && result->id &&
           result->accepted <= 1 && !result->pad[0] && !result->pad[1] && result->from_pid < COOP_MAX_PLAYERS &&
           result->to_pid < COOP_MAX_PLAYERS && result->from_pid != result->to_pid;
}

static bool dish_type(uint16_t type) {
    return type == COOP_EV_DISH || type == COOP_EV_DISH_RESULT;
}

// (DISHINV, lock held) Player pid's session as we know it: the host knows every guest's; a guest only the host's
// (0 for another guest). 0 too while there is no world link to pid.
static bool dish_link(int pid) {
    if (pid < 0 || pid >= COOP_MAX_PLAYERS || pid == my_id || my_id < 0 || !local_session) return false;
    if (host_mode) return pid > 0 && link_world(pid) && (pid != partner_pid || (have_peer && peer_session));
    return have_peer && peer_session && guest_partner && (pid == 0 || guest_world_all);
}
static uint64_t dish_session_of(int pid) {
    if (!dish_link(pid)) return 0;
    return host_mode ? conn[pid].session : pid == 0 ? peer_session : 0;
}
bool coop_net_dish_session(int pid, uint64_t *ours, uint64_t *theirs) {
    pthread_mutex_lock(&lock);
    bool ok = dish_link(pid);
    *ours = local_session, *theirs = dish_session_of(pid);
    pthread_mutex_unlock(&lock);
    return ok;
}
static bool dish_parse(uint16_t type, const void *data, int len, CoopDishOffer *o, CoopDishResult *r) {
    if (type == COOP_EV_DISH) {
        if (len != sizeof *o) return false;
        memcpy(o, data, sizeof *o);
        return coop_dish_offer_ok(o);
    }
    if (len != sizeof *r) return false;
    memcpy(r, data, sizeof *r);
    return coop_dish_result_ok(r);
}
// (lock held) Ours to send to player pid: from us (session and id), to pid (its session where we know it; a guest's
// offer to another guest has to = 0).
static bool dish_send_ok(int pid, uint16_t type, const void *data, int len) {
    CoopDishOffer o;
    CoopDishResult r;
    if (!dish_link(pid) || !dish_parse(type, data, len, &o, &r)) return false;
    uint64_t them = dish_session_of(pid);
    if (type == COOP_EV_DISH)
        return o.from == local_session && o.from_pid == my_id && o.to_pid == pid && (them ? o.to == them : !o.to);
    return r.from == local_session && r.from_pid == my_id && r.to_pid == pid && (!them || r.to == them);
}
// (host, lock held) Guest L's dish event for guest target: from L (its session) to target; an offer gets target's
// session filled in (data is changed), a result must already name it.
static bool dish_relay_ok(int L, int target, uint16_t type, uint8_t *data, int len) {
    CoopDishOffer o;
    CoopDishResult r;
    if (target <= 0 || target >= COOP_MAX_PLAYERS || target == L || !dish_link(target) || !link_world(L) ||
        !dish_parse(type, data, len, &o, &r)) return false;
    uint64_t them = conn[target].session;
    if (type == COOP_EV_DISH) {
        if (o.from != conn[L].session || o.from_pid != L || o.to_pid != target || (o.to && o.to != them)) return false;
        o.to = them;
        memcpy(data, &o, sizeof o);
        return true;
    }
    return r.from == conn[L].session && r.from_pid == L && r.to_pid == target && r.to == them;
}
// (lock held) A dish event for us from player origin (host: guest origin's session; a guest: the host's session when
// the host sent it, else the host checked the sender when it passed it on).
static bool dish_recv_ok(int origin, uint16_t type, const void *data, int len) {
    CoopDishOffer o;
    CoopDishResult r;
    if (origin < 0 || origin >= COOP_MAX_PLAYERS || origin == my_id || !dish_link(origin) ||
        !dish_parse(type, data, len, &o, &r)) return false;
    uint64_t from_s = host_mode ? conn[origin].session : origin == 0 ? peer_session : 0;
    uint64_t from = type == COOP_EV_DISH ? o.from : r.from, to = type == COOP_EV_DISH ? o.to : r.to;
    int from_pid = type == COOP_EV_DISH ? o.from_pid : r.from_pid, to_pid = type == COOP_EV_DISH ? o.to_pid : r.to_pid;
    return to == local_session && to_pid == my_id && from_pid == origin && (!from_s || from == from_s);
}

bool coop_net_send_event(uint16_t type, const void *data, int len) {
    if (len < 0 || len > COOP_EVENT_DATA || type > 0xff) return false;
    if (dish_type(type) || shrine_type(type)) return false;  // addressed to one player
    pthread_mutex_lock(&lock);
    bool ok = false;
    if (type == COOP_EV_LIGHTNING && !lightning_payload_ok(data, len)) {
        pthread_mutex_unlock(&lock);
        return false;
    }
    if (!host_mode) {
        ok = have_peer && peer_session && guest_partner && link_push(0, type, data, len, 0);
    } else {
        bool pair = ev_pairwise(type, data, len);
        for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
            if (!link_world(g) || (pair && g != partner_pid)) continue;
            if (g == partner_pid && !(have_peer && peer_session)) continue;
            if (link_push(g, type, data, len, 0)) ok = true;
        }
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

// (60) An event for one player only: pid 0 = the host, else that guest. The host queues it on that guest's link; a
// guest sends it to the host with the target in the type's high byte (0: the host itself), and the host passes it on
// to that guest with our id as origin (take_events). Only to a player whose world is shared with ours.
bool coop_net_send_event_to(int pid, uint16_t type, const void *data, int len) {
    if (len < 0 || len > COOP_EVENT_DATA || type > 0xff || pid < 0 || pid >= COOP_MAX_PLAYERS) return false;
    pthread_mutex_lock(&lock);
    if ((type == COOP_EV_LIGHTNING && !lightning_payload_ok(data, len)) ||
        (shrine_type(type) && !shrine_payload_ok(type, data, len)) ||
        (dish_type(type) && !dish_send_ok(pid, type, data, len))) {
        pthread_mutex_unlock(&lock);
        return false;
    }
    bool ok = false;
    if (!host_mode) {
        ok = pid != my_id && have_peer && peer_session && guest_partner && link_push(0, type, data, len, pid);
    } else if (pid > 0 && link_world(pid) && (pid != partner_pid || (have_peer && peer_session))) {
        ok = link_push(pid, type, data, len, 0);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool coop_net_next_event_from(uint16_t *type, void *data, int *len, int *origin) {
    pthread_mutex_lock(&lock);
    bool ok = in_count > 0;
    if (ok) {
        *type = in_events[0].type & 0xff, *len = in_events[0].len;
        if (origin) *origin = in_events[0].type >> 8;
        memcpy(data, in_events[0].data, COOP_EVENT_DATA);
        memmove(in_events, in_events + 1, sizeof *in_events * (size_t)--in_count);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
bool coop_net_next_event(uint16_t *type, void *data, int *len) { return coop_net_next_event_from(type, data, len, NULL); }

// (lock held) Link L's ack drops our delivered events; its events are taken in order (a gap waits for the resend).
// Host: an event from guest L is ours to apply (origin L) and, unless pairwise, goes on to every other world guest.
static void take_events(int L, const CoopEventPacket *p) {
    WorldLink *w = &wl[L];
    int drop = 0;
    while (drop < w->out_count && (int32_t)(p->ack - w->out[drop].id) >= 0) drop++;
    if (drop) memmove(w->out, w->out + drop, sizeof *w->out * (size_t)(w->out_count -= drop));
    static int evlog = -1;
    if (evlog < 0) evlog = getenv("LARECOMP_COOP_EVLOG") && *getenv("LARECOMP_COOP_EVLOG") != '0';
    for (int i = 0; i < p->count && i < EVENTS_PER_PACKET; i++) {
        const CoopEvent *e = &p->e[i];
        if (evlog && e->id != w->in_last + 1 && e->id > w->in_last)
            LOG("[coop] events: link %d: id %u skipped, expected %u (type %u, len %u)\n", L, e->id, w->in_last + 1,
                e->type & 0xff, e->len);
        if (e->id != w->in_last + 1 || e->len > COOP_EVENT_DATA) continue;  // (old resend, or a gap)
        if (evlog) LOG("[coop] events: link %d: id %u type %u len %u taken\n", L, e->id, e->type & 0xff, e->len);
        if (in_count == EVENT_QUEUE) break;                                 // (full: not acknowledged, comes again)
        int waiting = 0;  // (one player's events never fill the queue for the others)
        for (int k = 0; k < in_count; k++) waiting += in_events[k].type >> 8 == (host_mode ? L : e->type >> 8);
        if (waiting >= EVENT_QUEUE / 2) break;
        w->in_last = e->id;
        CoopEvent pcev;  // (PC mode: the event in our form)
        if (pc_mode || (host_mode && conn[L].pc)) {
            pcev = *e;
            if (!pc_event_in(L, &pcev)) continue;  // (acknowledged above, not acted on)
            e = &pcev;
        }
        uint16_t type = e->type & 0xff;
        int target = host_mode ? e->type >> 8 : 0;  // (60) a guest's event for another player only: passed on
        const uint8_t *payload = e->data;
        uint8_t stamped[COOP_EVENT_DATA];  // (DISHINV) a dish offer passed on, the receiver's session filled in
        if (dish_type(type)) {
            if (target) {
                memcpy(stamped, e->data, COOP_EVENT_DATA);
                if (!dish_relay_ok(L, target, type, stamped, e->len)) continue;
                payload = stamped;
            } else if (!dish_recv_ok(host_mode ? L : e->type >> 8, type, e->data, e->len)) continue;
        }
        if (type == COOP_EV_LIGHTNING && !lightning_payload_ok(e->data, e->len))
            continue;
        if (shrine_type(type) && !shrine_payload_ok(type, e->data, e->len)) continue;
        if (target) {
            if (in_count == EVENT_QUEUE) break;  // (keeps the order with the events below: comes again)
            w->in_last = e->id;
            if (target < COOP_MAX_PLAYERS && target != L && link_world(target) && !link_push(target, type, payload, e->len, L) &&
                !(relay_dropped++ % 64))
                LOG("[coop] player %d's event queue is full: an event of player %d for it not passed on (%u so far)\n",
                    target, L, relay_dropped);
            continue;
        }
        int origin = host_mode ? L : e->type >> 8;  // (a guest: the host names the player it relays)
        if (origin >= COOP_MAX_PLAYERS || (!host_mode && origin == my_id && my_id > 0)) continue;
        if (host_mode && L != partner_pid && type == EV_NUM_OBJ && !multiworld_on()) continue;  // (objects: the partner's only)
        in_events[in_count] = *e;
        in_events[in_count++].type = (uint16_t)(type | (origin << 8));
        if (host_mode && !ev_pairwise(type, e->data, e->len))
            for (int g = 1; g < COOP_MAX_PLAYERS; g++)
                if (g != L && link_world(g) && !link_push(g, type, e->data, e->len, L) && !(relay_dropped++ % 64))
                    LOG("[coop] player %d's event queue is full: an event of player %d not passed on (%u so far)\n", g, L,
                        relay_dropped);
    }
    if (p->count) w->ack_until_ns = plat_now_ns() + 2000000000ull;  // (answer with our ack for a while)
}

void coop_net_set_spawn_names(const CoopSpawnName *n, int count) {
    pthread_mutex_lock(&lock);
    memset(local_names, 0, sizeof local_names);
    for (int i = 0; i < count && i < COOP_SPAWN_NAMES; i++) local_names[i] = n[i];
    pthread_mutex_unlock(&lock);
}

// Actor names: "Enemy_" (or, protocol 55, "Animal_": SPAWNANIMALS) and the actor-name alphabet, terminated within
// the field. (Probe 2026-11-16: animal names were dropped here, so no run-time animal copy was ever made.)
static bool spawn_name_ok(const char *s) {
    if (strncmp(s, "Enemy_", 6) && strncmp(s, "Animal_", 7)) return false;
    for (int i = 0; i < COOP_SPAWN_NAME_LEN; i++) {
        char ch = s[i];
        if (!ch) return i > 6;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false;
}

bool coop_net_remote_spawn_name(uint32_t id, char *out, size_t cap) {
    bool ok = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < REMOTE_NAMES && !ok; i++)
        if (remote_names[i].id == id) snprintf(out, cap, "%s", remote_names[i].name), ok = true;
    pthread_mutex_unlock(&lock);
    return ok;
}

// (lock held)
static void take_remote_names(const CoopEnemyPacket *p) {
    for (int i = 0; i < COOP_SPAWN_NAMES; i++) {
        const CoopSpawnName *n = &p->names[i];
        if (!(n->id & 0x80000000u) || !spawn_name_ok(n->name)) continue;
        int k = 0;
        while (k < REMOTE_NAMES && remote_names[k].id != n->id) k++;
        if (k < REMOTE_NAMES) continue;
        remote_names[remote_name_next] = *n;
        remote_name_next = (remote_name_next + 1) % REMOTE_NAMES;
    }
}

void coop_net_set_hour(float hour) {
    pthread_mutex_lock(&lock);
    local_hour = hour;
    pthread_mutex_unlock(&lock);
}

bool coop_net_remote_hour(float *hour, double *age_s) {
    pthread_mutex_lock(&lock);
    bool ok = remote_hour >= 0 && remote_hour_ns;
    if (ok) *hour = remote_hour, *age_s = (plat_now_ns() - remote_hour_ns) / 1e9;
    pthread_mutex_unlock(&lock);
    return ok;
}

void coop_net_set_enemies_turns(const CoopEnemyDamage *e, int n, int fixed) {
    if (n < 0) n = 0;
    if (n > COOP_ENEMY_LOCAL_MAX) n = COOP_ENEMY_LOCAL_MAX;
    if (fixed < 0) fixed = 0;
    if (fixed > n) fixed = n;
    pthread_mutex_lock(&lock);
    memcpy(local_enemies, e, sizeof *e * (size_t)n);
    local_enemy_count = n, local_enemy_fixed = fixed;
    pthread_mutex_unlock(&lock);
}
void coop_net_set_enemies(const CoopEnemyDamage *e, int n) { coop_net_set_enemies_turns(e, n, n); }

bool coop_net_is_host(void) { return running && host_mode; }

// ---- shared physics objects
// (59) One table per link: a guest: [0] = what the host sends (its own objects and every other player's, merged: one
// entry per object, the winning claim, `pid` = its owner); the host: [g] = guest g's own objects (pid = g). Before 59
// there was one table, the partner's.
static CoopObject local_objects[COOP_OBJ_MAX];
static int local_object_count;
typedef struct {
    CoopObject o[REMOTE_OBJECTS];
    uint32_t seq[REMOTE_OBJECTS];
    uint64_t at[REMOTE_OBJECTS];  // when it arrived (0: never)
    int n;
} ObjLink;
static ObjLink ol[COOP_MAX_PLAYERS];
static void ol_reset(int L) {
    if (L >= 0 && L < COOP_MAX_PLAYERS) ol[L].n = 0;
}
#define OBJ_FRESH_NS 1500000000ull  // an entry this old still counts as the owner's (runtime/coop objects OBJ_STALE_S)
#define OBJ_RELAY_NS 1000000000ull  // (host) another guest's entry is passed on while it is this fresh
void coop_net_set_objects(const CoopObject *o, int n) {
    if (n < 0) n = 0;
    if (n > COOP_OBJ_MAX) n = COOP_OBJ_MAX;
    pthread_mutex_lock(&lock);
    memcpy(local_objects, o, sizeof *o * (size_t)n);
    for (int i = 0; i < n; i++) local_objects[i].pid = (uint8_t)(my_id > 0 ? my_id : 0);
    local_object_count = n;
    pthread_mutex_unlock(&lock);
}
bool coop_object_ok(const CoopObject *o) {
    for (int k = 0; k < 3; k++)
        if (!isfinite(o->pos[k]) || fabsf(o->pos[k]) > 100000 || !isfinite(o->vel[k]) || fabsf(o->vel[k]) > 1000) return false;
    if (o->flags & COOP_OBJ_RAIL) {  // (94) a rail lift: rot = {start, dest, dir 0/1, wait or -1}, not a quaternion
        for (int k = 0; k < 4; k++)
            if (!isfinite(o->rot[k]) || fabsf(o->rot[k]) > 100000) return false;
        return o->rot[2] >= 0 && o->rot[2] <= 1 && o->hash != 0 && o->pid < COOP_MAX_PLAYERS;
    }
    float norm2 = 0;
    for (int k = 0; k < 4; k++) {
        if (!isfinite(o->rot[k]) || fabsf(o->rot[k]) > 1.01f) return false;
        norm2 += o->rot[k] * o->rot[k];
    }
    return norm2 >= 0.5f && norm2 <= 1.5f && o->hash != 0 && o->pid < COOP_MAX_PLAYERS;
}
// (lock held) Link L's object datagram. Host: the entries are guest L's own (pid = L, whatever it says). Guest: the
// host's merged view; an entry naming us as its owner is dropped (ours is ours).
static void take_remote_objects(int L, const CoopObjPacket *p) {
    ObjLink *t = &ol[L];
    for (int i = 0; i < p->count && i < COOP_OBJ_MAX; i++) {
        CoopObject o = p->o[i];
        if (host_mode) o.pid = (uint8_t)L;
        if (!coop_object_ok(&o) || (!host_mode && my_id > 0 && o.pid == my_id)) continue;
        if (host_mode && (o.flags & COOP_OBJ_RAIL)) continue;  // (the lifts are the host's)
        if (!(o.flags & COOP_OBJ_RAIL)) {
            float norm2 = 0;
            for (int k = 0; k < 4; k++) norm2 += o.rot[k] * o.rot[k];
            float inv_norm = 1 / sqrtf(norm2);
            for (int k = 0; k < 4; k++) o.rot[k] *= inv_norm;
        }
        int k = 0;
        while (k < t->n && t->o[k].hash != o.hash) k++;
        if (k == t->n) {
            if (t->n == REMOTE_OBJECTS) {  // full: replace the one not heard of for the longest
                k = 0;
                for (int j = 1; j < t->n; j++)
                    if (t->at[j] < t->at[k]) k = j;
            } else {
                t->n++;
            }
            t->at[k] = 0;
        }
        if (t->at[k] && (int32_t)(p->seq - t->seq[k]) <= 0) continue;  // (an older packet)
        t->o[k] = o;
        t->o[k].flags &= COOP_OBJ_OWNED | COOP_OBJ_CARRIED | COOP_OBJ_STASIS | COOP_OBJ_RAIL;
        t->seq[k] = p->seq, t->at[k] = plat_now_ns();
    }
}
// Does claim a beat claim b? A newer generation wins; a tie: the lower player id (the host, 0, first).
static bool obj_claim_beats(const CoopObject *a, const CoopObject *b) {
    int16_t d = (int16_t)(a->gen - b->gen);
    return d > 0 || (d == 0 && a->pid < b->pid);
}
// (lock held) The winning entry for an object among the links that hold world data (a guest: the host's; the host:
// every world guest's), with our own objects too when `with_local`. Entries younger than `fresh_ns` compete; with
// none, `stale_ok` gives the newest older one. at: when it arrived (local: now). False: nobody sent it.
static bool obj_pick(uint32_t hash, bool with_local, uint64_t fresh_ns, bool stale_ok, uint64_t now, CoopObject *out,
                     uint64_t *at) {
    bool have = false, have_stale = false;
    CoopObject best, stale;
    uint64_t best_at = 0, stale_at = 0;
    if (with_local)
        for (int i = 0; i < local_object_count; i++)
            if (local_objects[i].hash == hash) best = local_objects[i], best.pid = (uint8_t)(my_id > 0 ? my_id : 0), best_at = now, have = true;
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (!link_on(L)) continue;
        const ObjLink *t = &ol[L];
        for (int k = 0; k < t->n; k++) {
            if (t->o[k].hash != hash || !t->at[k]) continue;
            if (now - t->at[k] <= fresh_ns) {
                if (!have || obj_claim_beats(&t->o[k], &best)) best = t->o[k], best_at = t->at[k], have = true;
            } else if (!have_stale || t->at[k] > stale_at) {
                stale = t->o[k], stale_at = t->at[k], have_stale = true;
            }
            break;
        }
    }
    if (have) { *out = best, *at = best_at; return true; }
    if (stale_ok && have_stale) { *out = stale, *at = stale_at; return true; }
    return false;
}
bool coop_net_remote_object(uint32_t hash, CoopObject *out, double *age_s) {
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns(), at = 0;
    bool ok = obj_pick(hash, false, OBJ_FRESH_NS, true, now, out, &at);
    if (ok) *age_s = (double)(now - at) / 1e9;
    pthread_mutex_unlock(&lock);
    return ok;
}
int coop_net_remote_objects(CoopObject *out, int max, double max_age_s) {
    int n = 0;
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns(), win = (uint64_t)(max_age_s * 1e9), at;
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (!link_on(L)) continue;
        for (int k = 0; k < ol[L].n && n < max; k++) {
            if (!ol[L].at[k] || now - ol[L].at[k] > win) continue;
            int j = 0;
            while (j < n && out[j].hash != ol[L].o[k].hash) j++;
            if (j < n) continue;
            if (obj_pick(ol[L].o[k].hash, false, win, false, now, &out[n], &at)) n++;
        }
    }
    pthread_mutex_unlock(&lock);
    return n;
}
// (59, host, lock held) The objects guest G gets: ours and every other world guest's fresh entries, one per object:
// the winning claim (obj_claim_beats). An object whose winning claim is G's own is left out (G owns it). Returns the
// count (at most max; ours first, then the others' from a turning start, so more than fit all come in turns).
static int build_objects_for(int G, CoopObject *out, int max, uint64_t now) {
    int n = 0;
    uint64_t at;
    for (int i = 0; i < local_object_count && n < max; i++) {
        CoopObject w;
        if (!obj_pick(local_objects[i].hash, true, OBJ_RELAY_NS, false, now, &w, &at) || w.pid == G) continue;
        out[n++] = w;
    }
    static unsigned turn;
    turn++;
    for (int L = 1; L < COOP_MAX_PLAYERS && n < max; L++) {
        if (L == G || !link_world(L) || !ol[L].n) continue;
        const ObjLink *t = &ol[L];
        for (int c = 0; c < t->n && n < max; c++) {
            int k = (int)((c + turn) % (unsigned)t->n);
            if (!t->at[k] || now - t->at[k] > OBJ_RELAY_NS || !(t->o[k].flags & COOP_OBJ_OWNED)) continue;
            int j = 0;
            while (j < n && out[j].hash != t->o[k].hash) j++;
            if (j < n) continue;
            CoopObject w;
            if (!obj_pick(t->o[k].hash, true, OBJ_RELAY_NS, false, now, &w, &at) || w.pid == G) continue;
            out[n++] = w;
        }
    }
    return n;
}

// ---- (protocol 29) tree mode
static CoopAsTree local_astree;  // (the other players': PlayerView.astree)
static bool local_astree_set;
// (ASFLUSH, Savage Wind Co-op 0.6.4: a sheathe from the fighting stance looked off on the partner: the player's sheathe starts
// in 2.0 while 1.1 stops a frame or two later, and the avatar got the two a 50 ms packet apart.) A change of a layer's AS or
// restart counter sends the state at once (at most once per ~15 ms) as a light send (state, tree, pose), not at the next 20 Hz
// tick. Same datagrams, no protocol change. SAVAGEWIND_COOP_ASFLUSH=0: off.
// The net thread polls every 4 ms only for 2 s after a tree change (fighting, moving), its usual 50 ms otherwise (idle).
static volatile bool astree_urgent;
static volatile uint64_t astree_changed_ns;
static int astree_flush_on = -1;
static bool send_light;  // (net thread) an ASFLUSH send: only the state, the tree and the pose
static bool astree_flush(void) {
    if (astree_flush_on < 0)
        astree_flush_on = !(getenv("SAVAGEWIND_COOP_ASFLUSH") && getenv("SAVAGEWIND_COOP_ASFLUSH")[0] == '0');
    return astree_flush_on;
}
void coop_net_set_astree(const CoopAsTree *t) {
    bool flush_on = astree_flush();
    pthread_mutex_lock(&lock);
    if (flush_on && local_astree_set && (memcmp(local_astree.as, t->as, sizeof t->as) || memcmp(local_astree.seq, t->seq, sizeof t->seq)))
        astree_urgent = true, astree_changed_ns = plat_now_ns();
    local_astree = *t;
    local_astree_set = true;
    pthread_mutex_unlock(&lock);
}
bool coop_net_remote_astree(CoopAsTree *out, double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->astree_ns != 0;
    if (ok) *out = v->astree, *age_s = age_of(v->astree_ns);
    pthread_mutex_unlock(&lock);
    return ok;
}
// ---- (protocol 80) fauna snapshot: host -> each world guest (its own set: the animals near it), each set sent once
static CoopFauna local_fauna[COOP_MAX_PLAYERS], remote_fauna;
static bool local_fauna_pending[COOP_MAX_PLAYERS];
static uint32_t local_fauna_seq[COOP_MAX_PLAYERS], remote_fauna_seq;
static uint64_t remote_fauna_ns, remote_fauna_session;
void coop_net_set_fauna_for(int pid, const CoopFauna *f) {
    if (pid < 1 || pid >= COOP_MAX_PLAYERS) return;
    pthread_mutex_lock(&lock);
    local_fauna[pid] = *f;
    local_fauna_pending[pid] = true;
    pthread_mutex_unlock(&lock);
}
void coop_net_set_fauna(const CoopFauna *f) {
    pthread_mutex_lock(&lock);
    int pid = partner_pid;
    pthread_mutex_unlock(&lock);
    coop_net_set_fauna_for(pid, f);
}
bool coop_net_remote_fauna(CoopFauna *out, double *age_s, uint32_t *seq) {
    pthread_mutex_lock(&lock);
    bool ok = !host_mode && remote_fauna_ns && remote_fauna_session == peer_session && peer_session;
    if (ok) *out = remote_fauna, *age_s = age_of(remote_fauna_ns), *seq = remote_fauna_seq;
    pthread_mutex_unlock(&lock);
    return ok;
}
// ---- (protocol 48) ragdoll pose
static CoopPose local_pose;  // (the other players': PlayerView.pose)
static bool local_pose_set;
void coop_net_set_pose(const CoopPose *p) {
    pthread_mutex_lock(&lock);
    if (p) local_pose = *p;
    local_pose_set = p != NULL;
    pthread_mutex_unlock(&lock);
}
bool coop_net_remote_pose(CoopPose *out, double *age_s) {
    pthread_mutex_lock(&lock);
    PlayerView *v = view_cur();
    bool ok = v && v->pose_ns != 0;
    if (ok) *out = v->pose, *age_s = age_of(v->pose_ns);
    pthread_mutex_unlock(&lock);
    return ok;
}
bool coop_pose_ok(const CoopPose *p) {
    if ((p->flags & ~COOP_POSE_ACTIVE) || p->count != COOP_POSE_BONES || p->pad || p->pad2 || (p->mask >> COOP_POSE_BONES)) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(p->root[i]) || fabsf(p->root[i]) > 20) return false;
    for (int b = 0; b < COOP_POSE_BONES; b++) {
        float l = 0;
        for (int k = 0; k < 4; k++) l += ((float)p->q[b][k] / 32767.0f) * ((float)p->q[b][k] / 32767.0f);
        if (p->mask >> b & 1 ? l < 0.8f * 0.8f || l > 1.2f * 1.2f : l != 0) return false;
    }
    return true;
}
bool coop_beast_rot_ok(const CoopBeastRot *e) {
    return e->hash && e->area && isfinite(e->angle) && fabsf(e->angle) <= 6.3f;
}
bool coop_gyro_ok(const CoopGyro *e) {
    if (!e->hash || !e->area || (e->flags & ~COOP_GYRO_DRIVING) || e->pad) return false;
    for (int r = 0; r < 3; r++) {
        float l = 0;
        for (int k = 0; k < 3; k++) {
            float v = e->rot[3 * r + k];
            if (!isfinite(v) || fabsf(v) > 1.01f) return false;
            l += v * v;
        }
        if (l < 0.9f || l > 1.1f) return false;
    }
    return true;
}
bool coop_tree_ok(const CoopTree *e) {
    if (!e->hash || !e->area || e->instant > 1 || e->pad[0] || e->pad[1] || e->pad[2]) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->dir[k]) || fabsf(e->dir[k]) > 1.01f) return false;
    return true;
}
bool coop_tree_hit_ok(const CoopTreeHit *e) {
    return e->hash && e->area && e->life > 0 && e->life <= COOP_TREE_LIFE_MAX &&
           isfinite(e->from[0]) && fabsf(e->from[0]) <= 100000.0f &&
           isfinite(e->from[1]) && fabsf(e->from[1]) <= 100000.0f;
}
_Static_assert(sizeof(CoopArrowFly) == 40 && sizeof(CoopArrowFly) <= COOP_EVENT_DATA, "co-op arrow fly layout (74)");
bool coop_arrow_fly_ok(const CoopArrowFly *e) {
    if (!e->id || !e->area || e->kind >= COOP_ARROW_TYPES || e->stop >= COOP_ARROW_STOPS || e->pad) return false;
    if (e->flags != COOP_ARROW_FLY_SHOT && e->flags != COOP_ARROW_FLY_STOP) return false;
    if (e->stop && e->flags != COOP_ARROW_FLY_STOP) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    if (e->flags == COOP_ARROW_FLY_STOP) {
        for (int k = 0; k < 3; k++)
            if (e->vel[k] != 0.0f) return false;
        return e->gravity == 0.0f;
    }
    float v2 = 0;
    for (int k = 0; k < 3; k++) {
        if (!isfinite(e->vel[k]) || fabsf(e->vel[k]) > 300.0f) return false;
        v2 += e->vel[k] * e->vel[k];
    }
    return v2 > 1.0f && isfinite(e->gravity) && e->gravity >= -50.0f && e->gravity <= 0.0f;
}
_Static_assert(sizeof(CoopThrowFly) == 92 && sizeof(CoopThrowFly) <= COOP_EVENT_DATA, "co-op throw fly layout (102)");
// (WEAPONSYNC / EWLOOSE: the PC's validations, Savage Wind Co-op 0.6.3.2 coop_net.c)
static bool eweapon_name_ok(const char *name, size_t cap, bool empty_ok) {
    size_t n = strnlen(name, cap);
    if (n >= cap || (!n && !empty_ok)) return false;
    if (n && (n <= 7 || strncmp(name, "Weapon_", 7))) return false;
    for (size_t i = 7; i < n; i++) {
        char ch = name[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    for (size_t i = n; i < cap; i++)
        if (name[i]) return false;
    return true;
}
_Static_assert(sizeof(CoopEnemyWeapon) == 44 && sizeof(CoopEnemyWeapon) <= COOP_EVENT_DATA, "co-op enemy weapon (PC 116)");
bool coop_enemy_weapon_ok(const CoopEnemyWeapon *e) {
    if (!e->hash || e->slot >= 2 || e->pad[0] || e->pad[1] || e->pad[2]) return false;
    if (!e->name[0] && e->taken) return false;
    return eweapon_name_ok(e->name, sizeof e->name, true);
}
_Static_assert(sizeof(CoopEnemyWeaponRest) == 68 && sizeof(CoopEnemyWeaponRest) <= COOP_EVENT_DATA,
               "co-op enemy weapon rest (PC 126)");
bool coop_enemy_weapon_rest_ok(const CoopEnemyWeaponRest *e) {
    if (!e->hash || e->slot != 0 || e->held > 1 || e->pad[0] || e->pad[1]) return false;
    if (!eweapon_name_ok(e->name, sizeof e->name, false)) return false;
    float q2 = 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(e->pos[i]) || fabsf(e->pos[i]) >= 100000.0f || (e->held && e->pos[i] != 0)) return false;
    for (int i = 0; i < 4; i++) {
        if (!isfinite(e->rot[i]) || (e->held && e->rot[i] != 0)) return false;
        q2 += e->rot[i] * e->rot[i];
    }
    return e->held || (q2 >= 0.81f && q2 <= 1.21f);
}
bool coop_throw_fly_ok(const CoopThrowFly *e) {
    bool weapon = e->what == COOP_THROW_WEAPON, stop = e->op == COOP_THROW_STOP;
    if (!e->id || !e->area || (!weapon && e->what != COOP_THROW_BEAM) || weapon != ((e->id & COOP_DROP_ID) != 0)) return false;
    if (e->op < COOP_THROW_SHOT || e->op > COOP_THROW_STOP || e->stop >= COOP_THROW_STOPS || (e->stop && !stop) || e->pad) return false;
    float qn = 0;
    for (int k = 0; k < 3; k++) {
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
        if (!isfinite(e->vel[k]) || fabsf(e->vel[k]) > 200.0f || !isfinite(e->spin[k]) || fabsf(e->spin[k]) > 100.0f) return false;
        if (stop && (e->vel[k] != 0.0f || e->spin[k] != 0.0f)) return false;
    }
    if (!isfinite(e->gravity) || e->gravity < -50.0f || e->gravity > 0.0f || (stop && e->gravity != 0.0f)) return false;
    for (int k = 0; k < 4; k++) qn += (float)e->q[k] * (float)e->q[k] / (32767.0f * 32767.0f);
    if (qn < 0.9f || qn > 1.1f) return false;
    if (!weapon || e->op != COOP_THROW_SHOT) {
        for (unsigned i = 0; i < sizeof e->name; i++)
            if (e->name[i]) return false;
        return true;
    }
    const char *end = memchr(e->name, 0, sizeof e->name);
    return end && end - e->name > 7 && !strncmp(e->name, "Weapon_", 7) && weapon_name_ok(e->name);
}
bool coop_trunk_ok(const CoopTrunk *e) {
    if (!e->hash || !e->area || !e->gen || (e->flags & ~(COOP_TRUNK_REST | COOP_TRUNK_GONE)) || e->pad) return false;
    if (e->flags & COOP_TRUNK_GONE) return true;  // (gone: no pose needed)
    float qn = 0;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f || !isfinite(e->vel[k]) || fabsf(e->vel[k]) > 50.0f)
            return false;
    for (int k = 0; k < 4; k++) {
        if (!isfinite(e->rot[k])) return false;
        qn += e->rot[k] * e->rot[k];
    }
    return qn > 0.9f && qn < 1.1f;
}
_Static_assert(sizeof(CoopWildRoster) == 116 && sizeof(CoopWildRoster) <= COOP_EVENT_DATA, "wildlife roster wire size");
_Static_assert(sizeof(CoopWildPoll) == 28, "wildlife poll wire size");
_Static_assert(sizeof(CoopWildReady) == offsetof(CoopWildRoster, center), "wildlife acknowledgement prefix");
const char *coop_wild_name(uint32_t species) {
    static const char *const names[] = {NULL,
        "Animal_Insect_A", "Animal_Insect_AA", "Animal_Insect_AB", "Animal_Insect_B",
        "Animal_Insect_C", "Animal_Insect_E", "Animal_Insect_EP", "Animal_Insect_F",
        "Animal_Insect_G", "Animal_Insect_H", "Animal_Insect_I", "Animal_Insect_K",
        "Animal_Insect_KimoP", "Animal_Insect_M", "Animal_Insect_N", "Animal_Insect_O",
        "Animal_Insect_P", "Animal_Insect_Q", "Animal_Insect_R", "Animal_Insect_S",
        "Animal_Insect_T", "Animal_Insect_X", "Animal_Insect_Z"};
    return species < sizeof names / sizeof *names ? names[species] : NULL;
}
bool coop_wild_poll_ok(const CoopWildPoll *p) {
    if (!p->area || !p->token) return false;
    for (int i = 0; i < COOP_WILD_MAX; i++) {
        if (!p->caught[i]) continue;
        if (!p->previous) return false;
        for (int j = 0; j < i; j++) if (p->caught[i] == p->caught[j]) return false;
    }
    return true;
}
bool coop_wild_roster_ok(const CoopWildRoster *r) {
    if (!r->area || !r->token) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(r->center[k]) || fabsf(r->center[k]) > 100000) return false;
    float last = 0;
    for (int i = 0; i < COOP_WILD_MAX; i++) {
        const CoopWildAnimal *a = &r->animals[i];
        if (!a->id) {
            static const CoopWildAnimal zero;
            if (memcmp(a, &zero, sizeof zero)) return false;
            continue;
        }
        if (!coop_wild_name(a->species) || !isfinite(a->yaw) || fabsf(a->yaw) > 3.142f ||
            (i && !r->animals[i-1].id)) return false;
        for (int j = 0; j < i; j++) if (r->animals[j].id == a->id) return false;
        float d = 0;
        for (int k = 0; k < 3; k++) {
            float delta = a->pos[k] - r->center[k];
            if (!isfinite(delta) || fabsf(a->pos[k]) > 100000) return false;
            d += delta * delta;
        }
        if (d > 24.0f * 24.0f || d < last) return false;
        last = d;
    }
    return true;
}
// (80) Species shared by the fauna snapshot: the 1.9.0 AreaData Bird, Fish and Insect lists (Ecosystem/AreaData.sbyml)
// plus Animal_Insect_Z. Wire indices: append only.
static const char *const fauna_names[] = {NULL,
    "Animal_Crow_A", "Animal_Gull_A", "Animal_Hawk_A", "Animal_Heron_A", "Animal_Heron_B",
    "Animal_LittleBird_A", "Animal_LittleBird_B", "Animal_LittleBird_C", "Animal_LittleBird_D",
    "Animal_LittleBird_E", "Animal_LittleBird_F", "Animal_Pigeon_A", "Animal_Pigeon_B",
    "Animal_Ptarmigan_A", "Animal_Ptarmigan_B", "Animal_WildDuck_A",
    "Animal_Fish_A", "Animal_Fish_B", "Animal_Fish_C", "Animal_Fish_D", "Animal_Fish_E", "Animal_Fish_F",
    "Animal_Fish_G", "Animal_Fish_H", "Animal_Fish_I", "Animal_Fish_J", "Animal_Fish_K", "Animal_Fish_L",
    "Animal_Fish_M", "Animal_Fish_X",
    "Animal_Insect_A", "Animal_Insect_AA", "Animal_Insect_AB", "Animal_Insect_B", "Animal_Insect_C",
    "Animal_Insect_E", "Animal_Insect_EP", "Animal_Insect_F", "Animal_Insect_G", "Animal_Insect_H",
    "Animal_Insect_I", "Animal_Insect_K", "Animal_Insect_KimoP", "Animal_Insect_M", "Animal_Insect_N",
    "Animal_Insect_O", "Animal_Insect_P", "Animal_Insect_Q", "Animal_Insect_R", "Animal_Insect_S",
    "Animal_Insect_T", "Animal_Insect_X", "Animal_Insect_Z"};
#define FAUNA_SPECIES (int)(sizeof fauna_names / sizeof *fauna_names)
const char *coop_fauna_name(uint32_t species) {
    return species < (uint32_t)FAUNA_SPECIES ? fauna_names[species] : NULL;
}
int coop_fauna_species(const char *name) {
    if (!name || strncmp(name, "Animal_", 7)) return 0;
    for (int i = 1; i < FAUNA_SPECIES; i++)
        if (!strcmp(name, fauna_names[i])) return i;
    return 0;
}
bool coop_fauna_ok(const CoopFauna *f) {
    if (!f->area || f->count > COOP_FAUNA_MAX) return false;
    for (int k = 0; k < (int)sizeof f->pad; k++)
        if (f->pad[k]) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(f->center[k]) || fabsf(f->center[k]) > 100000) return false;
    for (int i = 0; i < COOP_FAUNA_MAX; i++) {
        const CoopFaunaAnimal *a = &f->a[i];
        if (i >= f->count) {
            static const CoopFaunaAnimal zero;
            if (memcmp(a, &zero, sizeof zero)) return false;
            continue;
        }
        if (!a->id || !coop_fauna_name(a->species) || (a->flags & ~(COOP_FAUNA_PLACED | COOP_FAUNA_FLED))) return false;
        float d = 0;
        for (int k = 0; k < 3; k++) {
            float delta = a->pos[k] - f->center[k];
            if (!isfinite(a->pos[k]) || fabsf(a->pos[k]) > 100000) return false;
            d += delta * delta;
        }
        if (d > COOP_FAUNA_R * COOP_FAUNA_R) return false;
        for (int j = 0; j < i; j++)
            if (f->a[j].id == a->id && f->a[j].flags == a->flags) return false;
    }
    return true;
}
bool coop_fauna_gone_ok(const CoopFaunaGone *e) {
    if (!e->area || !e->id || !coop_fauna_name(e->species) || (e->flags & ~COOP_FAUNA_PLACED) || e->pad ||
        (e->why != COOP_FAUNA_CAUGHT && e->why != COOP_FAUNA_KILLED)) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000) return false;
    return true;
}
bool coop_fire_ok(const CoopFire *e) {
    if (!e->area || e->on > 1 || (e->flags & ~COOP_FIRE_BLUE) || e->pad[0] || e->pad[1]) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    return true;
}
bool coop_grassfire_ok(const CoopGrassFire *e) {
    if (!e->area) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    return true;
}
_Static_assert(sizeof(CoopLightning) == 24 && sizeof(CoopLightning) <= COOP_EVENT_DATA, "co-op lightning layout (88)");
bool coop_lightning_ok(const CoopLightning *e) {
    if (!e->area || !e->at_ns) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    return true;
}
_Static_assert(sizeof(CoopWaterPuz) == 52 && sizeof(CoopWaterPuz) <= COOP_EVENT_DATA, "co-op waterpuz layout (86)");
bool coop_waterpuz_ok(const CoopWaterPuz *e) {
    if (!e->hash || !e->area || e->kind < COOP_WP_WHEEL || e->kind > COOP_WP_KIND_MAX || (e->flags & ~COOP_WP_FLAGS))
        return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f || !isfinite(e->val[k])) return false;
    for (int k = 0; k < 4; k++)
        if (!isfinite(e->rot[k]) || fabsf(e->rot[k]) > 1.01f) return false;
    if (e->kind == COOP_WP_WHEEL) {
        float qn = 0;
        for (int k = 0; k < 4; k++) qn += e->rot[k] * e->rot[k];
        if (qn < 0.9f || qn > 1.1f) return false;
        for (int k = 0; k < 3; k++)
            if (fabsf(e->val[k]) > 50.0f) return false;
        return true;
    }
    if (e->rot[0] != 0.0f || e->rot[1] != 0.0f || e->rot[2] != 0.0f || e->rot[3] != 1.0f) return false;
    if (e->kind == COOP_WP_WATER) {
        return e->pos[0] == 0.0f && e->pos[2] == 0.0f && fabsf(e->val[0]) <= 100000.0f &&
               e->val[1] >= 0.0f && e->val[1] <= 100.0f && e->val[2] == 0.0f;
    }
    // Timers: COOP_WP_TIMER, COOP_WP_LIMITED, COOP_WP_TIMELAG
    return e->pos[0] == 0.0f && e->pos[1] == 0.0f && e->pos[2] == 0.0f &&
           e->val[0] >= 0.0f && e->val[0] <= 10000.0f &&
           e->val[1] > 0.0f && e->val[1] <= 10000.0f && e->val[2] == 0.0f;
}
_Static_assert(sizeof(CoopBeam) == 40 && sizeof(CoopBeam) <= COOP_EVENT_DATA, "co-op beam layout (90)");
bool coop_beam_ok(const CoopBeam *e) {
    if (!e->area || e->what < COOP_BEAM_SHOT || e->what > COOP_BEAM_AIM_END || e->kind >= COOP_BEAM_KINDS || e->pad ||
        e->target < -1 || e->target >= COOP_MAX_PLAYERS) return false;
    for (int k = 0; k < 3; k++) {
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f || !isfinite(e->aim[k])) return false;
        if (fabsf(e->aim[k]) > (e->target >= 0 ? 20.0f : 100000.0f)) return false;
    }
    if (!isfinite(e->speed)) return false;
    return e->what == COOP_BEAM_SHOT ? e->speed >= 1.0f && e->speed <= 1000.0f : e->speed == 0.0f;
}
_Static_assert(sizeof(CoopMapMark) == 16 && sizeof(CoopMapMark) <= COOP_EVENT_DATA, "co-op map marker layout (95)");
bool coop_mapmark_ok(const CoopMapMark *e) {
    if ((e->what != COOP_MAPMARK_ADD && e->what != COOP_MAPMARK_DEL) || e->pad[0] || e->pad[1]) return false;
    if (!((e->no >= 27 && e->no <= 35) || (e->no >= 37 && e->no <= 41))) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 10000.0f) return false;
    return true;
}
bool coop_critter_ok(const CoopCritter *e) {
    if (!e->hash || !e->area) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    return true;
}
bool coop_chest_shut_ok(const CoopChestShut *e) {
    if (!e->hash || !e->area || e->flags) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 100000.0f) return false;
    return true;
}
bool coop_ice_ok(const CoopIce *e) {
    if (!(e->id & COOP_ICE_ID) || !e->area || e->pad[0] || e->pad[1] || e->pad[2]) return false;
    if (e->kind == COOP_ICE_GONE) return true;  // (the matrix is not used)
    if (e->kind != COOP_ICE_CREATE) return false;
    for (int r = 0; r < 3; r++) {
        float l = 0;
        for (int k = 0; k < 3; k++) {
            float v = e->m[4 * r + k];
            if (!isfinite(v) || fabsf(v) > 1.01f) return false;
            l += v * v;
        }
        if (l < 0.9f || l > 1.1f) return false;
        if (!isfinite(e->m[4 * r + 3]) || fabsf(e->m[4 * r + 3]) > 100000) return false;
    }
    return true;
}
bool coop_areafx_ok(const CoopAreaFx *e) {
    if (e->kind != COOP_AREAFX_ARROW && e->kind != COOP_AREAFX_BOMB && e->kind != COOP_AREAFX_THROW &&
        e->kind != COOP_AREAFX_FOE_ARROW && e->kind != COOP_AREAFX_FOE_SHOT)
        return false;
    bool arrow = e->kind == COOP_AREAFX_ARROW || e->kind == COOP_AREAFX_FOE_ARROW;
    bool shot_bad = (e->flags & COOP_SHOT_CLASS) >= COOP_SHOT_TYPES || (e->flags & ~(COOP_SHOT_CLASS | COOP_SHOT_KNOCK));
    if ((arrow ? e->flags >= COOP_ARROW_TYPES : e->kind == COOP_AREAFX_FOE_SHOT ? shot_bad : e->flags != 0) ||
        e->damage < 0 || e->damage > 400)
        return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(e->pos[i]) || fabsf(e->pos[i]) > 100000 || !isfinite(e->dir[i]) || fabsf(e->dir[i]) > 1.5f) return false;
    return isfinite(e->radius) && e->radius >= 0 && e->radius <= 20;
}
// ---- a weapon's bonus behind its name (ported from SavageWind-Coop's runtime/coop/weaponbonus.inc, MIT: the same bytes).
// Block 1: 0xb0 | n, n x (u16 kind, its bit 15 the yellow one; s32 amount), checksum. Block 2: 0xd0 | m, m x 3-byte durability
// (0xffffff: not known), checksum; the first n of them belong to the bonuses, the others are plain weapons. Both optional.
bool coop_bonus_ok(const CoopBonus *b) {
    return (b->kind & COOP_BONUS_KINDS) && !(b->kind & ~(COOP_BONUS_KINDS | COOP_BONUS_GREAT)) && b->value >= 0 && b->value <= 1000000;
}
static uint8_t bonus_sum(const uint8_t *p, size_t n) {
    uint8_t s = 0x5a;
    while (n--) s = (uint8_t)(s * 31 + *p++);
    return s;
}
int coop_bonus_pack(char *dst, size_t cap, const CoopBonus *all, int count) {
    CoopBonus b[2 * COOP_BONUS_MAX];
    int n = 0, m = 0;
    for (int i = 0; i < count && m < 2 * COOP_BONUS_MAX; i++)
        if (all[i].kind) b[m++] = all[i];
    n = m;
    for (int i = 0; i < count && m < 2 * COOP_BONUS_MAX; i++)
        if (!all[i].kind) b[m++] = all[i];
    size_t at = strnlen(dst, cap) + 1;
    if (at >= cap) return 0;
    memset(dst + at, 0, cap - at);
    int had = n;
    if (n > COOP_BONUS_MAX) n = COOP_BONUS_MAX;
    while (n > 0 && at + 2 + 6 * (size_t)n > cap) n--;
    if (n < had) m = n;  // (bonuses left out: no plain ones either, the order would be lost)
    uint8_t *p = (uint8_t *)dst + at;
    if (n > 0) {
        p[0] = (uint8_t)(0xb0 | n);
        for (int i = 0; i < n; i++) {
            uint16_t k = (uint16_t)((b[i].kind & COOP_BONUS_KINDS) | (b[i].kind >> 31 << 15));
            memcpy(p + 1 + 6 * i, &k, 2);
            memcpy(p + 3 + 6 * i, &b[i].value, 4);
        }
        p[1 + 6 * n] = bonus_sum(p, 1 + 6 * (size_t)n);
        at += 2 + 6 * (size_t)n;
    }
    if (m > COOP_BONUS_MAX) m = COOP_BONUS_MAX;
    while (m > 0 && at + 2 + 3 * (size_t)m > cap) m--;
    bool known = false;
    for (int i = 0; i < m; i++) known |= b[i].life > 0;
    if (!known) return n;
    p = (uint8_t *)dst + at;
    p[0] = (uint8_t)(0xd0 | m);
    for (int i = 0; i < m; i++) {
        uint32_t l = b[i].life > 0 && b[i].life <= COOP_BONUS_LIFE_MAX ? (uint32_t)b[i].life : 0xffffffu;
        p[1 + 3 * i] = (uint8_t)l, p[2 + 3 * i] = (uint8_t)(l >> 8), p[3 + 3 * i] = (uint8_t)(l >> 16);
    }
    p[1 + 3 * m] = bonus_sum(p, 1 + 3 * (size_t)m);
    return n;
}
int coop_bonus_unpack(const char *src, size_t cap, CoopBonus out[COOP_BONUS_MAX]) {
    size_t at = strnlen(src, cap) + 1;
    if (at >= cap || strncmp(src, "Weapon_", 7)) return 0;
    const uint8_t *p = (const uint8_t *)src + at;
    int n = p[0] & 0xf;
    if ((p[0] & 0xf0) == 0xd0) n = 0;  // (plain weapons only)
    else if ((p[0] & 0xf0) != 0xb0 || n < 1 || n > COOP_BONUS_MAX || at + 2 + 6 * (size_t)n > cap) return 0;
    else if (p[1 + 6 * n] != bonus_sum(p, 1 + 6 * (size_t)n)) return 0;
    for (int i = 0; i < n; i++) {
        uint16_t k;
        memcpy(&k, p + 1 + 6 * i, 2);
        memcpy(&out[i].value, p + 3 + 6 * i, 4);
        out[i].kind = (k & 0x7fffu) | ((uint32_t)(k >> 15) << 31);
        out[i].life = 0;
        if (!coop_bonus_ok(&out[i])) return 0;
    }
    if (n) at += 2 + 6 * (size_t)n;
    p = (const uint8_t *)src + at;
    if (at + 2 > cap || (p[0] & 0xf0) != 0xd0) return n;
    int m = p[0] & 0xf;
    if (m < 1 || m > COOP_BONUS_MAX || at + 2 + 3 * (size_t)m > cap || p[1 + 3 * m] != bonus_sum(p, 1 + 3 * (size_t)m)) return n;
    for (int i = 0; i < m; i++) {
        if (i >= n) out[i].kind = 0, out[i].value = 0;
        int32_t l = p[1 + 3 * i] | p[2 + 3 * i] << 8 | p[3 + 3 * i] << 16;
        out[i].life = l > 0 && l <= COOP_BONUS_LIFE_MAX ? l : 0;
    }
    return m > n ? m : n;
}

bool coop_drop_ok(const CoopDrop *d) {
    if (!(d->id & COOP_DROP_ID) || d->life < -1 || d->life > 10000000 || !isfinite(d->yaw) || fabsf(d->yaw) > 720)
        return false;
    if ((d->flags & ~(COOP_DROP_F_MOVING | COOP_DROP_F_UPDATE)) || d->pad[0] || d->pad[1] || d->pad[2]) return false;  // (34)
    for (int i = 0; i < 3; i++)
        if (!isfinite(d->pos[i]) || fabsf(d->pos[i]) > 100000) return false;
    // ((33) also insects / frogs / lizards and Courser Bee Honey: materials without the Item_ prefix)
    if (strncmp(d->name, "Weapon_", 7) && strncmp(d->name, "Item_", 5) && strncmp(d->name, "Obj_", 4) &&
        strncmp(d->name, "Animal_Insect_", 14) && strcmp(d->name, "BeeHome"))
        return false;
    for (int i = 0; i < COOP_DROP_NAME; i++) {
        char ch = d->name[i];
        if (!ch) return i > 0;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false;  // (not terminated)
}
bool coop_drop_gone_ok(const CoopDropGone *g) {
    return (g->id & COOP_DROP_ID) && (g->reason == COOP_DROP_PICKED || g->reason == COOP_DROP_VANISHED) && !g->pad[0] &&
           !g->pad[1] && !g->pad[2];
}
// (89) the Champion bits: the shield count only with COOP_CHAMP_COUNT (1..3), nothing without a valid tree.
bool coop_champ_ok(uint16_t c, uint8_t tree_flags) {
    unsigned n = (c & COOP_CHAMP_COUNT_MASK) >> COOP_CHAMP_COUNT_SHIFT;
    if (!(tree_flags & COOP_ASTREE_VALID)) return !c;
    return (c & COOP_CHAMP_COUNT) ? n >= 1 : !n;
}
bool coop_astree_ok(const CoopAsTree *t) {
    if (t->flags & ~(COOP_ASTREE_VALID | COOP_ASTREE_FX) || t->charge_lv > 2) return false;
    if (!coop_champ_ok(t->champ, t->flags) || t->eat > COOP_EAT_MAX || (t->fx_mask >> COOP_FX_PROPS) || (!(t->flags & COOP_ASTREE_FX) && t->fx_mask)) return false;
    for (int i = 0; i < COOP_FX_PROPS; i++) {
        float f;
        memcpy(&f, &t->fx[i], 4);
        int32_t v = (int32_t)t->fx[i];
        if (!((isfinite(f) && fabsf(f) <= 1000000.0f) || (v >= -100000 && v <= 100000))) return false;
        if (!(t->fx_mask >> i & 1) && t->fx[i]) return false;
    }
    for (int i = 0; i < COOP_ASIN_FLOATS; i++)
        if (!isfinite(t->f[i]) || fabsf(t->f[i]) > 100000) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(t->normal[i]) || fabsf(t->normal[i]) > 2 || !isfinite(t->vel[i]) || fabsf(t->vel[i]) > 20) return false;
    if (t->charge < -1000 || t->charge > 1000 || t->combo < -1000 || t->combo > 1000) return false;
    for (int i = 0; i < COOP_ASIN_STRS; i++)
        if (t->str[i] >= COOP_AS_STRING_COUNT) return false;
    for (int i = 0; i < COOP_AS_SLOTS * COOP_AS_LAYERS; i++)
        if (t->as[i] >= COOP_AS_NAME_COUNT) return false;
    return true;
}

// ---- (58) enemies of every link. The game's calls (coop_net_remote_*) see one merged "other side": damage summed over
// the links, the position / flags of the link that runs the enemy (the owner the host's game set in its own entry,
// else the freshest). The _of calls read one player's link.
static int link_find(const WorldLink *w, uint32_t hash) {
    for (int i = 0; i < w->n; i++)
        if (w->en[i].hash == hash) return i;
    return -1;
}
static int local_owner(uint32_t hash) {  // (lock held) the owner the host's game wrote in its entry (-1: none)
    for (int i = 0; i < local_enemy_count; i++)
        if (local_enemies[i].hash == hash) {
            uint32_t f = local_enemies[i].flags;
            int own = (int)((f & COOP_ENEMY_OWNER_MASK) >> COOP_ENEMY_OWNER_SHIFT);
            return own ? own : (f & COOP_ENEMY_GUEST_RUNS) && !(f & COOP_ENEMY_COPY) ? partner_pid : 0;
        }
    return -1;
}
static int pid_link(int pid) {  // (lock held) the link holding player pid's world data (-1: none)
    if (host_mode) return pid > 0 && link_on(pid) ? pid : -1;
    return pid == 0 && link_on(0) ? 0 : -1;
}
// (lock held) which link answers for this enemy: pos: by its newest position, else by its newest entry
static int link_for(uint32_t hash, bool pos) {
    int own = host_mode ? local_owner(hash) : -1;
    if (own > 0 && link_on(own)) {
        int k = link_find(&wl[own], hash);
        if (k >= 0 && (pos ? wl[own].pos_at[k] : wl[own].heard[k])) return own;
    }
    int best = -1;
    uint64_t t = 0;
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (!link_on(L)) continue;
        int k = link_find(&wl[L], hash);
        uint64_t at = k < 0 ? 0 : pos ? wl[L].pos_at[k] : wl[L].heard[k];
        // (flags: a link that has it loaded comes first, as the partner's did)
        if (!pos && k >= 0 && at && (wl[L].en[k].flags & COOP_ENEMY_LOADED)) at += 1ull << 62;
        if (at > t) t = at, best = L;
    }
    return best;
}
static bool enemy_pos_in(int L, uint32_t hash, float pos[3], float rot[4], double *age_s, char *as, size_t cap) {
    int k = L >= 0 ? link_find(&wl[L], hash) : -1;
    if (k < 0 || !wl[L].pos_at[k]) return false;
    const CoopEnemyDamage *e = &wl[L].en[k];
    memcpy(pos, e->pos, sizeof e->pos);
    memcpy(rot, e->rot, sizeof e->rot);
    *age_s = (plat_now_ns() - wl[L].pos_at[k]) / 1e9;
    if (as && cap) snprintf(as, cap, "%s", e->as);
    return true;
}
static bool enemy_flags_in(int L, uint32_t hash, uint32_t *flags, double *age_s) {
    int k = L >= 0 ? link_find(&wl[L], hash) : -1;
    if (k < 0 || !wl[L].heard[k]) return false;
    *flags = wl[L].en[k].flags;
    *age_s = (plat_now_ns() - wl[L].heard[k]) / 1e9;
    return true;
}
bool coop_net_remote_enemy_pos(uint32_t hash, float pos[3], float rot[4], double *age_s, char *as, size_t cap) {
    pthread_mutex_lock(&lock);
    bool ok = enemy_pos_in(link_for(hash, true), hash, pos, rot, age_s, as, cap);
    pthread_mutex_unlock(&lock);
    return ok;
}
bool coop_net_remote_enemy_flags(uint32_t hash, uint32_t *flags, double *age_s) {
    pthread_mutex_lock(&lock);
    bool ok = enemy_flags_in(link_for(hash, false), hash, flags, age_s);
    pthread_mutex_unlock(&lock);
    return ok;
}
// (lock held) Fresh native statuses from every other world link.
static uint32_t enemy_elem(uint32_t hash, int except, uint64_t now) {
    uint32_t elem = 0;
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (L == except || !link_on(L)) continue;
        int k = link_find(&wl[L], hash);
        if (k >= 0 && wl[L].heard[k] && now - wl[L].heard[k] < COOP_ENEMY_ELEM_FRESH_NS)
            elem |= wl[L].en[k].flags & COOP_ENEMY_ELEM_MASK;
    }
    return elem;
}
uint32_t coop_net_remote_enemy_elem(uint32_t hash) {
    pthread_mutex_lock(&lock);
    uint32_t elem = enemy_elem(hash, -1, plat_now_ns());
    pthread_mutex_unlock(&lock);
    return elem;
}
bool coop_net_enemy_pos_of(int pid, uint32_t hash, float pos[3], float rot[4], double *age_s) {
    pthread_mutex_lock(&lock);
    bool ok = enemy_pos_in(pid_link(pid), hash, pos, rot, age_s, NULL, 0);
    pthread_mutex_unlock(&lock);
    return ok;
}
bool coop_net_enemy_flags_of(int pid, uint32_t hash, uint32_t *flags, double *age_s) {
    pthread_mutex_lock(&lock);
    bool ok = enemy_flags_in(pid_link(pid), hash, flags, age_s);
    pthread_mutex_unlock(&lock);
    return ok;
}
uint32_t coop_net_enemy_damage_of(int pid, uint32_t hash) {
    pthread_mutex_lock(&lock);
    int L = pid_link(pid), k = L >= 0 ? link_find(&wl[L], hash) : -1;
    uint32_t d = k >= 0 ? wl[L].en[k].damage : 0;
    pthread_mutex_unlock(&lock);
    return d;
}

int coop_net_remote_spawned(CoopEnemyDamage *out, double *heard_age_s, int max) {
    int n = 0;
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns();
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (!link_on(L)) continue;
        const WorldLink *w = &wl[L];
        for (int i = 0; i < w->n && n < max; i++)
            if ((w->en[i].flags & COOP_ENEMY_SPAWNED) && w->heard[i]) {
                out[n] = w->en[i];
                heard_age_s[n++] = (now - w->heard[i]) / 1e9;
            }
    }
    pthread_mutex_unlock(&lock);
    return n;
}

// (tools/coop_bot -E) Player pid's enemy entries as heard (newest flags, largest damage, newest position) with how
// long ago each was heard of. Returns count.
int coop_net_enemies_of(int pid, CoopEnemyDamage *out, double *heard_age_s, int max) {
    int n = 0;
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&lock);
    if (pid >= 0 && pid < COOP_MAX_PLAYERS && link_on(pid)) {
        const WorldLink *w = &wl[pid];
        for (int i = 0; i < w->n && n < max; i++)
            if (w->heard[i]) out[n] = w->en[i], heard_age_s[n++] = (now - w->heard[i]) / 1e9;
    }
    pthread_mutex_unlock(&lock);
    return n;
}

// (lock held) the sum of the links' totals, but not link `except`
static uint32_t damage_sum(uint32_t hash, int except) {
    uint64_t d = 0;
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) {
        if (L == except || !link_on(L)) continue;
        int k = link_find(&wl[L], hash);
        if (k >= 0) d += wl[L].en[k].damage;
    }
    return d > 1000000 ? 1000000 : (uint32_t)d;
}
uint32_t coop_net_remote_damage(uint32_t hash) {
    pthread_mutex_lock(&lock);
    uint32_t d = damage_sum(hash, -1);
    pthread_mutex_unlock(&lock);
    return d;
}

static bool finite_pos(const CoopEnemyDamage *e) {
    for (int i = 0; i < 3; i++)
        if (!(e->pos[i] > -100000.0f && e->pos[i] < 100000.0f)) return false;
    for (int i = 0; i < 4; i++)
        if (!(e->rot[i] >= -1.01f && e->rot[i] <= 1.01f)) return false;
    float n2 = 0;  // (a rotation: it goes into the physics body as it is)
    for (int i = 0; i < 4; i++) n2 += e->rot[i] * e->rot[i];
    return n2 > 0.8f && n2 < 1.2f;
}

// (lock held) Link L's totals: keep the largest seen per enemy (totals only grow within a session). Positions: keep
// the newest by packet seq (a reordered older packet must not move the enemy back).
static void take_remote_enemies(int L, const CoopEnemyPacket *p) {
    WorldLink *w = &wl[L];
    for (int i = 0; i < p->count && i < COOP_ENEMY_MAX; i++) {
        uint32_t h = p->e[i].hash, d = p->e[i].damage;
        if (!h || d > 1000000) continue;
        int k = link_find(w, h);
        if (k < 0) {
            if (w->n == REMOTE_ENEMIES) {  // full: replace the one not heard of for the longest
                k = 0;
                for (int j = 1; j < w->n; j++)
                    if (w->heard[j] < w->heard[k]) k = j;
            } else {
                k = w->n++;
            }
            w->en[k] = (CoopEnemyDamage){.hash = h};
            w->pos_seq[k] = 0, w->pos_at[k] = 0, w->heard[k] = 0;
        }
        if (!w->heard[k] || (int32_t)(p->seq - w->flags_seq[k]) >= 0) {  // (newest flags win)
            w->en[k].flags = p->e[i].flags & (COOP_ENEMY_POS | COOP_ENEMY_LOADED | COOP_ENEMY_GUEST_RUNS | COOP_ENEMY_SPAWNED |
                                              COOP_ENEMY_LOOK | COOP_ENEMY_LOOK_PARTNER | COOP_ENEMY_LOOK_BATTLE |
                                              COOP_ENEMY_MTXPOS | COOP_ENEMY_LOOK_PID | COOP_ENEMY_LOOK_PID_MASK |
                                              COOP_ENEMY_HITKIND | COOP_ENEMY_HIT_KIND_MASK | COOP_ENEMY_HIT_POW_MASK);
            if (!(w->en[k].flags & COOP_ENEMY_LOOK)) w->en[k].flags &= ~(COOP_ENEMY_LOOK_PID | COOP_ENEMY_LOOK_PID_MASK);
            if (!(w->en[k].flags & COOP_ENEMY_HITKIND))  // (HITKIND: kind / power only with their flag)
                w->en[k].flags &= ~(COOP_ENEMY_HIT_KIND_MASK | COOP_ENEMY_HIT_POW_MASK);
            // The host can relay another guest's status even when the enemy is unloaded on the host.
            if (!host_mode || (w->en[k].flags & COOP_ENEMY_LOADED)) w->en[k].flags |= p->e[i].flags & COOP_ENEMY_ELEM_MASK;
            w->flags_seq[k] = p->seq;
            w->heard[k] = plat_now_ns();
        }
        if (d > w->en[k].damage) w->en[k].damage = d;
        if ((p->e[i].flags & COOP_ENEMY_POS) && finite_pos(&p->e[i]) &&
            (!w->pos_at[k] || (int32_t)(p->seq - w->pos_seq[k]) > 0)) {
            memcpy(w->en[k].pos, p->e[i].pos, sizeof p->e[i].pos);
            memcpy(w->en[k].rot, p->e[i].rot, sizeof p->e[i].rot);
            memcpy(w->en[k].as, p->e[i].as, sizeof w->en[k].as);
            w->en[k].as[sizeof w->en[k].as - 1] = 0;  // (always terminated)
            w->pos_seq[k] = p->seq, w->pos_at[k] = plat_now_ns();
        }
    }
}

// ---- (58, host) the enemy packet for guest g: our entries, the other guests' damage added, and where another guest
// runs an enemy, that guest's position (g's copy follows it). Then enemies we do not have but other guests do (two
// guests fighting far from us): their owner is the nearest of those guests (RELAY_MARGIN m nearer to take it over,
// at most every RELAY_HOLD_NS), and g's copy follows the owner.
#define RELAY_MARGIN 6.0f
#define RELAY_HOLD_NS 3000000000ull
#define RELAY_FRESH_NS 3000000000ull  // an entry heard this recently counts (the guest has it loaded now)
#define RELAY_POS_NS 1000000000ull    // a position this recent is passed on
static struct { uint32_t hash; int8_t pid; uint64_t since_ns, used_ns; } relay_own[256];
bool coop_net_set_enemy_generation(uint16_t generation) {
    pthread_mutex_lock(&lock);
    bool changed = enemy_generation != generation;
    if (changed) {
        enemy_generation = generation;
        local_enemy_count = 0;
        for (int i = 0; i < COOP_MAX_PLAYERS; i++) wl[i].n = 0;
        memset(relay_own, 0, sizeof relay_own);
    }
    pthread_mutex_unlock(&lock);
    return changed;
}
static float dist2_pos(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}
static bool link_loaded(int L, uint32_t hash, uint64_t now) {
    int k = link_find(&wl[L], hash);
    return k >= 0 && wl[L].heard[k] && now - wl[L].heard[k] < RELAY_FRESH_NS && (wl[L].en[k].flags & COOP_ENEMY_LOADED);
}
// (lock held) give entry o the position of the enemy as link L runs it (false: none fresh)
static bool relay_pos(CoopEnemyDamage *o, int L, uint64_t now) {
    int k = L >= 0 ? link_find(&wl[L], o->hash) : -1;
    o->flags &= ~(COOP_ENEMY_POS | COOP_ENEMY_LOOK | COOP_ENEMY_LOOK_PARTNER | COOP_ENEMY_LOOK_BATTLE | COOP_ENEMY_MTXPOS |
                  COOP_ENEMY_LOOK_PID | COOP_ENEMY_LOOK_PID_MASK);
    if (k < 0 || !wl[L].pos_at[k] || now - wl[L].pos_at[k] > RELAY_POS_NS) return false;
    const CoopEnemyDamage *s = &wl[L].en[k];
    memcpy(o->pos, s->pos, sizeof o->pos);
    memcpy(o->rot, s->rot, sizeof o->rot);
    memcpy(o->as, s->as, sizeof o->as);
    o->flags |= COOP_ENEMY_POS | (s->flags & COOP_ENEMY_MTXPOS);
    // (whom it looks at: only by player id (61), the same for every receiver; the relative LOOK_PARTNER is not passed)
    if ((s->flags & COOP_ENEMY_LOOK) && (s->flags & COOP_ENEMY_LOOK_PID))
        o->flags |= s->flags & (COOP_ENEMY_LOOK | COOP_ENEMY_LOOK_BATTLE | COOP_ENEMY_LOOK_PID | COOP_ENEMY_LOOK_PID_MASK);
    return true;
}
// (lock held) the guest that runs an enemy we do not have (-1: no guest has it loaded)
static int relay_owner(uint32_t hash, uint64_t now) {
    int slot = -1, old = 0;
    for (int i = 0; i < 256; i++) {
        if (relay_own[i].hash == hash && relay_own[i].used_ns) { slot = i; break; }
        if (relay_own[i].used_ns < relay_own[old].used_ns) old = i;
    }
    if (slot < 0) slot = old, relay_own[slot].hash = hash, relay_own[slot].pid = -1, relay_own[slot].since_ns = now;
    relay_own[slot].used_ns = now;
    int cur = relay_own[slot].pid;
    // where it is: the current owner's position, else any guest's
    float at[3];
    bool have_at = false;
    for (int t = -1; t < COOP_MAX_PLAYERS && !have_at; t++) {
        int p = t < 0 ? cur : t;  // (the current owner first)
        int k = p > 0 && link_on(p) ? link_find(&wl[p], hash) : -1;
        if (k >= 0 && wl[p].pos_at[k] && now - wl[p].pos_at[k] < RELAY_FRESH_NS) memcpy(at, wl[p].en[k].pos, 12), have_at = true;
    }
    int best = -1;
    float bd = 1e30f, cd = 1e30f;
    for (int L = 1; L < COOP_MAX_PLAYERS; L++) {
        if (!link_on(L) || !link_loaded(L, hash, now)) continue;
        float d = have_at && views[L].at_ns ? dist2_pos(at, views[L].st.pos) : 1e20f;
        if (d < bd) bd = d, best = L;
        if (L == cur) cd = d;
    }
    bool cur_ok = cur > 0 && link_on(cur) && link_loaded(cur, hash, now);
    int want = cur;
    if (!cur_ok) want = best;
    else if (best != cur && best > 0 && now - relay_own[slot].since_ns > RELAY_HOLD_NS && sqrtf(bd) + RELAY_MARGIN < sqrtf(cd))
        want = best;
    if (want != cur) relay_own[slot].pid = (int8_t)want, relay_own[slot].since_ns = now;
    return want;
}
static int spawn_origin(uint32_t id);
static bool in_packet(const CoopEnemyPacket *q, uint32_t hash) {
    for (int i = 0; i < q->count; i++)
        if (q->e[i].hash == hash) return true;
    return false;
}
// (lock held) host: the enemy entries for guest g (q->count, q->e)
// (n6, ENEMYPICK) Two players: our list's first COOP_ENEMY_MAX entries, as before. With more world guests, the entries
// guest g has loaded (or runs) come first, then the rest: seen in a 3-player test (host with ~25 enemies loaded), an
// Octorok player 1 ran fell out of the host's 16 entries; player 2 then heard nothing of it, took it as "the host does
// not have it" and ran it too (two runners). SAVAGEWIND_COOP_ENEMYPICK=0: the old order.
static bool enemypick_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_ENEMYPICK") && !strcmp(getenv("SAVAGEWIND_COOP_ENEMYPICK"), "0"));
    return on;
}
static bool other_world_guest(int g) {  // (lock held) another world guest than g (and the partner when g is not it)
    for (int L = 1; L < COOP_MAX_PLAYERS; L++)
        if (L != g && link_world(L)) return true;
    return false;
}
static void build_enemies_for(int g, CoopEnemyPacket *q, uint64_t now) {
    q->count = 0;
    bool pick = enemypick_on() && other_world_guest(g);
    static unsigned turn[COOP_MAX_PLAYERS];
    CoopEnemyDamage view[COOP_ENEMY_LOCAL_MAX];
    int n_view = enemy_view(view, turn[g]++);
    int n_local = pick ? n_view : (n_view < COOP_ENEMY_MAX ? n_view : COOP_ENEMY_MAX);
    for (int pass = pick ? 0 : 1; pass < 2; pass++)
    for (int i = 0; i < n_local && q->count < COOP_ENEMY_MAX; i++) {
        CoopEnemyDamage o = view[i];
        if (pick) {  // (pass 0: what g has loaded or runs; pass 1: the rest)
            int ow = (int)((o.flags & COOP_ENEMY_OWNER_MASK) >> COOP_ENEMY_OWNER_SHIFT);
            bool g_has = ow == g || link_loaded(g, o.hash, now);
            if ((pass == 0) != g_has) continue;
        }
        int owner = (int)((o.flags & COOP_ENEMY_OWNER_MASK) >> COOP_ENEMY_OWNER_SHIFT);
        bool copy = (o.flags & COOP_ENEMY_COPY) != 0;
        if (!owner && !copy && (o.flags & COOP_ENEMY_GUEST_RUNS)) owner = partner_pid;  // (no owner named: the partner)
        o.flags &= ~(COOP_ENEMY_OWNER_MASK | COOP_ENEMY_COPY | COOP_ENEMY_GUEST_RUNS);
        uint64_t sum = (uint64_t)o.damage + damage_sum(o.hash, g);
        o.damage = sum > 1000000 ? 1000000 : (uint32_t)sum;
        if (copy) {
            // our copy of a guest's run-time enemy: to that guest as before; to the others as that guest's spawn
            if (owner != g && owner > 0) {
                int k = link_find(&wl[owner], o.hash);
                o.flags |= COOP_ENEMY_SPAWNED;
                if (k < 0 || !(wl[owner].en[k].flags & COOP_ENEMY_LOADED)) o.flags &= ~COOP_ENEMY_LOADED;
                relay_pos(&o, owner, now);
            }
        } else if (owner == g) {
            o.flags |= COOP_ENEMY_GUEST_RUNS;
        } else if (owner > 0) {
            relay_pos(&o, owner, now);  // (another guest runs it: g's copy follows that one)
        } else if (g != partner_pid && (o.flags & COOP_ENEMY_LOOK_PARTNER)) {
            if (o.flags & COOP_ENEMY_LOOK_PID) o.flags &= ~COOP_ENEMY_LOOK_PARTNER;  // (61: the id says who)
            else o.flags &= ~(COOP_ENEMY_LOOK | COOP_ENEMY_LOOK_PARTNER | COOP_ENEMY_LOOK_BATTLE);  // (it looks at our partner)
        }
        o.flags |= enemy_elem(o.hash, g, now);
        q->e[q->count++] = o;
    }
    // Enemies only other guests report: those g has loaded first (whom to follow), then run-time enemies of another
    // guest (g makes a copy), then damage totals.
    for (int pass = 0; pass < 3; pass++)
        for (int L = 1; L < COOP_MAX_PLAYERS && q->count < COOP_ENEMY_MAX; L++) {
            if (L == g || !link_on(L)) continue;
            const WorldLink *w = &wl[L];
            for (int i = 0; i < w->n && q->count < COOP_ENEMY_MAX; i++) {
                const CoopEnemyDamage *s = &w->en[i];
                if (!w->heard[i] || now - w->heard[i] > RELAY_FRESH_NS || in_packet(q, s->hash)) continue;
                bool spawned = (s->flags & COOP_ENEMY_SPAWNED) != 0;
                bool here = link_loaded(g, s->hash, now) && (s->flags & COOP_ENEMY_LOADED);
                if (pass == 0 ? !(here && !spawned) : pass == 1 ? !spawned : !s->damage) continue;
                bool ours = false;  // (in our own list: sent above)
                for (int j = 0; j < local_enemy_count && !ours; j++) ours = local_enemies[j].hash == s->hash;
                if (ours) continue;
                CoopEnemyDamage o = {.hash = s->hash, .damage = damage_sum(s->hash, g)};
                if (spawned) {
                    o.flags = COOP_ENEMY_SPAWNED | (s->flags & COOP_ENEMY_LOADED);
                    relay_pos(&o, L, now);
                } else {
                    int own = relay_owner(s->hash, now);
                    if (own == g) o.flags = COOP_ENEMY_LOADED | COOP_ENEMY_GUEST_RUNS;
                    else if (own > 0) o.flags = COOP_ENEMY_LOADED, relay_pos(&o, own, now);
                }
                o.flags |= enemy_elem(o.hash, g, now);
                q->e[q->count++] = o;
            }
        }
    // run-time enemies' names: every other packet, names of other guests' ones (from the ring) when there are any
    static int name_turn[COOP_MAX_PLAYERS];
    if (q->seq & 1) {
        CoopSpawnName pick[COOP_SPAWN_NAMES];
        int np = 0;
        for (int t = 0; t < REMOTE_NAMES && np < COOP_SPAWN_NAMES; t++) {
            const CoopSpawnName *s = &remote_names[(name_turn[g] + t) % REMOTE_NAMES];
            if (!s->id || spawn_origin(s->id) == g || spawn_origin(s->id) <= 0) continue;
            pick[np++] = *s;
            if (np == COOP_SPAWN_NAMES) name_turn[g] = (name_turn[g] + t + 1) % REMOTE_NAMES;
        }
        if (np) {
            memset(q->names, 0, sizeof q->names);
            memcpy(q->names, pick, sizeof *pick * (size_t)np);
        }
    }
}

// (58) Ids of things made at run time (enemies, drops, ice blocks): bit 31 set by the caller, bit 30 = the host's,
// else bits 26..28 = the guest's player id (two guests' ids never collide); the counter below bit 26.
static int spawn_origin(uint32_t id) {
    if (id & 0x40000000u) return 0;
    int p = (int)((id >> 26) & 7);
    return p ? p : -1;
}
uint32_t coop_net_id_tag(void) {
    pthread_mutex_lock(&lock);
    uint32_t t = host_mode ? 0x40000000u : my_id > 0 ? (uint32_t)my_id << 26 : 0;
    pthread_mutex_unlock(&lock);
    return t;
}
int coop_net_id_origin(uint32_t id) { return spawn_origin(id); }

// (58) The other players whose world is shared with ours, heard of within max_age_s (bit per id).
uint32_t coop_net_world_players(double max_age_s) {
    uint32_t m = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < COOP_MAX_PLAYERS; i++) {
        if (i == my_id || !views[i].at_ns || age_of(views[i].at_ns) > max_age_s) continue;
        bool world = host_mode ? link_world(i) : guest_partner && (i == 0 || guest_world_all);
        if (world) m |= 1u << i;
    }
    pthread_mutex_unlock(&lock);
    return m;
}

// ---- simulated bad network (SAVAGEWIND_COOP_SIM, tests only): received datagrams wait in a small pool until
// their release time; the pool is unordered, so jitter reorders them like a real path does.
static struct { int delay_ms, jitter_ms, loss_pct; bool on; } sim;
#define SIM_SLOTS 256
static struct SimSlot {
    uint64_t release_ns;  // 0: free
    int n;
    struct sockaddr_in from;
    unsigned char wire[MAX_DATAGRAM + 1];  // (the largest datagram kind)
} sim_slot[SIM_SLOTS];
static uint64_t sim_rng = 0x9e3779b97f4a7c15ull;
static uint32_t sim_rand(void) {  // xorshift64*: test traffic only
    sim_rng ^= sim_rng >> 12, sim_rng ^= sim_rng << 25, sim_rng ^= sim_rng >> 27;
    return (uint32_t)((sim_rng * 0x2545f4914f6cdd1dull) >> 32);
}
static uint32_t sim_lost, sim_held;

static void sim_init(void) {
    const char *e = getenv("SAVAGEWIND_COOP_SIM");
    if (!e || !*e) return;
    int v[3] = {0, 0, 0};
    sscanf(e, "%d,%d,%d", &v[0], &v[1], &v[2]);
    sim.delay_ms = v[0] < 0 ? 0 : v[0] > 5000 ? 5000 : v[0];
    sim.jitter_ms = v[1] < 0 ? 0 : v[1] > sim.delay_ms ? sim.delay_ms : v[1];
    sim.loss_pct = v[2] < 0 ? 0 : v[2] > 100 ? 100 : v[2];
    sim.on = sim.delay_ms || sim.loss_pct;
    sim_rng ^= local_session;
    if (sim.on)
        LOG("[coop] simulated network: delay %d +- %d ms, loss %d%% (SAVAGEWIND_COOP_SIM)\n", sim.delay_ms,
            sim.jitter_ms, sim.loss_pct);
}

// Hold a received datagram (or lose it). False when it is to be handled now (simulation off).
static bool sim_hold(const unsigned char *wire, int n, const struct sockaddr_in *from) {
    if (!sim.on) return false;
    if ((int)(sim_rand() % 100) < sim.loss_pct) { sim_lost++; return true; }
    int ms = sim.delay_ms + (sim.jitter_ms ? (int)(sim_rand() % (2u * sim.jitter_ms + 1)) - sim.jitter_ms : 0);
    for (int i = 0; i < SIM_SLOTS; i++) {
        struct SimSlot *s = &sim_slot[i];
        if (s->release_ns) continue;
        s->release_ns = plat_now_ns() + (uint64_t)(ms > 0 ? ms : 0) * 1000000ull + 1;
        s->n = n > (int)sizeof s->wire ? (int)sizeof s->wire : n;
        memcpy(s->wire, wire, (size_t)s->n);
        s->from = *from;
        sim_held++;
        return true;
    }
    sim_lost++;  // pool full: a congested path drops it
    return true;
}

// The earliest release time of a held datagram (0: none).
static uint64_t sim_next(void) {
    uint64_t t = 0;
    for (int i = 0; i < SIM_SLOTS; i++)
        if (sim_slot[i].release_ns && (!t || sim_slot[i].release_ns < t)) t = sim_slot[i].release_ns;
    return t;
}

static void handle_datagram(const unsigned char *wire, int n, struct sockaddr_in from);
static void send_local(uint32_t *seq);
static void send_names(uint64_t now);
static void send_beacon(uint64_t now);
static volatile bool stop_req;  // coop_net_stop: the thread ends at its next turn
static pthread_t net_tid;

static void sim_release(void) {
    if (!sim.on) return;
    uint64_t now = plat_now_ns();
    static uint64_t report_ns;
    if (now > report_ns) {
        if (report_ns) LOG("[coop] simulated network: %u delivered late, %u lost so far\n", sim_held, sim_lost);
        report_ns = now + 10000000000ull;
    }
    for (int i = 0; i < SIM_SLOTS; i++) {
        struct SimSlot *s = &sim_slot[i];
        if (!s->release_ns || s->release_ns > now) continue;
        s->release_ns = 0;
        handle_datagram(s->wire, s->n, s->from);
    }
}

static void xfer_tick(uint64_t now);  // (coop_xfer.inc)
static void xfer_stop(void);
static bool random_bytes(void *out, size_t n);
static bool stun_rx(const unsigned char *w, int n, const struct sockaddr_storage *from);  // (coop_stun.inc)
static bool probe_rx(const unsigned char *w, int m, const struct sockaddr_in *from);
static void inet_tick(uint64_t now);

// A datagram whose tag was right (n bytes on the wire, m without the tag): a probe, or a plain / packed / fragment
// frame that becomes the old plain datagram handle_datagram has always taken.
static void rx_datagram(const unsigned char *wire, int m, int n, struct sockaddr_in from) {
    if (probe_rx(wire, m, &from)) return;
    uint64_t now = plat_now_ns();
    bool packed = wire_is_frame(wire, m);
    static int drop_packed = -1;  // (tests only: this side behaves like a build from before packing, which drops frames)
    if (drop_packed < 0) drop_packed = getenv("SAVAGEWIND_COOP_DROP_PACKED") && !strcmp(getenv("SAVAGEWIND_COOP_DROP_PACKED"), "1");
    if (packed && drop_packed) return;
    wire_form_seen(from.sin_addr.s_addr, from.sin_port, packed, now);
    rx_wire_n = n;
    if (packed) {
        unsigned char plain[MAX_DATAGRAM + 1];
        int r = wire_rx(wire, m, from.sin_addr.s_addr, from.sin_port, now, plain, (int)MAX_DATAGRAM);
        if (r > 0 && !sim_hold(plain, r, &from)) handle_datagram(plain, r, from);
    } else if (!sim_hold(wire, m, &from)) handle_datagram(wire, m, from);
}

#ifdef __ANDROID__
void plat_wifi_lock(bool on) __attribute__((weak));  // runtime/platform/android.c (not in tools/coop_bot)
#endif
static void net_wifi_lock(bool on) {
#ifdef __ANDROID__
    if (plat_wifi_lock) plat_wifi_lock(on);
#else
    (void)on;
#endif
}
static bool sock_wait(CoopSocket s, long ms) {  // (poll: an app with over 1024 descriptors open would overrun an fd_set)
#ifdef _WIN32
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    return select((int)s + 1, &fds, NULL, NULL, &tv) > 0;
#else
    struct pollfd f = {.fd = s, .events = POLLIN};
    return poll(&f, 1, (int)ms) > 0;
#endif
}
#ifdef __ANDROID__
static void voice_tick(uint64_t now);
static bool voice_ticking(void);
#endif
static void tick_player_removals(void);
static void *net_thread(void *arg) {
    (void)arg;
    net_wifi_lock(true);
    uint32_t seq = 0;
    uint64_t next_send = 0;
    while (!stop_req && !refuse_pending) {
        // wait for a packet, at most until the next send (or the next held packet's release)
        uint64_t now = plat_now_ns(), until = next_send, held = sim_next();
        if (held && held < until) until = held;
#ifdef __ANDROID__
        if (voice_ticking() && until > now + 8000000ull) until = now + 8000000ull;
#endif
        long wait_ms = until > now ? (long)((until - now + 999999) / 1000000) : 0;
        if (wait_ms > 4 && astree_flush() && now - astree_changed_ns < 2000000000ull)
            wait_ms = 4;  // (ASFLUSH: notice an urgent tree change within a few ms while the tree is changing)
        if (sock_wait(sock, wait_ms)) {
            // An extra byte distinguishes an oversized UDP datagram on POSIX too.
            unsigned char wire[MAX_DATAGRAM + COOP_TAG + 1];  // (the largest kind + its tag; +1 spots an oversized one)
            struct sockaddr_storage fs;
            socklen_t fl = sizeof fs;
            int n = (int)recvfrom(sock, (char *)wire, sizeof wire, 0, (struct sockaddr *)&fs, &fl);
            if (n > 0 && stun_rx(wire, n, &fs)) {
                // (a STUN answer: looked at before the tag, it has none)
            } else {
            int m = n > 0 ? tag_check(wire, n) : -1;
            if (n > 0 && m < 0) {
                // (protocol 53) not our join code: dropped. An older build (no tag) is still told apart by its
                // protocol number (handle_datagram only logs that and returns); anything else gets one line per 10 s.
                // (The plain magics are looked at here, as before: a packed frame "SWCZ" has no old-build form.)
                code_rejected++;
                uint32_t magic;
                struct sockaddr_in from;
                if (n >= 8 && (memcpy(&magic, wire, 4), magic == COOP_MAGIC || magic == COOP_ENEMY_MAGIC ||
                               magic == COOP_EVENT_MAGIC || magic == COOP_OBJ_MAGIC || magic == COOP_ASTREE_MAGIC ||
                               magic == COOP_POSE_MAGIC) && wire[4] != COOP_VERSION_OWN && wire[4] < 53 &&
                    addr_from_storage(&fs, false, &from))
                    handle_datagram(wire, n, from);
                else {
                    static uint64_t said_ns;
                    uint64_t t = plat_now_ns();
                    if (!said_ns || t - said_ns > 10000000000ull) {
                        said_ns = t;
                        LOG("[coop] ignored messages from %s: not the same join code (both players must type the "
                            "same code, or both none) (%u so far)\n", storage_str(&fs), code_rejected);
                    }
                }
            } else if (n > 0) {
                struct sockaddr_in from;
                if (addr_from_storage(&fs, true, &from)) rx_datagram(wire, m, n, from);
            }
            }
        }
        sim_release();
        tick_player_removals();
        now = plat_now_ns();
        xfer_tick(now);
#ifdef __ANDROID__
        voice_tick(now);
#endif
        static uint64_t last_send;
        bool urgent = astree_urgent && now - last_send > 15000000ull;
        if (now < next_send && !urgent) continue;
        astree_urgent = false;
        last_send = now;
        bool light = urgent && now < next_send;  // (ASFLUSH: between two ticks only the state, the tree and the pose)
        send_light = light;
        if (!light) next_send = now + SEND_INTERVAL_MS * 1000000ull;
        if (!light) inet_tick(now);
        send_local(&seq);
        send_light = false;
        if (!light) {
            send_names(now);
            send_beacon(now);
        }
    }
    net_wifi_lock(false);
    return NULL;
}

// ---- (protocol 56) more than two players (lock held for all of these)
static bool same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}
#define CONN_LIVE_NS 5000000000ull    // a guest heard of within this is connected (the partner: not replaced)
#define CONN_FORGET_NS 30000000000ull // stop sends after 30 s; a silent non-partner's id can then be reused
#define CHALLENGE_BUCKET_NS 2000000000ull

static bool world_locked_by_pc(uint64_t now) {
    if (pc_mode) return true;
    for (int g = 1; host_mode && g < COOP_MAX_PLAYERS; g++)
        if (conn[g].used && conn[g].pc && now - conn[g].last_ns <= CONN_FORGET_NS) return true;
    return false;
}

bool coop_net_world_locked_by_pc(void) {
    pthread_mutex_lock(&lock);
    bool blocked = running && (guest_mixed || world_locked_by_pc(plat_now_ns()));
    pthread_mutex_unlock(&lock);
    return blocked;
}

static bool conn_recent(int g, uint64_t now) {
    return g > 0 && conn[g].used && conn[g].session && now - conn[g].last_ns <= CONN_FORGET_NS;
}

// Stateless challenge, keyed separately from the room code. The address, UDP port and client session
// must match the original request. Accept two time buckets so a reply can cross a bucket boundary.
static uint64_t challenge_cookie(const struct sockaddr_in *from, uint64_t session, uint64_t bucket) {
    // (an IPv6 peer by its real address: its book slot may be another's by the time the cookie comes back)
    uint64_t data[6] = {session, bucket, (uint64_t)from->sin_addr.s_addr << 16 | from->sin_port, 0, 0, 0};
    struct sockaddr_in6 a6;
    if (addr_synth(from)) {
        if (!book_get(from, &a6)) return 0;
        data[2] = (uint64_t)a6.sin6_port, data[5] = a6.sin6_scope_id;
        memcpy(&data[3], &a6.sin6_addr, 16);
    }
    return siphash24(challenge_key[0], challenge_key[1], (const unsigned char *)data, sizeof data);
}
static bool host_confirm(const struct sockaddr_in *from, const CoopPacket *p, uint64_t now, bool pc) {
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)
        if (conn_recent(g, now) && conn[g].session == p->session && same_addr(&conn[g].addr, from))
            return p->echo == local_session;

    uint64_t bucket = now / CHALLENGE_BUCKET_NS;
    uint64_t cookie = challenge_cookie(from, p->session, bucket);
    if (p->challenge && cookie && (p->challenge == cookie ||
        (bucket && p->challenge == challenge_cookie(from, p->session, bucket - 1)))) return true;
    // (An answer to an address that was not confirmed yet may never be larger than the request: no amplification.
    // The simulated network holds datagrams, so the size of the one being handled is not known then.)
    if (cookie && (sim.on || wire_size_one((int)sizeof(CoopChallenge), pc || wire_send_plain(from->sin_addr.s_addr, from->sin_port, now)) <= rx_wire_n)) {
        CoopChallenge reply = {.magic = COOP_CHALLENGE_MAGIC, .version = COOP_VERSION_OWN,
                               .session = p->session, .cookie = cookie};
        coop_send_dialect(sock, &reply, sizeof reply, from, pc);
    }
    return false;
}
// (58) The run-time enemy names a player made (-1: all).
static void names_forget(int pid) {
    for (int i = 0; i < REMOTE_NAMES; i++)
        if (remote_names[i].id && (pid < 0 || spawn_origin(remote_names[i].id) == pid)) memset(&remote_names[i], 0, sizeof remote_names[i]);
}
// All world data (enemies, objects, run-time names, events): a guest's new host session or role; the host's new
// partner without MULTIWORLD (as with two players).
static void world_reset(void) {
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) link_reset(L);  // (a restarted peer starts its totals from 0)
    for (int L = 0; L < COOP_MAX_PLAYERS; L++) ol[L].n = 0;
    names_forget(-1);
    in_count = 0;  // (event ids start again at 1 for each pair of sessions)
}
// host: guest pid is new or restarted: its world data starts again (two players: everything, as before)
static void link_new_session(int pid) {
    bool others = false;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) others |= g != pid && link_world(g);
    if (!others) { world_reset(); return; }
    link_reset(pid);
    names_forget(pid);
    ol[pid].n = 0;  // (59: every world guest's objects, its own table)
}
static void retire(uint64_t session) {
    if (!session || session_retired(session)) return;
    retired[retired_next++ % RETIRED_N] = session;
}
// host: the ids connected now (bit 0: the host)
static uint8_t players_now(uint64_t now) {
    uint8_t m = 1;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)
        if (conn[g].used && conn[g].session && now - conn[g].last_ns <= CONN_LIVE_NS) m |= (uint8_t)(1u << g);
    return m;
}
// host: send relayed datagrams of player `origin` to guest g?
static bool relay_target(int g, int origin) {
    return g != origin && conn_recent(g, plat_now_ns());
}
// (60, host, lock held) Relay rate by distance: is this datagram of `origin` (kind 0 state, 1 AS tree, 2 pose) to
// guest g due? A guest far from that player (another area, or farther than COOP_RELAY_FAR_M; both positions known)
// gets the state at most every RELAY_FAR_STATE_NS and the tree / pose every RELAY_FAR_ANIM_NS: it does not draw
// that player's figure up close. SAVAGEWIND_COOP_RELAYRATE=0: everything relayed (as before 60).
#define RELAY_FAR_STATE_NS 95000000ull
#define RELAY_FAR_ANIM_NS 240000000ull
static uint64_t relay_last_ns[3][COOP_MAX_PLAYERS][COOP_MAX_PLAYERS];
static unsigned relay_skipped;  // (tests / log)
static int relayrate_c = -1;
static bool relay_far(int g, int origin) {
    const PlayerView *a = &views[origin], *b = &views[g];
    if (!a->at_ns || !b->at_ns) return false;
    if (a->st.area != b->st.area) return true;
    float d2 = 0;
    for (int k = 0; k < 3; k++) d2 += (a->st.pos[k] - b->st.pos[k]) * (a->st.pos[k] - b->st.pos[k]);
    return d2 > COOP_RELAY_FAR_M * COOP_RELAY_FAR_M;
}
static bool relay_due(int kind, int g, int origin, uint64_t now) {
    if (relayrate_c < 0) relayrate_c = !(getenv("SAVAGEWIND_COOP_RELAYRATE") && !strcmp(getenv("SAVAGEWIND_COOP_RELAYRATE"), "0"));
    if (!relayrate_c || kind < 0 || kind > 2 || g < 0 || g >= COOP_MAX_PLAYERS || origin < 0 || origin >= COOP_MAX_PLAYERS)
        return true;
    uint64_t *last = &relay_last_ns[kind][origin][g];
    if (relay_far(g, origin) && *last && now - *last < (kind ? RELAY_FAR_ANIM_NS : RELAY_FAR_STATE_NS)) {
        relay_skipped++;
        return false;
    }
    *last = now;
    return true;
}
// The player a tree / pose datagram describes (-1: not taken). Host: the guest it came from (its connection and
// session). Guest: from the host, its session, echoing ours: the origin it names (0 = the host itself).
static int sender_of(const struct sockaddr_in *from, uint64_t session, uint64_t echo, int origin) {
    if (echo != local_session) return -1;
    if (host_mode) {
        for (int g = 1; g < COOP_MAX_PLAYERS; g++)
            if (conn_recent(g, plat_now_ns()) && conn[g].session == session && same_addr(&conn[g].addr, from)) return g;
        return -1;
    }
    if (!have_peer || !same_addr(from, &peer) || session != peer_session) return -1;
    return origin >= 0 && origin < COOP_MAX_PLAYERS && origin != my_id ? origin : -1;
}
// (58) The link a world datagram (enemies, events) belongs to (-1: not taken). Host: the guest it came from, if that
// guest shares the world. Guest: the host, its session, echoing ours.
#ifdef __ANDROID__
#include "coop_voice_wire.inc"
static bool voice_ticking(void) { return atomic_load(&voice_active); }
#endif
static int world_link_from(const struct sockaddr_in *from, uint64_t session, uint64_t echo) {
    if (echo != local_session) return -1;
    if (host_mode) {
        for (int g = 1; g < COOP_MAX_PLAYERS; g++)
            if (conn_recent(g, plat_now_ns()) && link_world(g) && conn[g].session == session &&
                same_addr(&conn[g].addr, from)) return g;
        return -1;
    }
    return have_peer && same_addr(from, &peer) && session == peer_session ? 0 : -1;
}
// host: a valid state packet from `from`: the guest's id (a new guest gets the lowest free one; -1: no room or a
// retired session). The first guest is the partner; another becomes the partner only after the partner was silent
// for 5 s (the old partner keeps its id: back, it is an extra guest).
// (BOTWRecompAndroid) A room holds 4 players (a phone's memory, GPU and Wi-Fi); the wire has ids for 8.
// SAVAGEWIND_COOP_PLAYERS=<2..8> (tests).
static int room_max(void) {
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_PLAYERS");
        n = e && atoi(e) >= 2 && atoi(e) <= COOP_MAX_PLAYERS ? atoi(e) : 4;
    }
    return n;
}
static int host_admit(const struct sockaddr_in *from, const CoopPacket *p, uint64_t now, bool pc) {
    uint64_t session = p->session;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)  // (an extra guest silent for long: its id is free again)
        if (conn[g].used && g != partner_pid && now - conn[g].last_ns > CONN_FORGET_NS) {
            LOG("[coop] player %d left (silent for 30 s)\n", g);
            retire(conn[g].session);
            conn[g].used = false, pc_ver[g] = 0;
            view_reset(g);
            link_reset(g), names_forget(g);  // (58)
        }
    int pid = -1;
    for (int g = 1; g < COOP_MAX_PLAYERS && pid < 0; g++)
        if (conn[g].used && same_addr(&conn[g].addr, from)) pid = g;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
        if (!conn[g].used || conn[g].session != session || g == pid) continue;
        if (pid >= 0 || conn[g].pc != pc) return -1;  // never let two slots represent the same session
        if (p->echo != local_session) return -1;  // (only who hears us may move a guest's slot to another address)
        pid = g, conn[g].addr = *from, conn[g].last_ns = now;  // the guest's router changed its mapping
        break;
    }
    if (pid < 0) {
        // (at most 4 joins a second: a loop of joins and refusals costs a lock and log lines each)
        static uint64_t join_ns;
        static int join_n;
        if (now - join_ns > 1000000000ull) join_ns = now, join_n = 0;
        if (++join_n > 4) return -1;
        for (int g = 1; g < room_max() && pid < 0; g++)
            if (!conn[g].used) pid = g;
        if (pid < 0) {
            static uint64_t said_ns;
            if (!said_ns || now - said_ns > 10000000000ull)
                said_ns = now, LOG("[coop] %s wants to join: already %d players, no room\n", addr_str(from), room_max());
            return -1;
        }
        conn[pid].used = true, conn[pid].addr = *from, conn[pid].session = session, conn[pid].last_ns = now;
        conn[pid].restarted_ns = 0;
        conn[pid].pc = pc;
        memset(&pc_arrows[pid], 0, sizeof pc_arrows[pid]);
        pc_seen[pid] = (CoopPcSeen){0};
        view_reset(pid);
        link_reset(pid), names_forget(pid);  // (58: a new guest's world data starts empty)
        LOG("[coop] player %d joined from %s\n", pid, addr_str(from));
    } else if (conn[pid].session != session) {  // (the guest restarted: same address, new session)
        if (conn[pid].restarted_ns && now - conn[pid].restarted_ns < 2000000000ull) return -1;
        retire(conn[pid].session);
        conn[pid].session = session, conn[pid].last_ns = conn[pid].restarted_ns = now;
        conn[pid].pc = pc;
        memset(&pc_arrows[pid], 0, sizeof pc_arrows[pid]);
        pc_seen[pid] = (CoopPcSeen){0};
        view_reset(pid);
        if (pid == partner_pid) peer_session = session;
        if (link_world(pid)) link_new_session(pid);  // (58: two players: world_reset, as before)
        LOG("[coop] peer %s new session (player %d)\n", addr_str(from), pid);
    }
    if (!conn_recent(pid, now) || !views[pid].at_ns || (int32_t)(p->seq - views[pid].seq) > 0)
        conn[pid].last_ns = now;
    bool partner_live = partner_pid > 0 && conn[partner_pid].used && now - conn[partner_pid].last_ns <= CONN_LIVE_NS;
    if (pid != partner_pid && !partner_live) {
        if (partner_pid > 0) LOG("[coop] player %d is silent: player %d is the world partner now\n", partner_pid, pid);
        else LOG("[coop] player %d is the world partner\n", pid);
        bool was_world = link_world(pid);
        partner_pid = pid;
        peer_session = session;
        // (58) with MULTIWORLD the new partner already shared the world: its data stays (59: its objects too, they
        // are kept per guest now); without it, everything starts again as before
        if (!(multiworld_on() && was_world)) world_reset();
    }
    if (pid == partner_pid) peer = *from, have_peer = true;
    return pid;
}
// guest: what the host says in its own state packet: our id, whether we are its world partner, who is connected.
static void guest_take_host_info(const CoopPacket *p) {
    if (p->your_id && p->your_id != my_id) {
        LOG("[coop] we are player %d\n", p->your_id);
        my_id = p->your_id;
        view_reset(my_id);
    }
    // (58) COOP_ROLE_WORLD: every guest shares the host's world (unless our own SAVAGEWIND_COOP_MULTIWORLD=0); the
    // host is then our world partner, as for its first guest
    bool all = (p->role & COOP_ROLE_WORLD) && multiworld_on();
    bool part = (p->role & COOP_ROLE_PARTNER) || all;
    guest_world_all = all;
    if (part != guest_partner) {
        guest_partner = part;
        partner_pid = part ? 0 : -1;
        world_reset();
        LOG("[coop] %s\n", !part ? "joined as an extra player: everyone's figure is shown, the world is our own"
                           : (p->role & COOP_ROLE_PARTNER) ? "the host's world partner now: enemies, items and the rest are shared with the host"
                                                           : "joined as another player: enemies, items and the rest are shared with everyone");
    }
    players_mask = p->players;
}

// ---- (protocol 62) names and ping
// (DISHINV) UTF-8 names (coop_net.h coop_name_ok)
int coop_utf8_char(const char *str, int avail, uint32_t *cp) {
    const unsigned char *s = (const unsigned char *)str;
    if (avail < 1) return 0;
    uint32_t c = s[0];
    int n;
    if (c < 0x80) n = 1;
    else if (c >= 0xc2 && c <= 0xdf) n = 2, c &= 0x1f;  // (0xc0 / 0xc1: always overlong)
    else if (c >= 0xe0 && c <= 0xef) n = 3, c &= 0x0f;
    else if (c >= 0xf0 && c <= 0xf4) n = 4, c &= 0x07;
    else return 0;
    if (n > avail) return 0;
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80) return 0;
        c = c << 6 | (s[i] & 0x3fu);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && (c < 0x10000 || c > 0x10ffff)) || (c >= 0xd800 && c <= 0xdfff)) return 0;
    if (c < 0x20 || (c >= 0x7f && c < 0xa0)) return 0;  // (C0, DEL, C1)
    if (cp) *cp = c;
    return n;
}
bool coop_name_ok(const char *s) {
    int i = 0;
    while (i < COOP_NAME_LEN && s[i]) {
        int n = coop_utf8_char(s + i, COOP_NAME_LEN - 1 - i, NULL);  // (the NUL still fits after it)
        if (!n) return false;
        i += n;
    }
    return i < COOP_NAME_LEN;  // (terminated inside the field)
}
void coop_name_clean(const char *name, char out[COOP_NAME_LEN]) {
    memset(out, 0, COOP_NAME_LEN);
    int k = 0;
    while (name && (*name == ' ' || *name == '\t')) name++;
    while (name && *name) {
        int avail = (int)strnlen(name, 4);
        int n = coop_utf8_char(name, avail, NULL);
        const char *ch = name;
        if (n) name += n;
        else {  // (one '?' for a control character or a broken sequence and its stray continuation bytes)
            ch = "?", n = 1, name++;
            while ((*name & 0xc0) == 0x80) name++;
        }
        if (k + n > COOP_NAME_LEN - 1) break;  // (cut at a character boundary)
        memcpy(out + k, ch, (size_t)n), k += n;
    }
    while (k && out[k - 1] == ' ') out[--k] = 0;
}
static bool name_text_ok(const char *s) { return coop_name_ok(s); }
static bool coop_name_packet_ok(const CoopNamePacket *p) {
    if (p->magic != COOP_NAME_MAGIC || p->version != COOP_VERSION_OWN || p->count > COOP_MAX_PLAYERS || !p->session ||
        p->pad[0] || p->pad[1] || (p->pad2 >> 24) || ((p->pad2 >> 16) & 0xffu) > COOP_MAX_PLAYERS ||
        (p->pad2 & 0xffffu) > COOP_ENEMY_HP_MAX + 1)
        return false;
    for (int i = 0; i < p->count; i++) {
        const CoopNameEntry *e = &p->e[i];
        if ((e->pid >= COOP_MAX_PLAYERS && e->pid != 0xff) || e->tint >= COOP_TINT_COUNT || !name_text_ok(e->name)) return false;
    }
    return true;
}
static int rtt_ms(const CoopNamePacket *p, uint64_t now) {
    if (!p->echo_t_ns || p->echo_t_ns > now) return -1;
    uint64_t d = now - p->echo_t_ns, hold = (uint64_t)p->echo_hold_us * 1000ull;
    if (hold > d || d - hold > 10000000000ull) return -1;
    return (int)((d - hold) / 1000000ull);
}
// (lock held) Host: a guest's own name (its first entry; the id is the one we gave its connection, never what it
// claims). Guest: from the host, every player's name and the pings the host measured.
static void update_peer_name(int pid, const char *name, uint64_t now) {
    if (!strcmp(names[pid], name) || (name_changed_ns[pid] && now - name_changed_ns[pid] < 500000000ull)) return;
    memcpy(names[pid], name, COOP_NAME_LEN);
    name_changed_ns[pid] = now;
    LOG("[coop] player %d is called \"%s\"\n", pid, names[pid]);
}

static void update_peer_tint(int pid, uint8_t tint) {
    if (tints[pid] == tint) return;
    tints[pid] = tint;
    LOG("[coop] player %d's tunic colour: %d\n", pid, (int)tint);
}

// (BOTWRecompAndroid) Unique names in a room. Case-insensitive for ASCII; "" is never a clash.
static bool name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return *a == *b;
}
// (host, lock held) Does another player (the host, or a guest heard within CONN_LIVE_NS: a crashed phone rejoining
// under the same name is not blocked by its old slot for long) already use this name?
static bool name_in_use(const char *name, int pid, uint64_t now) {
    if (pc_mode || conn[pid].pc) return false;
    if (!name[0]) return false;
    if (pid != 0 && name_eq(name, local_name)) return true;
    for (int g = 1; g < COOP_MAX_PLAYERS; g++)
        if (g != pid && conn[g].used && conn[g].session && now - conn[g].last_ns <= CONN_LIVE_NS && names[g][0] &&
            name_eq(name, names[g])) return true;
    return false;
}
#define REFUSED_KEEP 8
static struct { uint64_t session; uint8_t reason; } refused[REFUSED_KEEP];
static unsigned refused_next;
static uint64_t remove_requested[COOP_MAX_PLAYERS];
static int refused_reason(uint64_t session) {
    for (int i = 0; i < REFUSED_KEEP; i++) if (refused[i].session == session) return refused[i].reason;
    return 0;
}
static void send_refuse(const struct sockaddr_in *to, uint64_t guest_session, int reason) {
    CoopRefuse r = {.magic = COOP_REFUSE_MAGIC, .version = COOP_VERSION_OWN, .reason = (uint8_t)reason,
                    .session = local_session, .echo = guest_session};
    coop_sendto(sock, &r, (int)sizeof r, to);
}
// Host on the network thread, with the lock held: tell the guest and retire that session.
static void host_remove_guest(int g, int reason) {
    uint64_t session = conn[g].session;
    send_refuse(&conn[g].addr, session, reason);
    unsigned slot = refused_next++ % REFUSED_KEEP;
    refused[slot].session = session, refused[slot].reason = (uint8_t)reason;
#ifdef __ANDROID__
    if (g < VOICE_SLOTS) memset(&voice[g], 0, sizeof voice[g]);
#endif
    retire(session);
    conn[g].used = false, pc_ver[g] = 0;
    view_reset(g);
    link_reset(g), names_forget(g);
    names[g][0] = 0, tints[g] = 0, pings[g] = -1;
    if (g == partner_pid) {
        partner_pid = -1;
        have_peer = false;
        peer_session = 0;
        // Keep the reliable sequences the remaining guests have already acknowledged.
        uint64_t now = plat_now_ns();
        if (multiworld_on()) for (int i = 1; i < COOP_MAX_PLAYERS; i++) {
            if (!conn_recent(i, now)) continue;
            partner_pid = i;
            peer = conn[i].addr;
            peer_session = conn[i].session;
            have_peer = true;
            break;
        }
        if (!have_peer) world_reset();
    }
}

bool coop_net_remove_player(int pid, uint64_t session) {
    if (!session || pid <= 0 || pid >= COOP_MAX_PLAYERS) return false;
    pthread_mutex_lock(&lock);
    bool ok = running && host_mode && conn[pid].used && conn[pid].session == session;
    if (ok) remove_requested[pid] = session;
    pthread_mutex_unlock(&lock);
    return ok;
}

static void tick_player_removals(void) {
    if (!host_mode) return;
    pthread_mutex_lock(&lock);
    for (int pid = 1; pid < COOP_MAX_PLAYERS; pid++) {
        uint64_t session = remove_requested[pid];
        if (!session) continue;
        remove_requested[pid] = 0;
        if (conn[pid].used && conn[pid].session == session) {
            LOG("[coop] the host removed player %d\n", pid);
            host_remove_guest(pid, COOP_REFUSE_REMOVED);
        }
    }
    pthread_mutex_unlock(&lock);
}

static void take_names(const CoopNamePacket *p, const struct sockaddr_in *from) {
    uint64_t now = plat_now_ns();
    if (p->echo != local_session) return;
    if (host_mode) {
        int g = -1;
        for (int i = 1; i < COOP_MAX_PLAYERS && g < 0; i++)
            if (conn_recent(i, now) && conn[i].session == p->session && same_addr(&conn[i].addr, from)) g = i;
        if (g < 0) return;
        if (p->count >= 1 && name_in_use(p->e[0].name, g, now)) {
            LOG("[coop] player %d refused: name already in use\n", g);
            host_remove_guest(g, COOP_REFUSE_NAME_TAKEN);
            return;
        }
        if (p->count >= 1) update_peer_name(g, p->e[0].name, now), update_peer_tint(g, p->e[0].tint);
        int r = rtt_ms(p, now);
        if (r >= 0) pings[g] = r;
        name_t[g] = p->t_ns, name_t_at[g] = now;
        return;
    }
    if (!have_peer || !same_addr(from, &peer) || p->session != peer_session) return;
    int r = rtt_ms(p, now);
    if (r >= 0) pings[0] = r;
    name_t[0] = p->t_ns, name_t_at[0] = now;
    if ((p->pad2 & 0xffffu) && host_enemy_hp != (int)(p->pad2 & 0xffffu) - 1) {  // (ENEMYHP: 0 = not said, keep ours)
        host_enemy_hp = (int)(p->pad2 & 0xffffu) - 1;
        LOG("[coop] the host's enemy life: +%d%% per extra player\n", host_enemy_hp);
    }
    unsigned hn = (p->pad2 >> 16) & 0xffu;  // (the host's count for it: 0 not said - a PC host, or an older build)
    if (hn && hn != host_ehp_players) {
        host_ehp_players = hn;
        LOG("[coop] the host's player count for enemy life: %u\n", hn);
    }
    for (int i = 0; i < p->count; i++) {
        const CoopNameEntry *e = &p->e[i];
        if (e->pid >= COOP_MAX_PLAYERS || e->pid == my_id) continue;
        update_peer_name(e->pid, e->name, now);
        update_peer_tint(e->pid, e->tint);
        if (e->pid) pings[e->pid] = e->ping_ms == 0xffff ? -1 : e->ping_ms;
    }
}
// (net thread) Twice a second: a guest sends its name to the host; the host sends each guest the list.
static void send_names(uint64_t now) {
    static uint64_t next_ns;
    if (now < next_ns) return;
    next_ns = now + 500000000ull;
    CoopNamePacket q[COOP_MAX_PLAYERS];
    struct sockaddr_in to[COOP_MAX_PLAYERS];
    int n = 0;
    bool mixed = false;
    pthread_mutex_lock(&lock);
    CoopNamePacket b = {0};
    b.magic = COOP_NAME_MAGIC, b.version = COOP_VERSION_OWN, b.session = local_session, b.t_ns = now;
    if (host_mode) {
        mixed = world_locked_by_pc(now);
        b.pad2 = (uint32_t)(local_enemy_hp + 1) | (local_ehp_players << 16);  // (ENEMYHP: percent + 1, the player count)
        b.e[b.count].pid = 0, b.e[b.count].ping_ms = 0, b.e[b.count].tint = local_tint;
        memcpy(b.e[b.count].name, local_name, COOP_NAME_LEN), b.count++;
        for (int g = 1; g < COOP_MAX_PLAYERS; g++)
            if (conn_recent(g, now)) {
                CoopNameEntry *e = &b.e[b.count++];
                e->pid = (uint8_t)g, e->ping_ms = pings[g] < 0 ? 0xffff : (uint16_t)(pings[g] > 0xfffe ? 0xfffe : pings[g]);
                memcpy(e->name, names[g], COOP_NAME_LEN);
                e->tint = tints[g];
            }
        for (int g = 1; g < COOP_MAX_PLAYERS; g++)
            if (relay_target(g, -1)) {
                q[n] = b, q[n].echo = conn[g].session;
                q[n].echo_t_ns = name_t[g];
                q[n].echo_hold_us = name_t[g] ? (uint32_t)((now - name_t_at[g]) / 1000ull) : 0;
                to[n++] = conn[g].addr;
            }
    } else if (have_peer && peer_session) {
        b.e[0].pid = (uint8_t)(my_id >= 0 && my_id < COOP_MAX_PLAYERS ? my_id : 0xff);
        b.e[0].ping_ms = 0xffff, b.e[0].tint = local_tint;
        memcpy(b.e[0].name, local_name, COOP_NAME_LEN);
        b.count = 1;
        q[0] = b, q[0].echo = peer_session;
        q[0].echo_t_ns = name_t[0];
        q[0].echo_hold_us = name_t[0] ? (uint32_t)((now - name_t_at[0]) / 1000ull) : 0;
        to[0] = peer, n = 1;
    }
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < n; i++) {
        coop_sendto(sock, &q[i], (int)sizeof q[i], &to[i]);
        if (host_mode && accept_pc && !destination_pc(&to[i])) {
            CoopRoomStatus status = {.magic = COOP_ROOM_STATUS_MAGIC, .version = COOP_VERSION_OWN,
                                     .mixed = mixed, .session = q[i].session, .echo = q[i].echo, .seq = now};
            coop_sendto(sock, &status, (int)sizeof status, &to[i]);
        }
    }
}

void coop_net_set_name(const char *name) {
    char c[COOP_NAME_LEN];
    coop_name_clean(name, c);
    pthread_mutex_lock(&lock);
    memcpy(local_name, c, sizeof c);
    pthread_mutex_unlock(&lock);
}

void coop_net_set_tint(int tint) {
    pthread_mutex_lock(&lock);
    local_tint = (uint8_t)(tint > 0 && tint < COOP_TINT_COUNT ? tint : 0);
    pthread_mutex_unlock(&lock);
}
int coop_net_player_tint(int pid) {
    if (pid < 0 || pid >= COOP_MAX_PLAYERS) return 0;
    pthread_mutex_lock(&lock);
    int t = pid == my_id || (host_mode && !pid) ? local_tint : tints[pid];
    pthread_mutex_unlock(&lock);
    return t;
}
bool coop_net_player_name(int pid, char *out, size_t cap) {
    if (!cap) return false;
    out[0] = 0;
    if (pid < 0 || pid >= COOP_MAX_PLAYERS) return false;
    pthread_mutex_lock(&lock);
    snprintf(out, cap, "%s", pid == my_id || (host_mode && !pid) ? local_name : names[pid]);
    pthread_mutex_unlock(&lock);
    return out[0] != 0;
}

int coop_net_lobby(CoopLobbyEntry *out, int max) {
    int n = 0;
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&lock);
    if (n < max) {
        CoopLobbyEntry *e = &out[n++];
        memset(e, 0, sizeof *e);
        e->pid = running ? (my_id >= 0 ? my_id : -1) : 0;
        memcpy(e->name, local_name, COOP_NAME_LEN);
        e->ping_ms = host_mode ? 0 : -1, e->age_s = 0, e->me = true, e->host = running && host_mode;
        e->in_world = (local.flags & COOP_FLAG_IN_WORLD) != 0, memcpy(e->pos, local.pos, sizeof e->pos);
    }
    for (int g = 0; running && g < COOP_MAX_PLAYERS && n < max; g++) {
        if (g == my_id) continue;
        bool known = host_mode ? (g > 0 && conn[g].used) : (g == 0 ? have_peer : ((players_mask >> g) & 1) || views[g].at_ns);
        if (!known) continue;
        CoopLobbyEntry *e = &out[n++];
        memset(e, 0, sizeof *e);
        e->pid = g;
        memcpy(e->name, names[g], COOP_NAME_LEN);
        e->ping_ms = pings[g];
        e->age_s = views[g].at_ns ? (now - views[g].at_ns) / 1e9 : -1;
        e->host = g == 0, e->partner = g == partner_pid;
        if (host_mode) e->session = conn[g].session;
        if (views[g].at_ns) e->in_world = (views[g].st.flags & COOP_FLAG_IN_WORLD) != 0, memcpy(e->pos, views[g].st.pos, sizeof e->pos);
    }
    pthread_mutex_unlock(&lock);
    return n;
}

#include "coop_xfer.inc"

static bool dialect_allowed(uint8_t version, uint32_t magic, int n, const struct sockaddr_in *from, int known) {
    bool pc = PC_VERSION(version);
    if (version != COOP_VERSION_OWN && !pc) return false;
    if (pc && pc_only && version != pc_only) return false;  // (a stand-in for a PC of one version: as strict as the PC)
    if (pc_mode) return pc;
    if (known >= 0 && conn[known].pc != pc) return false;
    if (!pc) return true;
    // A new PC can only establish its dialect with a state packet and the normal cookie challenge.
    return host_mode && accept_pc && !addr_synth(from) &&
           (known >= 0 || (magic == COOP_MAGIC && n == (int)sizeof(CoopPacket)));
}

// (PC 0.6, protocol 115 there) "SWCK": a datagram over 1160 B sent in two halves, each with this header, to a peer that
// seems not to get large datagrams (a VPN, PPPoE). Joined here, then handled as if it had come whole (SavageWind-Coop
// 0.6.2 handle_frag_chunk). Only in the PC's dialect: our own builds pack and fragment differently (coop_wire.inc).
#define PC_FRAG_MAGIC 0x4b435753u  // "SWCK"
#define PC_FRAG_SLOTS 8
typedef struct {
    uint32_t magic;
    uint8_t version, part_idx, part_cnt, pad;
    uint32_t msg_id;
    uint16_t total_len, chunk_len;
} PcFragHdr;
_Static_assert(sizeof(PcFragHdr) == 16, "PC chunk header layout");
static struct {
    uint32_t ip, msg_id;
    uint16_t port, total_len;
    uint8_t mask;
    uint64_t at_ns;
    unsigned char buf[MAX_DATAGRAM];
} pc_frag[PC_FRAG_SLOTS];
static uint32_t pc_frag_joined;
static void handle_datagram(const unsigned char *wire, int n, struct sockaddr_in from);
static bool pc_chunk_in(const unsigned char *wire, int n, struct sockaddr_in from) {  // true: it was a chunk
    if (n < (int)sizeof(PcFragHdr)) return false;
    PcFragHdr h;
    memcpy(&h, wire, sizeof h);
    if (h.magic != PC_FRAG_MAGIC || !PC_VERSION(h.version)) return false;
    if (!pc_mode && !(host_mode && accept_pc)) return true;
    if (h.pad || h.part_cnt != 2 || h.part_idx >= 2 || !h.total_len || h.total_len > MAX_DATAGRAM ||
        h.chunk_len != (uint16_t)(n - (int)sizeof h))
        return true;
    int half = ((int)h.total_len + 1) / 2;
    if ((int)h.chunk_len != (h.part_idx == 0 ? half : (int)h.total_len - half)) return true;
    uint64_t now = plat_now_ns();
    int k = -1, oldest = 0;
    for (int i = 0; i < PC_FRAG_SLOTS; i++) {
        if (pc_frag[i].mask && pc_frag[i].ip == from.sin_addr.s_addr && pc_frag[i].port == from.sin_port &&
            pc_frag[i].msg_id == h.msg_id && pc_frag[i].total_len == h.total_len) { k = i; break; }
        if (pc_frag[i].at_ns < pc_frag[oldest].at_ns) oldest = i;
    }
    if (k < 0) {
        k = oldest;
        memset(&pc_frag[k], 0, sizeof pc_frag[k]);
        pc_frag[k].ip = from.sin_addr.s_addr, pc_frag[k].port = from.sin_port;
        pc_frag[k].msg_id = h.msg_id, pc_frag[k].total_len = h.total_len;
    }
    pc_frag[k].at_ns = now;
    memcpy(pc_frag[k].buf + (h.part_idx == 0 ? 0 : half), wire + sizeof h, (size_t)h.chunk_len);
    pc_frag[k].mask |= (uint8_t)(1u << h.part_idx);
    if (pc_frag[k].mask == 3u) {
        unsigned char full[MAX_DATAGRAM];
        int total = (int)pc_frag[k].total_len;
        memcpy(full, pc_frag[k].buf, (size_t)total);
        pc_frag[k].mask = 0;
        uint32_t inner = 0;
        if (total >= 4) memcpy(&inner, full, 4);
        if (inner != PC_FRAG_MAGIC) {
            if (!pc_frag_joined++) LOG("[coop] the PC sends large datagrams in two parts (its MTU fallback): joined here\n");
            handle_datagram(full, total, from);
        }
    }
    return true;
}

static void handle_datagram(const unsigned char *wire, int n, struct sockaddr_in from) {
    if (n < 5 || n > (int)MAX_DATAGRAM) return;
    uint32_t magic;
    memcpy(&magic, wire, sizeof magic);
    if (magic == PC_FRAG_MAGIC && pc_chunk_in(wire, n, from)) return;
#ifdef __ANDROID__
    if (magic == VOICE_MAGIC) {
        voice_rx(wire, n, &from);
        return;
    }
#endif
    bool pc = PC_VERSION(wire[4]);
    int known = host_mode ? connection_at(&from) : -1;
    bool accepted = dialect_allowed(wire[4], magic, n, &from, known);
    // Auxiliary traffic can arrive before admission. It has a supported dialect but no session to receive it.
    if (!accepted && pc && host_mode && accept_pc && known < 0 && !addr_synth(&from) && magic != COOP_MAGIC)
        return;
    _Alignas(uint64_t) unsigned char pcin[MAX_DATAGRAM];
    if (accepted && pc) {
        if (!host_mode && (!have_peer || !same_addr(&from, &peer))) return;
        memcpy(pcin, wire, (size_t)n);
        pthread_mutex_lock(&lock);
        bool host_settings = false;
        if (!host_mode && magic == COOP_NAME_MAGIC && n == (int)sizeof(CoopNamePacket)) {
            CoopNamePacket names;
            memcpy(&names, pcin, sizeof names);
            host_settings = peer_session && names.session == peer_session && names.echo == local_session;
        }
        bool valid = pc_in(pcin, n, known >= 0 ? known : 0, host_settings);
        if (valid) {  // (the PC's version: answered in it; a host's PC not admitted yet: pc_ver_last only)
            int g = host_mode ? known : 0;
            if (g >= 0 && pc_ver[g] != pcin[4])
                LOG("[coop] %s %d speaks protocol %u (Savage Wind Co-op %s)\n", host_mode ? "PC player" : "PC host", g,
                    (unsigned)pcin[4], pcin[4] == COOP_VERSION_PC          ? "0.7.1 or later"
                                       : pcin[4] == COOP_VERSION_PC_SMALLKEY ? "0.6.9 .. 0.7.0"
                                       : pcin[4] == COOP_VERSION_PC_RUPEES   ? "0.6.7 / 0.6.8"
                                       : pcin[4] == COOP_VERSION_PC_EWLOOSE  ? "0.6.3 .. 0.6.6.1"
                                                                             : "0.6.0 .. 0.6.2");
            if (g >= 0) pc_ver[g] = pcin[4];
            pc_ver_last = pcin[4];
        }
        pthread_mutex_unlock(&lock);
        if (!valid) return;
        pcin[4] = COOP_VERSION_OWN;
        wire = pcin;
    }
    // A co-op packet of another protocol version (the other PC runs an older or newer build): say so in the log,
    // every 10 s at most - otherwise nothing at all happens and the players cannot tell why.
    if (accepted && !pc && magic == COOP_XFER_MAGIC) { xfer_rx(wire, n, &from); return; }  // (the host's world)
    if (n >= 8 && (memcpy(&magic, wire, 4), magic == COOP_MAGIC || magic == COOP_ENEMY_MAGIC || magic == COOP_EVENT_MAGIC || magic == COOP_OBJ_MAGIC || magic == COOP_ASTREE_MAGIC || magic == COOP_POSE_MAGIC || magic == COOP_NAME_MAGIC || magic == COOP_FAUNA_MAGIC) && !accepted) {
        static uint64_t said_ns;
        uint64_t now = plat_now_ns();
        if (!said_ns || now - said_ns > 10000000000ull) {
            said_ns = now;
            LOG("[coop] %s runs co-op protocol %u, this build has %u: %s\n", addr_str(&from), (unsigned)wire[4],
                (unsigned)COOP_VERSION_OWN,
                pc_mode ? "PC mode needs Savage Wind Co-op 0.6.0 or later (protocol 125 .. 129) on the PC; a newer one needs a newer app"
                        : "both PCs need the same co-op build (send the new SavageWind-Coop.zip and run Co-op Setup.bat again)");
        }
        return;
    }
    if (!accepted) return;
    if (magic == COOP_ROOM_STATUS_MAGIC) {
        if (!host_mode && !pc && n == (int)sizeof(CoopRoomStatus)) {
            CoopRoomStatus status;
            memcpy(&status, wire, sizeof status);
            pthread_mutex_lock(&lock);
            if (have_peer && same_addr(&from, &peer) && peer_session && status.session == peer_session &&
                status.echo == local_session && status.seq > guest_room_status_seq &&
                status.mixed <= 1 && !status.pad[0] && !status.pad[1]) {
                guest_mixed = status.mixed;
                guest_room_status_seq = status.seq;
            }
            pthread_mutex_unlock(&lock);
        }
        return;
    }
    if (n == (int)sizeof(CoopRefuse)) {  // (BOTWRecompAndroid) the host turns us away: only from our host, our session
        CoopRefuse rf;
        memcpy(&rf, wire, sizeof rf);
        pthread_mutex_lock(&lock);
        if (!host_mode && have_peer && same_addr(&from, &peer) && rf.magic == COOP_REFUSE_MAGIC &&
            rf.version == COOP_VERSION_OWN && !rf.pad[0] && !rf.pad[1] && !rf.pad2 && rf.echo == local_session &&
            ((rf.reason == COOP_REFUSE_NAME_TAKEN) ||
             (rf.reason == COOP_REFUSE_REMOVED && peer_session && rf.session == peer_session)) && !refuse_pending) {
            LOG("[coop] the host refused our connection (reason %u)\n", rf.reason);
            refuse_pending = rf.reason;
        }
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopChallenge)) {
        CoopChallenge c;
        memcpy(&c, wire, sizeof c);
        if (!host_mode && have_peer && same_addr(&from, &peer) && c.magic == COOP_CHALLENGE_MAGIC &&
            c.version == COOP_VERSION_OWN && !c.pad[0] && !c.pad[1] && !c.pad[2] && c.session == local_session)
            guest_challenge = c.cookie;
        return;
    }
    if (n == (int)sizeof(CoopEnemyPacket)) {  // shared enemies: only from the current peer and session
        CoopEnemyPacket ep;
        memcpy(&ep, wire, sizeof ep);
        if (ep.magic != COOP_ENEMY_MAGIC || ep.version != COOP_VERSION_OWN || ep.count > COOP_ENEMY_MAX) return;
        pthread_mutex_lock(&lock);
        int L = world_link_from(&from, ep.session, ep.echo);  // (58: the host: from every guest sharing the world)
        if (L >= 0 && link_on(L) && ep.generation == enemy_generation) {
            take_remote_enemies(L, &ep);
            take_remote_names(&ep);
        }
        // (the hour: a guest's comes from the host, also as an extra player; the host keeps its partner's, as before)
        if (L >= 0 && L == (host_mode ? partner_pid : 0) && isfinite(ep.hour) && ep.hour >= 0 && ep.hour <= 24)
            remote_hour = ep.hour, remote_hour_ns = plat_now_ns();
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopObjPacket)) {  // shared objects: (59) from every world link, its current session
        CoopObjPacket op;
        memcpy(&op, wire, sizeof op);
        if (op.magic != COOP_OBJ_MAGIC || op.version != COOP_VERSION_OWN || op.count > COOP_OBJ_MAX) return;
        pthread_mutex_lock(&lock);
        int L = world_link_from(&from, op.session, op.echo);
        if (L >= 0 && link_on(L)) take_remote_objects(L, &op);
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopAsTreePacket)) {  // (protocol 29) tree mode: only from the current peer and session
        CoopAsTreePacket ap;
        memcpy(&ap, wire, sizeof ap);
        if (ap.magic != COOP_ASTREE_MAGIC || ap.version != COOP_VERSION_OWN || !coop_astree_ok(&ap.t)) return;
        pthread_mutex_lock(&lock);
        int pid = sender_of(&from, ap.session, ap.echo, ap.origin);  // (56: a host relays other guests' trees)
        PlayerView *v = pid >= 0 ? &views[pid] : NULL;
        uint64_t now = plat_now_ns();
        if (v && (!v->astree_ns || (int32_t)(ap.seq - v->astree_seq) > 0 || now - v->astree_ns > 1000000000ull)) {
            v->astree = ap.t;
            v->astree_seq = ap.seq, v->astree_ns = now;
            if (host_mode) {  // (56) on to the other guests
                for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
                    if (!relay_target(g, pid) || !relay_due(1, g, pid, now)) continue;
                    CoopAsTreePacket q = ap;
                    q.origin = (uint8_t)pid, q.session = local_session, q.echo = conn[g].session;
                    coop_sendto(sock, &q, (int)sizeof q, &conn[g].addr);
                }
            }
        }
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopPosePacket)) {  // (protocol 48) ragdoll pose: only from the current peer and session
        CoopPosePacket rp;
        memcpy(&rp, wire, sizeof rp);
        if (rp.magic != COOP_POSE_MAGIC || rp.version != COOP_VERSION_OWN || !coop_pose_ok(&rp.pose)) return;
        pthread_mutex_lock(&lock);
        int pid = sender_of(&from, rp.session, rp.echo, rp.origin);
        PlayerView *v = pid >= 0 ? &views[pid] : NULL;
        uint64_t now = plat_now_ns();
        if (v && (!v->pose_ns || (int32_t)(rp.seq - v->pose_seq) > 0 || now - v->pose_ns > 1000000000ull)) {
            v->pose = rp.pose;
            v->pose_seq = rp.seq, v->pose_ns = now;
            if (host_mode) {
                for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
                    if (!relay_target(g, pid) || !relay_due(2, g, pid, now)) continue;
                    CoopPosePacket q = rp;
                    q.origin = (uint8_t)pid, q.session = local_session, q.echo = conn[g].session;
                    coop_sendto(sock, &q, (int)sizeof q, &conn[g].addr);
                }
            }
        }
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopFaunaPacket)) {  // (protocol 80) the host's small animals: guest only, its host's session
        CoopFaunaPacket fp;
        memcpy(&fp, wire, sizeof fp);
        if (fp.magic != COOP_FAUNA_MAGIC || fp.version != COOP_VERSION_OWN || !coop_fauna_ok(&fp.f)) return;
        pthread_mutex_lock(&lock);
        uint64_t now = plat_now_ns();
        if (!host_mode && guest_partner && have_peer && same_addr(&from, &peer) && peer_session &&
            fp.session == peer_session && fp.echo == local_session &&
            (!remote_fauna_ns || remote_fauna_session != peer_session || (int32_t)(fp.seq - remote_fauna_seq) > 0 ||
             now - remote_fauna_ns > 1000000000ull)) {
            remote_fauna = fp.f;
            remote_fauna_seq = fp.seq, remote_fauna_ns = now, remote_fauna_session = peer_session;
        }
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopEventPacket)) {  // reliable events: only from the current peer and session
        CoopEventPacket vp;
        memcpy(&vp, wire, sizeof vp);
        if (vp.magic != COOP_EVENT_MAGIC || vp.version != COOP_VERSION_OWN || vp.count > EVENTS_PER_PACKET) return;
        pthread_mutex_lock(&lock);
        int L = world_link_from(&from, vp.session, vp.echo);  // (58: per link)
        if (L >= 0 && link_on(L)) take_events(L, &vp);
        pthread_mutex_unlock(&lock);
        return;
    }
    if (n == (int)sizeof(CoopNamePacket)) {  // (protocol 62) names and ping
        CoopNamePacket np;
        memcpy(&np, wire, sizeof np);
        if (coop_name_packet_ok(&np)) {
            pthread_mutex_lock(&lock);
            take_names(&np, &from);
            pthread_mutex_unlock(&lock);
        }
        return;
    }
    CoopPacket p;
    if (n == (int)sizeof p) memcpy(&p, wire, sizeof p);
    if (n == (int)sizeof p && packet_valid(&p) &&
        (!host_mode || !(p.weather || p.moon_day || p.bloodmoon))) {
        pthread_mutex_lock(&lock);
        uint64_t now = plat_now_ns();
        int pid = -1;
        if (host_mode) {
            int reason = refused_reason(p.session);
            if (reason) send_refuse(&from, p.session, reason);  // repeat a lost refusal
            else if (!session_retired(p.session) && (!pc || pc_mode || !xf_blocks_pc(now)) &&
                     host_confirm(&from, &p, now, pc))
                pid = host_admit(&from, &p, now, pc);
        } else if (have_peer && same_addr(&from, &peer) && p.echo == local_session) {
            // Guest: only the host. A new host session (the host restarted) starts everything again.
            uint64_t old_session = peer_session;
            if (!session_retired(p.session) && adopt_session(p.session) && old_session != peer_session) {
                for (int i = 0; i < COOP_MAX_PLAYERS; i++) view_reset(i);
                world_reset();
                my_id = -1, players_mask = 0;
                guest_mixed = false, guest_room_status_seq = 0;
                memset(&pc_arrows[0], 0, sizeof pc_arrows[0]);
                pc_host_hp = pc_host_revive = -1, host_enemy_hp = -1, host_ehp_players = 0, room_serial++;
                LOG("[coop] peer %s new session\n", addr_str(&from));
            }
            if (p.session == peer_session) {
                if (p.origin == 0) {
                    guest_challenge = 0;
                    guest_take_host_info(&p);
                }
                pid = p.origin != my_id ? p.origin : -1;
            }
        }
        PlayerView *v = pid >= 0 && pid < COOP_MAX_PLAYERS ? &views[pid] : NULL;
        if (v && p.session == (host_mode ? conn[pid].session : peer_session) && p.echo == local_session &&
            (v->at_ns == 0 || (int32_t)(p.seq - v->seq) > 0 || (!host_mode && now - v->at_ns > 1000000000ull))) {
            CoopState *st = &v->st;
            v->seq = p.seq;
            memcpy(st->pos, p.pos, sizeof st->pos);
            st->yaw = p.yaw, st->speed = p.speed, st->anim = p.anim, st->flags = p.flags;
            st->anim_seq = p.anim_seq;
            st->anim_upper = p.anim_upper;
            st->anim_upper_seq = p.anim_upper_seq;
            st->face = p.face;
            st->aim_pitch = p.aim_pitch, st->aim_yaw = p.aim_yaw, st->aim_flags = p.aim_flags;
            st->area = p.area;
            memcpy(st->weapon, p.weapon, sizeof st->weapon);
            memcpy(st->gear, p.gear, sizeof st->gear);
            memcpy(st->held, p.held, sizeof st->held);
            memcpy(st->magbeam_tip, p.magbeam_tip, sizeof st->magbeam_tip);
            st->stasisfx = p.stasisfx;
            st->weather = p.weather, st->moon_day = p.moon_day;
            st->bloodmoon = p.bloodmoon;
            memcpy(st->armor, p.armor, sizeof st->armor);
            memcpy(v->bombs, p.bombs, sizeof v->bombs);
            memcpy(v->shots, p.shots, sizeof v->shots);
            v->horse = p.horse;
            v->at_ns = now;
            received++;
            if (host_mode) {  // (56) on to the other guests, as from us, with the sender's id
                for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
                    if (!relay_target(g, pid) || !relay_due(0, g, pid, now)) continue;
                    CoopPacket q = p;
                    q.origin = (uint8_t)pid, q.your_id = (uint8_t)g, q.role = 0, q.players = players_now(now);
                    q.session = local_session, q.echo = conn[g].session, q.challenge = 0;
                    q.weather = q.moon_day = 0;
                    q.bloodmoon = 0;
                    coop_sendto(sock, &q, (int)sizeof q, &conn[g].addr);
                }
            }
        }
        pthread_mutex_unlock(&lock);
    }
}

#ifdef __ANDROID__
bool nvn_background_paused(void) __attribute__((weak));  // (not in tools/coop_bot.c's build)
#endif
static void send_local(uint32_t *seq) {
    pthread_mutex_lock(&lock);
#ifdef __ANDROID__
    // The app in the background (the game stands still, this thread goes on): our Link leaves the others' games at once, as
    // when it leaves the world. Before, it stood there until Android froze us, 8 s on an S23 (two phones, 2026-12-01). The
    // game's next frame sets the state again.
    if (nvn_background_paused && nvn_background_paused()) local.area = 0, local.flags &= ~COOP_FLAG_IN_WORLD;
#endif
    CoopPacket p = {0};
    p.magic = COOP_MAGIC; p.version = COOP_VERSION_OWN; p.flags = local.flags; p.anim = local.anim; p.anim_seq = local.anim_seq;
    p.anim_upper = local.anim_upper; p.anim_upper_seq = local.anim_upper_seq; p.face = local.face; p.seq = ++*seq;
    p.aim_pitch = local.aim_pitch; p.aim_yaw = local.aim_yaw; p.aim_flags = local.aim_flags;
    memcpy(p.pos, local.pos, sizeof p.pos);
    p.yaw = local.yaw; p.speed = local.speed; p.area = local.area;
    memcpy(p.magbeam_tip, local.magbeam_tip, sizeof p.magbeam_tip);
    if (!magbeam_ok(&p)) {
        p.flags &= ~COOP_FLAG_MAGBEAM;
        memset(p.magbeam_tip, 0, sizeof p.magbeam_tip);
    }
    p.stasisfx = local.stasisfx;
    if (host_mode) p.weather = local.weather, p.moon_day = local.moon_day, p.bloodmoon = local.bloodmoon;
    if (!stasisfx_ok(&p)) p.stasisfx = (CoopStasisFx){0};
    memcpy(p.weapon, local.weapon, sizeof p.weapon);
    p.weapon[sizeof p.weapon - 1] = 0;
    memcpy(p.gear, local.gear, sizeof p.gear);
    memcpy(p.armor, local.armor, sizeof p.armor);
    for (int i = 0; i < COOP_GEAR_COUNT; i++) {  // (a bad piece is dropped, not the whole state)
        p.gear[i].name[sizeof p.gear[i].name - 1] = 0;
        if (!gear_ok(&p.gear[i])) memset(&p.gear[i], 0, sizeof p.gear[i]);
    }
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++) {
        p.armor[i][31] = 0;
        if (!weapon_name_ok(p.armor[i])) p.armor[i][0] = 0;
    }
    memcpy(p.held, local.held, sizeof p.held);
    for (int i = 0; i < COOP_HELD_ITEMS; i++) {
        p.held[i].name[sizeof p.held[i].name - 1] = 0;
        if (!held_ok(&p.held[i])) memset(&p.held[i], 0, sizeof p.held[i]);
    }
    memcpy(p.bombs, local_bombs, sizeof p.bombs);
    memcpy(p.shots, local_shots, sizeof p.shots);
    p.horse = local_horse;
    p.session = local_session; p.echo = peer_session;
    if (!host_mode) p.challenge = guest_challenge;
    // (56) who we are: a guest names its id (0 until the host told it); the host tells its partner its id and role
    p.origin = (uint8_t)(!host_mode && my_id > 0 ? my_id : 0);
    if (host_mode && partner_pid > 0) {
        p.your_id = (uint8_t)partner_pid, p.role = COOP_ROLE_PARTNER | (multiworld_on() ? COOP_ROLE_WORLD : 0), p.players = players_now(plat_now_ns());
    }
    if (!packet_valid(&p)) { // publish an unavailable state while the local game is transitioning
        memset(p.bombs, 0, sizeof p.bombs);
        memset(p.shots, 0, sizeof p.shots);
        memset(&p.horse, 0, sizeof p.horse);
        p.flags = 0; p.anim = 0; memset(p.pos, 0, sizeof p.pos); p.yaw = p.speed = 0; p.area = 0;
        memset(p.weapon, 0, sizeof p.weapon);
        memset(p.gear, 0, sizeof p.gear);
        memset(p.armor, 0, sizeof p.armor);
        memset(p.held, 0, sizeof p.held);
        memset(p.magbeam_tip, 0, sizeof p.magbeam_tip);
        p.stasisfx = (CoopStasisFx){0};
        p.weather = p.moon_day = 0;
    }
    uint64_t now_ns = plat_now_ns();
    bool send = have_peer && (!host_mode || conn_recent(partner_pid, now_ns));
    bool world = host_mode || guest_partner;  // (56) an extra guest sends no world data (the host ignores it)
    struct sockaddr_in to = peer;
    int self_link = host_mode ? partner_pid : 0;  // (58) the world link of `to` (host: the partner's)
    CoopEnemyPacket ep = {0};
    ep.magic = COOP_ENEMY_MAGIC; ep.version = COOP_VERSION_OWN; ep.seq = *seq;
    ep.generation = enemy_generation;
    ep.session = local_session; ep.echo = peer_session;
    ep.count = (uint8_t)(local_enemy_count < COOP_ENEMY_MAX ? local_enemy_count : COOP_ENEMY_MAX);
    ep.hour = local_hour;
    if (send_light) ep.count = 0;  // (ASFLUSH: no enemy, event, object or fauna work: none of it is sent)
    else {
        static unsigned turn;
        CoopEnemyDamage view[COOP_ENEMY_LOCAL_MAX];
        int nv = enemy_view(view, turn++);
        memcpy(ep.e, view, sizeof *view * (size_t)(nv < COOP_ENEMY_MAX ? nv : COOP_ENEMY_MAX));
    }
    memcpy(ep.names, local_names, sizeof ep.names);
    if (send_light) {}
    else if (host_mode && partner_pid > 0) build_enemies_for(partner_pid, &ep, now_ns);  // (58: the others' damage added...)
    else for (int i = 0; i < ep.count; i++) ep.e[i].flags &= ~(COOP_ENEMY_OWNER_MASK | COOP_ENEMY_COPY);
    CoopEventPacket vp = {0};
    bool send_events = false;
    if (self_link >= 0) {
        WorldLink *w = &wl[self_link];
        vp.magic = COOP_EVENT_MAGIC; vp.version = COOP_VERSION_OWN; vp.ack = w->in_last;
        vp.session = local_session; vp.echo = peer_session;
        vp.count = (uint8_t)(w->out_count < EVENTS_PER_PACKET ? w->out_count : EVENTS_PER_PACKET);
        memcpy(vp.e, w->out, sizeof *vp.e * vp.count);
        send_events = peer_session && (vp.count || now_ns < w->ack_until_ns);
    }
    // (59) objects: a guest sends its own; the host sends each world guest its merged view (build_objects_for), in
    // up to two datagrams
    CoopObjPacket op[2] = {{0}};
    for (int k = 0; k < 2; k++) {
        op[k].magic = COOP_OBJ_MAGIC; op[k].version = COOP_VERSION_OWN; op[k].seq = *seq;
        op[k].session = local_session; op[k].echo = peer_session;
    }
    if (send_light) {
    } else if (host_mode && partner_pid > 0) {
        CoopObject all[2 * COOP_OBJ_MAX];
        int n = build_objects_for(partner_pid, all, 2 * COOP_OBJ_MAX, now_ns);
        op[0].count = (uint8_t)(n < COOP_OBJ_MAX ? n : COOP_OBJ_MAX), op[1].count = (uint8_t)(n - op[0].count);
        memcpy(op[0].o, all, sizeof *all * op[0].count);
        memcpy(op[1].o, all + op[0].count, sizeof *all * op[1].count);
    } else {
        op[0].count = (uint8_t)local_object_count;
        memcpy(op[0].o, local_objects, sizeof *op[0].o * op[0].count);
    }
    CoopAsTreePacket ap = {0};
    ap.magic = COOP_ASTREE_MAGIC; ap.version = COOP_VERSION_OWN; ap.seq = *seq;
    ap.session = local_session; ap.echo = peer_session;
    ap.t = local_astree;
    bool send_astree = local_astree_set && peer_session && coop_astree_ok(&ap.t);
    CoopPosePacket rp = {0};
    rp.magic = COOP_POSE_MAGIC; rp.version = COOP_VERSION_OWN; rp.seq = *seq;
    rp.session = local_session; rp.echo = peer_session;
    rp.pose = local_pose;
    bool send_pose = local_pose_set && peer_session && coop_pose_ok(&rp.pose);
    ap.origin = rp.origin = p.origin;
    bool tree_ok = local_astree_set && coop_astree_ok(&ap.t), pose_ok = local_pose_set && coop_pose_ok(&rp.pose);
    CoopFaunaPacket fp = {0};  // (80) the host's small animals: to the partner, once per new set
    int fpid = host_mode ? partner_pid : -1;
    bool send_fauna = !send_light && fpid > 0 && local_fauna_pending[fpid] && peer_session && coop_fauna_ok(&local_fauna[fpid]);
    if (send_fauna) {
        fp.magic = COOP_FAUNA_MAGIC; fp.version = COOP_VERSION_OWN; fp.seq = ++local_fauna_seq[fpid];
        fp.session = local_session; fp.echo = peer_session;
        fp.f = local_fauna[fpid];
        local_fauna_pending[fpid] = false;
    }
    // (56) host: the other guests (not the partner) get our state, tree, pose and the hour (an empty enemy packet);
    // (58) with MULTIWORLD each also gets its own enemy packet and its events
    static struct { struct sockaddr_in to; uint64_t echo; uint8_t pid; bool world, events, fauna; CoopEnemyPacket e; CoopEventPacket v; CoopObjPacket o[2]; CoopFaunaPacket f; } extra[COOP_MAX_PLAYERS];
    int extras = 0;
    uint8_t players = 0;
    if (host_mode) {
        players = players_now(now_ns);
        for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
            if (g == partner_pid || !conn_recent(g, now_ns)) continue;
            typeof(extra[0]) *x = &extra[extras++];
            x->to = conn[g].addr, x->echo = conn[g].session, x->pid = (uint8_t)g, x->world = link_world(g);
            memset(&x->e, 0, sizeof x->e);
            x->e.magic = COOP_ENEMY_MAGIC; x->e.version = COOP_VERSION_OWN; x->e.seq = *seq;
            x->e.session = local_session; x->e.echo = x->echo; x->e.hour = ep.hour;
            x->e.generation = ep.generation;
            x->events = x->fauna = false;
            if (!x->world || send_light) continue;
            if (local_fauna_pending[g] && coop_fauna_ok(&local_fauna[g])) {  // (80) its own small-animal set
                memset(&x->f, 0, sizeof x->f);
                x->f.magic = COOP_FAUNA_MAGIC; x->f.version = COOP_VERSION_OWN; x->f.seq = ++local_fauna_seq[g];
                x->f.session = local_session; x->f.echo = x->echo;
                x->f.f = local_fauna[g];
                local_fauna_pending[g] = false, x->fauna = true;
            }
            memcpy(x->e.names, local_names, sizeof x->e.names);
            build_enemies_for(g, &x->e, now_ns);
            WorldLink *w = &wl[g];
            memset(&x->v, 0, sizeof x->v);
            x->v.magic = COOP_EVENT_MAGIC; x->v.version = COOP_VERSION_OWN; x->v.ack = w->in_last;
            x->v.session = local_session; x->v.echo = x->echo;
            x->v.count = (uint8_t)(w->out_count < EVENTS_PER_PACKET ? w->out_count : EVENTS_PER_PACKET);
            memcpy(x->v.e, w->out, sizeof *x->v.e * x->v.count);
            x->events = x->v.count || now_ns < w->ack_until_ns;
            CoopObject all[2 * COOP_OBJ_MAX];  // (59) its objects: ours and the other guests', merged
            int n = build_objects_for(g, all, 2 * COOP_OBJ_MAX, now_ns);
            for (int k = 0; k < 2; k++) {
                x->o[k] = op[k];
                x->o[k].echo = x->echo;
                x->o[k].count = (uint8_t)(k == 0 ? (n < COOP_OBJ_MAX ? n : COOP_OBJ_MAX) : n - x->o[0].count);
                memset(x->o[k].o, 0, sizeof x->o[k].o);
                memcpy(x->o[k].o, all + (k ? x->o[0].count : 0), sizeof *all * x->o[k].count);
            }
        }
    }
    pthread_mutex_unlock(&lock);
    bool state_sent = false;
    for (int i = 0; i < extras; i++) {
        CoopPacket q = p;
        q.echo = extra[i].echo, q.your_id = extra[i].pid, q.role = extra[i].world ? COOP_ROLE_WORLD : 0, q.players = players;
        if (coop_sendto(sock, &q, (int)sizeof q, &extra[i].to) == (int)sizeof q) state_sent = true;
        if (!send_light) {
            if (extra[i].e.count || ep.hour >= 0) coop_sendto(sock, &extra[i].e, (int)sizeof extra[i].e, &extra[i].to);
            if (extra[i].events) coop_sendto(sock, &extra[i].v, (int)sizeof extra[i].v, &extra[i].to);
            if (extra[i].fauna) coop_sendto(sock, &extra[i].f, (int)sizeof extra[i].f, &extra[i].to);
            for (int k = 0; k < 2 && extra[i].world; k++)
                if (extra[i].o[k].count) coop_sendto(sock, &extra[i].o[k], (int)sizeof extra[i].o[k], &extra[i].to);
        }
        if (tree_ok) {
            CoopAsTreePacket qa = ap;
            qa.echo = extra[i].echo;
            coop_sendto(sock, &qa, (int)sizeof qa, &extra[i].to);
        }
        if (pose_ok) {
            CoopPosePacket qr = rp;
            qr.echo = extra[i].echo;
            coop_sendto(sock, &qr, (int)sizeof qr, &extra[i].to);
        }
    }
    if (send && coop_sendto(sock, &p, (int)sizeof p, &to) == (int)sizeof p) {
        state_sent = true;
        pthread_mutex_lock(&lock);
        sent++;
        pthread_mutex_unlock(&lock);
    }
    if (host_mode && state_sent) {
        if (p.weather && p.weather != sent_weather)
            LOG("[coop] weather: host sent type %u\n", p.weather - 1);
        if (p.moon_day && p.moon_day != sent_moon_day)
            LOG("[coop] blood moon: host sent bloody day %s\n", p.moon_day == COOP_MOON_DAY_ON ? "on" : "off");
        sent_weather = p.weather, sent_moon_day = p.moon_day;
    }
    if (send && world && (ep.count || ep.hour >= 0) && !send_light) coop_sendto(sock, &ep, (int)sizeof ep, &to);
    if (send && world && send_events && !send_light) coop_sendto(sock, &vp, (int)sizeof vp, &to);
    for (int k = 0; k < 2; k++)
        if (send && world && op[k].count && !send_light) coop_sendto(sock, &op[k], (int)sizeof op[k], &to);
    if (send && send_astree) coop_sendto(sock, &ap, (int)sizeof ap, &to);
    if (send && send_pose) coop_sendto(sock, &rp, (int)sizeof rp, &to);
    if (send && world && send_fauna && !send_light) coop_sendto(sock, &fp, (int)sizeof fp, &to);
}

// The environment's config (the launchers and test scripts): SAVAGEWIND_COOP_PORT / _PEER / _CODE / _NAME.
bool coop_net_env_config(CoopNetConfig *c) {
    const char *port_s = getenv("SAVAGEWIND_COOP_PORT"), *peer_s = getenv("SAVAGEWIND_COOP_PEER");
    memset(c, 0, sizeof *c);
    if ((!port_s || !*port_s) && (!peer_s || !*peer_s)) return false;
    bool join = peer_s && *peer_s;
    c->mode = join ? COOP_MODE_JOIN : COOP_MODE_HOST;
    c->port = port_s && *port_s ? atoi(port_s) : (join ? 0 : 47000);
    if (join) snprintf(c->peer, sizeof c->peer, "%s", peer_s);
    const char *code = getenv("SAVAGEWIND_COOP_CODE"), *name = getenv("SAVAGEWIND_COOP_NAME");
    if (code) snprintf(c->code, sizeof c->code, "%s", code);
    if (name) snprintf(c->name, sizeof c->name, "%s", name);
    const char *room = getenv("SAVAGEWIND_COOP_ROOM");  // (a host's room name in the LAN list: tools/coop_bot -r)
    if (room && !join) coop_name_clean(room, c->room_name);
    return true;
}

static bool env_driven;
static CoopNetConfig last_config;  // (coop_net_config)
static char room_code[sizeof ((CoopNetConfig *)0)->code];
#ifdef __ANDROID__
JNIEXPORT jbyteArray JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeRoomCode(JNIEnv *env, jclass cls, jlong session) {
    (void)cls;
    char code[sizeof room_code] = {0};
    pthread_mutex_lock(&lock);
    if (running && !pc_mode && (uint64_t)session == local_session) memcpy(code, room_code, sizeof code);
    pthread_mutex_unlock(&lock);
    jsize len = (jsize)strlen(code);
    jbyteArray out = len ? (*env)->NewByteArray(env, len) : NULL;
    if (out) (*env)->SetByteArrayRegion(env, out, 0, len, (const jbyte *)code);
    for (volatile char *p = code; p < code + sizeof code; p++) *p = 0;
    return out;
}
#endif

static int local_join_port;
static bool beacon_ok;  // (host) announce the room on the LAN: not a loopback / split-screen room
static char room_name[COOP_NAME_LEN];  // (host) the room's name in the beacon ("" the host's name)
const char *coop_net_room_name(void) { return room_name; }
static int bound_port;  // the UDP port the room listens on
static bool name_taken, removed_by_host;  // refusal kept until the next explicit start
static bool split_room;
const char *coop_net_room_code(void) { return running && host_mode ? room_code : ""; }
int coop_net_local_join_port(void) { return running && host_mode ? local_join_port : 0; }
bool coop_net_split_room(void) { return running && split_room; }

static bool random_bytes(void *out, size_t n) {
#ifdef _WIN32
    unsigned char *p = out;
    while (n) {
        unsigned int value;
        if (rand_s(&value)) return false;
        size_t take = n < sizeof value ? n : sizeof value;
        memcpy(p, &value, take);
        p += take;
        n -= take;
    }
    return true;
#else
    FILE *rng = fopen("/dev/urandom", "rb");
    if (!rng) return false;
    bool ok = fread(out, 1, n, rng) == n;
    fclose(rng);
    return ok;
#endif
}
static char start_error[160];
bool coop_net_env_driven(void) { return running && env_driven; }
static void reap_refused(void);
const char *coop_net_error(void) { reap_refused(); return start_error; }
bool coop_menu_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_MENU") && !strcmp(getenv("SAVAGEWIND_COOP_MENU"), "0"));
    return on;
}

void coop_net_init(void) {
    CoopNetConfig c;
    if (!coop_net_env_config(&c)) return;
    if (coop_net_start(&c)) env_driven = true;
}

#include "coop_stun.inc"

static void reap_refused(void);
bool coop_net_start(const CoopNetConfig *cfg) {
    reap_refused();  // (a refused guest's stopped network is cleaned up first)
    start_error[0] = 0;
    name_taken = removed_by_host = false, refuse_pending = 0;
    if (running) { snprintf(start_error, sizeof start_error, "already started"); return false; }
    {   // (PC compatibility mode: fixed for this network from here)
        const char *pc = getenv("SAVAGEWIND_COOP_PC"), *q = getenv("SAVAGEWIND_COOP_PC_QUIRKS");
        pc_mode = pc_wanted || (pc && !strcmp(pc, "1"));
        pc_quirks = pc_mode && q && !strcmp(q, "1");
        memset(pc_arrows, 0, sizeof pc_arrows), pc_host_hp = pc_host_revive = -1, host_enemy_hp = -1;
        host_ehp_players = 0, local_ehp_players = 1, room_serial++;
        memset(pc_seen, 0, sizeof pc_seen), memset(pc_ver, 0, sizeof pc_ver), pc_ver_last = 0;
        const char *only = getenv("SAVAGEWIND_COOP_PC_ONLY");
        pc_only = pc_quirks && only && PC_VERSION(atoi(only)) ? (uint8_t)atoi(only) : 0;
    }
    if (!cfg || (cfg->mode != COOP_MODE_HOST && cfg->mode != COOP_MODE_JOIN)) {
        snprintf(start_error, sizeof start_error, "solo: nothing to start");
        return false;
    }
    const char *peer_s = cfg->mode == COOP_MODE_JOIN ? cfg->peer : "";
    if (cfg->mode == COOP_MODE_JOIN && !*peer_s) { snprintf(start_error, sizeof start_error, "no host address"); return false; }
    // Unique boot identity, not an authentication secret. Use only a trusted LAN/VPN.
#ifdef _WIN32
    local_session = plat_now_ns() ^ ((uint64_t)GetCurrentProcessId() << 32);
#else
    local_session = plat_now_ns() ^ ((uint64_t)getpid() << 32);
#endif
    uint64_t session_rnd = 0;  // (hard to guess too: it is what the others echo to show they hear us)
    if (random_bytes(&session_rnd, sizeof session_rnd)) local_session ^= session_rnd;
    if (!local_session) local_session = 1;
#ifdef _WIN32
    static bool wsa_up;
    WSADATA wsa;
    if (!wsa_up && WSAStartup(MAKEWORD(2, 2), &wsa)) {
        LOG("[coop] Winsock initialization failed\n");
        snprintf(start_error, sizeof start_error, "network unavailable");
        return false;
    }
    wsa_up = true;
#endif
    int port = cfg->port;
    have_peer = false;
    // The host's address: "<ip>[:<port>]", a name, "[<ipv6>]:<port>", or an invite code (a list of candidates to probe)
    struct sockaddr_storage peer_ss;
    Invite invite;
    bool by_invite = false;
    memset(&peer_ss, 0, sizeof peer_ss);
    if (*peer_s) {
        if (!pc_mode && coop_net_is_invite(peer_s)) {
            by_invite = invite_from_text(peer_s, &invite) && !invite.reply;
            if (!by_invite) {
                snprintf(start_error, sizeof start_error, "that is a reply code, not an invite code");
                return false;
            }
        } else {
            char host[128];
            int pport;
            if (!split_hostport(peer_s, host, sizeof host, &pport, 47000) || !resolve_any(host, &peer_ss)) {
                LOG("[coop] SAVAGEWIND_COOP_PEER: \"%.100s\" is not an address\n", peer_s);
                snprintf(start_error, sizeof start_error, "\"%.100s\" is not an address", peer_s);
                return false;
            }
            if (peer_ss.ss_family == AF_INET) ((struct sockaddr_in *)&peer_ss)->sin_port = htons((uint16_t)pport);
            else ((struct sockaddr_in6 *)&peer_ss)->sin6_port = htons((uint16_t)pport);
        }
    }
    host_mode = !*peer_s;
    guest_mixed = false, guest_room_status_seq = 0;
    if (host_mode && !pc_quirks) pc_mode = false;
    enemy_generation = host_mode ? local.bloodmoon : 0;
    guest_challenge = 0;
    if (host_mode && !random_bytes(challenge_key, sizeof challenge_key)) {
        snprintf(start_error, sizeof start_error, "network challenge generation failed");
        return false;
    }
    my_id = -1, partner_pid = -1;
    if (host_mode) my_id = 0;     // (56) the host is player 0; its world partner is its first guest
    else partner_pid = 0;         // a guest's partner is the host (until the host says we are an extra guest)
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    const char *bind_ip = cfg->loopback ? "127.0.0.1" : getenv("SAVAGEWIND_COOP_BIND");
    if (host_mode && bind_ip && *bind_ip && inet_pton(AF_INET, bind_ip, &a.sin_addr) != 1) {
        snprintf(start_error, sizeof start_error, "invalid IPv4 bind address");
        return false;
    }
    const char *open_room = getenv("SAVAGEWIND_COOP_OPEN");
    const char *code = cfg->code + strspn(cfg->code, " \t");
    if (by_invite && !*code) code = invite.code;  // (an invite carries the room code)
    size_t code_len = strlen(code);
    while (code_len && strchr(" \t\r\n", code[code_len - 1])) code_len--;
    snprintf(room_code, sizeof room_code, "%.*s", (int)code_len, code);
    if (host_mode && !room_code[0] && !cfg->open_room && (ntohl(a.sin_addr.s_addr) >> 24) != 127 &&
        (!open_room || strcmp(open_room, "1"))) {
        static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        unsigned char bytes[8];
        if (!random_bytes(bytes, sizeof bytes)) {
            snprintf(start_error, sizeof start_error, "room code generation failed");
            return false;
        }
        for (size_t i = 0; i < sizeof bytes; i++) room_code[i] = alphabet[bytes[i] & 31];
        room_code[sizeof bytes] = 0;
    }
    accept_pc = host_mode && room_code[0] && !cfg->loopback;
    code_key_init(room_code);
    sim_init();
    coop_net_set_name(cfg->name);
    // IPv6 dual stack unless the room is for this PC / one interface only (or SAVAGEWIND_COOP_V4ONLY=1)
    sock_v6 = false;
    sock = COOP_BAD_SOCKET;
    const char *v4only = getenv("SAVAGEWIND_COOP_V4ONLY");
    if (!pc_mode && !cfg->loopback && !(host_mode && bind_ip && *bind_ip) && !(v4only && !strcmp(v4only, "1"))) {  // (a PC: IPv4 only)
        CoopSocket s6 = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (s6 != COOP_BAD_SOCKET) {
            int off = 0;
            struct sockaddr_in6 b6;
            memset(&b6, 0, sizeof b6);
            b6.sin6_family = AF_INET6, b6.sin6_port = htons((uint16_t)port);  // (in6addr_any)
            if (setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off) == 0 &&
                bind(s6, (struct sockaddr *)&b6, sizeof b6) == 0)
                sock = s6, sock_v6 = true;
            else coop_close(s6);
        }
    }
    if (!sock_v6) {
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == COOP_BAD_SOCKET) { LOG("[coop] no UDP socket\n"); snprintf(start_error, sizeof start_error, "no UDP socket"); return false; }
        if (bind(sock, (struct sockaddr *)&a, sizeof a)) {
            LOG("[coop] cannot listen on UDP port %d\n", port);
            snprintf(start_error, sizeof start_error, "UDP port %d is in use", port);
            coop_close(sock);
            sock = COOP_BAD_SOCKET;
            return false;
        }
    }
    struct sockaddr_storage bound;
    socklen_t addr_len = sizeof bound;
    if (!getsockname(sock, (struct sockaddr *)&bound, &addr_len))
        port = ntohs(bound.ss_family == AF_INET6 ? ((struct sockaddr_in6 *)&bound)->sin6_port : ((struct sockaddr_in *)&bound)->sin_port);
    // the host's address as the rest of the file sees it (a true IPv6 one: a book entry), or the invite's candidates
    wire_plain_env = pc_mode || (getenv("SAVAGEWIND_COOP_PLAIN") && !strcmp(getenv("SAVAGEWIND_COOP_PLAIN"), "1"));  // (a PC speaks the unpacked form only)
    wire_frag_max = WIRE_FRAG_MAX;
    if (getenv("SAVAGEWIND_COOP_WIRE_FRAG")) {  // (tests only)
        int f = atoi(getenv("SAVAGEWIND_COOP_WIRE_FRAG"));
        if (f >= 16 && f <= WIRE_FRAG_MAX) wire_frag_max = f;
    }
    memset(wire_form, 0, sizeof wire_form), memset(wire_asm, 0, sizeof wire_asm);
    book_clear();
    bool peer_ok = true;
    if (by_invite) {
        peer_ok = probe_begin(&invite);
        if (!peer_ok) snprintf(start_error, sizeof start_error, "this invite has no address this network can reach");
    } else if (*peer_s) {
        memset(&peer, 0, sizeof peer);
        if (pc_mode && peer_ss.ss_family != AF_INET) peer_ok = false, snprintf(start_error, sizeof start_error, "PC mode needs an IPv4 address (this name only has IPv6)");
        else if (peer_ss.ss_family == AF_INET) peer = *(struct sockaddr_in *)&peer_ss;
        else if (sock_v6) peer_ok = book_add((struct sockaddr_in6 *)&peer_ss, 0, &peer);
        else peer_ok = false, snprintf(start_error, sizeof start_error, "this network has no IPv6");
        have_peer = peer_ok;
    }
    if (!peer_ok) {
        coop_close(sock);
        sock = COOP_BAD_SOCKET, sock_v6 = false;
        return false;
    }
    local_join_port = host_mode && (sock_v6 || a.sin_addr.s_addr == htonl(INADDR_ANY) ||
                      a.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) ? port : 0;
    split_room = cfg->loopback;
    bound_port = port;
    beacon_ok = host_mode && !pc_mode && !cfg->loopback && (ntohl(a.sin_addr.s_addr) >> 24) != 127;
    coop_name_clean(host_mode ? cfg->room_name : "", room_name);  // (the beacon's name: the menu's room name)
    if (beacon_ok) {  // (the LAN room beacon goes out of this socket)
        int one = 1;
        setsockopt(sock, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    }
    stop_req = false;
    sent_weather = sent_moon_day = 0;
    if (pthread_create(&net_tid, NULL, net_thread, NULL)) {
        LOG("[coop] no network thread\n");
        snprintf(start_error, sizeof start_error, "no network thread");
        coop_close(sock);
        sock = COOP_BAD_SOCKET;
        return false;
    }
    running = true;
    last_config = *cfg;
    // (coop-upnp) a host others reach from the internet: the router is asked to forward the port (background)
    if (host_mode && !split_room && (ntohl(a.sin_addr.s_addr) >> 24) != 127) coop_upnp_start(port);
    LOG("[coop] UDP port %d%s, peer %s, %s\n", port, sock_v6 ? " (IPv6 + IPv4)" : "",
        by_invite ? "(invite code: probing its addresses)" : have_peer ? peer_s : "(waiting for one)",
        room_code[0] ? "join code set" : "no join code");
    if (local_name[0]) LOG("[coop] our name: \"%s\"\n", local_name);
    return true;
}

// The thread ends, the socket closes, and every player is forgotten; a later coop_net_start begins a new session
// (the others see a restarted player). The game side keeps its avatars until the reboot that follows (co-op menu).
void coop_net_stop(void) {
    if (!running) return;
    coop_upnp_stop();
    // (the others are told: our state with no area and no world, a few times, so our Link leaves their games at once)
    pthread_mutex_lock(&lock);
    local.area = 0, local.flags &= ~COOP_FLAG_IN_WORLD;
    pthread_mutex_unlock(&lock);
    struct timespec bye = {0, 160000000};
    nanosleep(&bye, NULL);
    stop_req = true;
    pthread_join(net_tid, NULL);
    pthread_mutex_lock(&lock);
    running = false, env_driven = false, beacon_ok = false, refuse_pending = false;
    coop_close(sock);
    sock = COOP_BAD_SOCKET, sock_v6 = false;
    inet_stop();
    xfer_stop();
#ifdef __ANDROID__
    memset(voice, 0, sizeof voice);
    atomic_store(&voice_active, false);
#endif
    // (2026-11-30: nothing stays retired. The next start has a session of its own, which every datagram must echo, and a
    // host asks a new guest for its challenge: delayed packets are refused anyway - while the same host, or the same guest,
    // is met again after a reboot in this process, and was refused for good.)
    memset(retired, 0, sizeof retired);
    memset(refused, 0, sizeof refused);
    memset(remove_requested, 0, sizeof remove_requested);
    for (int g = 0; g < COOP_MAX_PLAYERS; g++) view_reset(g);
    memset(conn, 0, sizeof conn);
    world_reset();
    have_peer = false, host_mode = false, peer_session = 0;
    enemy_generation = 0;
    my_id = -1, partner_pid = -1, guest_partner = true, guest_world_all = false, players_mask = 0;
    sent = received = 0;
    remote_hour = -1, remote_hour_ns = 0;
    memset(relay_last_ns, 0, sizeof relay_last_ns);
    room_code[0] = 0;
    pthread_mutex_unlock(&lock);
    LOG("[coop] network stopped (left the co-op session)\n");
}

// What the network was started with; a guest's `peer_addr`: the host's address it found (an invite: the one that answered).
bool coop_net_config(CoopNetConfig *out, char *peer_addr, size_t cap) {
    pthread_mutex_lock(&lock);
    bool ok = running;
    if (ok) {
        *out = last_config;
        out->port = bound_port;
        snprintf(out->code, sizeof out->code, "%s", room_code);
        memcpy(out->name, local_name, sizeof out->name);
        snprintf(peer_addr, cap, "%s", !host_mode && have_peer ? addr_str(&peer) : "");
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

// ---- (BOTWRecompAndroid, 2026-11-28) a guest the host refused: stop the network, say why
static pthread_mutex_t reap_lock = PTHREAD_MUTEX_INITIALIZER;
static void reap_refused(void) {
    if (!refuse_pending) return;
    pthread_mutex_lock(&reap_lock);
    if (refuse_pending && running) {
        int why = refuse_pending;
        coop_net_stop();  // join the network thread and forget the session
        name_taken = why == COOP_REFUSE_NAME_TAKEN;
        removed_by_host = why == COOP_REFUSE_REMOVED;
        snprintf(start_error, sizeof start_error, "%s",
                 removed_by_host ? "The host removed you from the room." : "That name is already in use in this room");
    }
    refuse_pending = false;
    pthread_mutex_unlock(&reap_lock);
}
bool coop_net_name_taken(void) {
    reap_refused();
    return name_taken;
}
bool coop_net_was_removed(void) {
    reap_refused();
    return removed_by_host;
}

// ---- (BOTWRecompAndroid, 2026-11-28) LAN room discovery
#ifdef __ANDROID__
void plat_multicast_lock(bool on);  // runtime/platform/android.c: WifiManager.MulticastLock, needed to hear broadcasts
#endif
#define BEACON_EVERY_NS 1000000000ull
#define ROOM_LIVE_NS 4000000000ull
#define DISC_ROOMS 16

// (host, net thread) Once a second, while there is room for another player: the room's beacon, UDP broadcast to
// 255.255.255.255:COOP_DISCOVERY_PORT. SAVAGEWIND_COOP_BEACON_TO=<ipv4> (tests only: WSL2 does not loop broadcasts
// back) sends it there too.
static void send_beacon(uint64_t now) {
    static uint64_t next_ns;
    if (now < next_ns) return;
    next_ns = now + BEACON_EVERY_NS;
    CoopBeacon b;
    memset(&b, 0, sizeof b);
    pthread_mutex_lock(&lock);
    bool ok = running && host_mode && beacon_ok && bound_port > 0 && bound_port < 65536;
    int players = 0;
    if (ok) {
        uint8_t m = players_now(now);
        for (int i = 0; i < COOP_MAX_PLAYERS; i++) players += (m >> i) & 1;
        ok = players < room_max();
        b.magic = COOP_BEACON_MAGIC, b.version = COOP_VERSION_OWN, b.players = (uint8_t)players;
        b.max_players = (uint8_t)room_max(), b.flags = room_code[0] ? COOP_BEACON_CODE : 0;
        b.port = (uint16_t)bound_port;
        memcpy(b.name, room_name[0] ? room_name : local_name, COOP_NAME_LEN);  // (the same field: older listeners show it too)
    }
    pthread_mutex_unlock(&lock);
    if (!ok) return;
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET, to.sin_port = htons(COOP_DISCOVERY_PORT), to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    raw_sendto(sock, &b, (int)sizeof b, &to);  // (a dual-stack socket: through ::ffff:255.255.255.255)
    const char *extra = getenv("SAVAGEWIND_COOP_BEACON_TO");
    if (extra && *extra && inet_pton(AF_INET, extra, &to.sin_addr) == 1)
        raw_sendto(sock, &b, (int)sizeof b, &to);
}

typedef struct {
    bool used;
    uint32_t ip;     // network order
    CoopRoom room;
    uint64_t at_ns;  // last beacon
} DiscRoom;
static pthread_mutex_t disc_lock = PTHREAD_MUTEX_INITIALIZER;
static DiscRoom disc_room[DISC_ROOMS];
static CoopSocket disc_sock = COOP_BAD_SOCKET;
static pthread_t disc_tid;
static bool disc_on;
static volatile bool disc_stop;

// Untrusted input: every field is checked before it is kept.
static void disc_take(const unsigned char *w, int n, const struct sockaddr_in *from) {
    if (n != (int)sizeof(CoopBeacon)) return;
    CoopBeacon b;
    memcpy(&b, w, sizeof b);
    if (b.magic != COOP_BEACON_MAGIC || b.pad || (b.flags & ~COOP_BEACON_CODE) || b.port < 1024 ||
        b.max_players < 1 || b.max_players > COOP_MAX_PLAYERS || b.players < 1 || b.players > b.max_players ||
        !memchr(b.name, 0, COOP_NAME_LEN) || !coop_name_ok(b.name))
        return;
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&disc_lock);
    int slot = -1, oldest = 0;
    for (int i = 0; i < DISC_ROOMS; i++) {
        if (disc_room[i].used && disc_room[i].ip == from->sin_addr.s_addr && disc_room[i].room.port == b.port) { slot = i; break; }
        if (!disc_room[i].used) { if (slot < 0 || disc_room[slot].used) slot = i; }
        else if (disc_room[i].at_ns < disc_room[oldest].at_ns) oldest = i;
    }
    if (slot < 0) slot = oldest;
    DiscRoom *r = &disc_room[slot];
    memset(r, 0, sizeof *r);
    r->used = true, r->ip = from->sin_addr.s_addr, r->at_ns = now;
    memcpy(r->room.name, b.name, COOP_NAME_LEN);
    inet_ntop(AF_INET, &from->sin_addr, r->room.addr, sizeof r->room.addr);
    r->room.port = b.port, r->room.players = b.players, r->room.max_players = b.max_players;
    r->room.needs_code = (b.flags & COOP_BEACON_CODE) != 0, r->room.same_build = b.version == COOP_VERSION_OWN;
    pthread_mutex_unlock(&disc_lock);
}

static void *disc_thread(void *arg) {
    (void)arg;
    while (!disc_stop) {
        if (!sock_wait(disc_sock, 200)) continue;
        unsigned char w[128];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(disc_sock, (char *)w, sizeof w, 0, (struct sockaddr *)&from, &fl);
        if (n > 0 && from.sin_family == AF_INET) disc_take(w, n, &from);
    }
    return NULL;
}

void coop_net_discover(bool on) {
    if (on == disc_on) return;
    if (!on) {
        disc_stop = true;
        pthread_join(disc_tid, NULL);
        coop_close(disc_sock);
        disc_sock = COOP_BAD_SOCKET;
        disc_on = false;
        pthread_mutex_lock(&disc_lock);
        memset(disc_room, 0, sizeof disc_room);
        pthread_mutex_unlock(&disc_lock);
#ifdef __ANDROID__
        plat_multicast_lock(false);
#endif
        return;
    }
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return;
#endif
#ifdef __ANDROID__
    plat_multicast_lock(true);
#endif
    CoopSocket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    bool ok = s != COOP_BAD_SOCKET;
    if (ok) {
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
#ifdef SO_REUSEPORT
        setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char *)&one, sizeof one);
#endif
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_ANY), a.sin_port = htons(COOP_DISCOVERY_PORT);
        ok = bind(s, (struct sockaddr *)&a, sizeof a) == 0;
        if (!ok) LOG("[coop] cannot listen for rooms on UDP port %d\n", COOP_DISCOVERY_PORT);
    }
    disc_sock = s, disc_stop = false;
    if (ok && pthread_create(&disc_tid, NULL, disc_thread, NULL)) ok = false;
    if (!ok) {
        if (s != COOP_BAD_SOCKET) coop_close(s);
        disc_sock = COOP_BAD_SOCKET;
#ifdef __ANDROID__
        plat_multicast_lock(false);
#endif
        return;
    }
    disc_on = true;
}

int coop_net_rooms(CoopRoom *out, int max) {
    int n = 0;
    uint64_t now = plat_now_ns();
    uint64_t at[DISC_ROOMS];
    pthread_mutex_lock(&disc_lock);
    for (int i = 0; i < DISC_ROOMS && out && n < max; i++) {
        const DiscRoom *r = &disc_room[i];
        if (!r->used || now - r->at_ns > ROOM_LIVE_NS) continue;
        int k = n++;  // (insertion by newest first)
        while (k > 0 && at[k - 1] < r->at_ns) out[k] = out[k - 1], at[k] = at[k - 1], k--;
        out[k] = r->room, out[k].age_s = (now - r->at_ns) / 1e9, at[k] = r->at_ns;
    }
    pthread_mutex_unlock(&disc_lock);
    return n;
}
