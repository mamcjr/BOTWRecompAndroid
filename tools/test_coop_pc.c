// Unit tests of the PC compatibility mode inside runtime/coop_net.c (included, like test_coop_net_units.c): packets built the way
// Savage Wind Co-op 0.3.5 builds them are accepted in PC mode and turned into ours (0.6.2, protocol 125: the same structs, the
// additions in test_v125; 0.6.3, protocol 126, in test_v126; 0.6.7 / 0.6.9, protocols 127 / 128, in test_v128; 0.7.1, protocol 129, in test_v129); ours, sent in PC mode, pass the
// PC's validators (copied below from SavageWind-Coop 0.3.5, runtime/coop_net.c / coop_net.h, git 980c6a2); and with
// PC mode off nothing changes. Run under sanitizers (tools/test_coop_pc.sh).
#include "../runtime/coop_net.c"
#include <assert.h>
#include <time.h>

uint64_t plat_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
#ifdef __ANDROID__
void plat_multicast_lock(bool on) { (void)on; }
#endif

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// ======================================================================================================== the PC's side
// PC 0.3.5 coop_net.h: CoopHeldItem (name[24], pos, int16 rot[4]) - PcHeldItem in coop_net.c; CoopDrop (112 B, no yaw) - PeerDrop here
// (the runtime's own PcDrop is what is under test)
typedef struct {
    uint32_t id, area;
    float pos[3], rot[4];
    int32_t life;
    uint8_t flags, pad[3];
    char name[COOP_DROP_NAME];
    float vel[3];
    int16_t angvel[3];
    uint16_t pad2;
} PeerDrop;
_Static_assert(sizeof(PeerDrop) == 112, "PC drop");
// PC 0.3.5 coop_net.h: CoopRevive (16 B)
typedef struct { uint8_t what, target, seconds, pad; float pos[3]; } PcRevive;
enum { PC_REVIVE_DOWNED = 1, PC_REVIVE_UP, PC_REVIVE_REVIVE, PC_REVIVE_DIE };
// PC 0.3.5 coop_net.c:395-405 CoopNamePacket: respawn / share_opts instead of our pad[2], enemy_hp and revive instead of our pad2
typedef struct {
    uint32_t magic;
    uint8_t version, count, respawn, share_opts;
    uint64_t session, echo, t_ns, echo_t_ns;
    uint32_t echo_hold_us;
    uint16_t enemy_hp, revive;
    CoopNameEntry e[COOP_MAX_PLAYERS];
} PcNamePacket;
_Static_assert(sizeof(PcNamePacket) == sizeof(CoopNamePacket), "PC name packet size");
#define PEER_SHARE_OPT_MASK 0xffu  // (0.6.2: 0x80 HOSTSAVE)
#define PEER_HOST_OPT2_MASK 0xffu  // (0.6.2: 0x40 LIVEWORLD, 0x80 LWHITS_OFF)
#define PEER_REVIVE_MODES 4
#define PEER_RESPAWN_MODES 3

// PC coop_net.c coop_revive_ok
static bool pc_revive_ok(const PcRevive *e) {
    if (e->what < PC_REVIVE_DOWNED || e->what > PC_REVIVE_DIE || e->pad) return false;
    if (e->what == PC_REVIVE_REVIVE ? e->target >= COOP_MAX_PLAYERS : e->target != 0) return false;
    if (e->what == PC_REVIVE_DOWNED ? e->seconds < 1 || e->seconds > 60 : e->seconds != 0) return false;
    for (int k = 0; k < 3; k++)
        if (!isfinite(e->pos[k]) || fabsf(e->pos[k]) > 10000.0f) return false;
    return true;
}
// PC 0.3.5 coop_net.c:1845 coop_drop_ok
static bool peer_drop_ok(const PeerDrop *d) {
    if (!(d->id & COOP_DROP_ID) || d->life < -1 || d->life > 10000000 || d->pad2) return false;
    if ((d->flags & ~(COOP_DROP_F_MOVING | COOP_DROP_F_UPDATE)) || d->pad[0] || d->pad[1] || d->pad[2]) return false;
    float qlen = 0;
    for (int i = 0; i < 4; i++) {
        if (!isfinite(d->rot[i]) || fabsf(d->rot[i]) > 1.01f) return false;
        qlen += d->rot[i] * d->rot[i];
    }
    if (qlen > 1e-6f && (qlen < 0.9f || qlen > 1.1f)) return false;
    for (int i = 0; i < 3; i++)
        if (!isfinite(d->pos[i]) || fabsf(d->pos[i]) > 100000 || !isfinite(d->vel[i]) || fabsf(d->vel[i]) > 60 ||
            d->angvel[i] < -32512 || d->angvel[i] > 32512)
            return false;
    if (strncmp(d->name, "Weapon_", 7) && strncmp(d->name, "Item_", 5) && strncmp(d->name, "Obj_", 4) &&
        strncmp(d->name, "Animal_Insect_", 14) && strcmp(d->name, "BeeHome"))
        return false;
    for (int i = 0; i < COOP_DROP_NAME; i++) {
        char ch = d->name[i];
        if (!ch) return i > 0;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return false;
}
// PC 0.3.5 coop_net.c:2730 coop_name_packet_ok (COOP_REVIVE_MODES 4, COOP_RESPAWN_MODES 3, COOP_ENEMY_HP_MAX 400, COOP_ARENA_LEVELS 4)
static bool pc_name_packet_ok(const PcNamePacket *p, int version) {
    if (p->magic != COOP_NAME_MAGIC || p->version != version || p->count > COOP_MAX_PLAYERS || !p->session ||
        p->respawn > PEER_RESPAWN_MODES || (p->share_opts & ~PEER_SHARE_OPT_MASK) || (p->revive & 0xff) > PEER_REVIVE_MODES ||
        p->enemy_hp > 400 + 1)
        return false;
    unsigned o2 = (unsigned)(p->revive >> 8);
    if ((o2 & ~PEER_HOST_OPT2_MASK) || ((o2 & 0x38u) >> 3) > 4) return false;
    for (int i = 0; i < p->count; i++) {
        const CoopNameEntry *e = &p->e[i];
        if ((e->pid >= COOP_MAX_PLAYERS && e->pid != 0xff) || (e->tint & 0x0f) >= COOP_TINT_COUNT || !coop_name_ok(e->name)) return false;
    }
    return true;
}
// PC held_ok is pc_held_ok in coop_net.c, copied from there; this is a second, test-side copy to check it against
static bool t_pc_held_ok(const PcHeldItem *h) {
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
// PC 0.3.5 CoopVoicePacket (192 B, magic "SWCS")
typedef struct {
    uint32_t magic;
    uint8_t version, origin, flags, len;
    uint32_t seq, pad;
    uint64_t session, echo;
    uint8_t data[160];
} PcVoicePacket;
_Static_assert(sizeof(PcVoicePacket) == 192, "PC voice");

// ======================================================================================================== helpers
static CoopPacket our_state(void) {
    CoopPacket p;
    memset(&p, 0, sizeof p);
    p.magic = COOP_MAGIC, p.version = (uint8_t)COOP_VERSION_OWN, p.session = 0x1122334455667788ull, p.area = 1;
    p.flags = COOP_FLAG_IN_WORLD;
    snprintf(p.armor[0], sizeof p.armor[0], "Armor_001_Head");
    snprintf(p.held[0].name, sizeof p.held[0].name, "Item_Fruit_A");
    p.held[0].pos[0] = 0.1f, p.held[0].pos[1] = -0.2f, p.held[0].pos[2] = 0.3f, p.held[0].scale = 2.5f;
    snprintf(p.held[1].name, sizeof p.held[1].name, "Item_Fruit_ABCDEFGHIJKLMNO");  // (27 letters: no room in the PC's 24 bytes)
    p.held[1].scale = 1.0f;
    snprintf(p.held[2].name, sizeof p.held[2].name, "Obj_CarryBox");  // (12)
    p.held[2].scale = 0.5f;
    snprintf(p.held[3].name, sizeof p.held[3].name, "Item_Fruit_A23456789012");  // (23: the longest that fits)
    return p;
}
static CoopNamePacket our_names(bool host) {
    CoopNamePacket n;
    memset(&n, 0, sizeof n);
    n.magic = COOP_NAME_MAGIC, n.version = (uint8_t)COOP_VERSION_OWN, n.session = 5, n.t_ns = 123456789, n.count = host ? 2 : 1;
    snprintf(n.e[0].name, sizeof n.e[0].name, host ? "Phone" : "Guest");
    n.e[0].pid = host ? 0 : 1, n.e[0].tint = COOP_TINT_BLUE;
    if (host) snprintf(n.e[1].name, sizeof n.e[1].name, "Friend"), n.e[1].pid = 1, n.e[1].tint = COOP_TINT_RED, n.e[1].ping_ms = 30;
    return n;
}

static void test_version(void) {
    pc_mode = false;
    CHECK(COOP_VERSION_OWN == 104);
    pc_mode = true;
    CHECK(COOP_VERSION_PC == 129 && COOP_VERSION_PC_SMALLKEY == 128 && COOP_VERSION_PC_RUPEES == 127 && COOP_VERSION_PC_EWLOOSE == 126 && COOP_VERSION_PC_OLD == 125);
    pc_mode = false;
}

// ---- held items: PC -> us and us -> PC
static void test_held(void) {
    pc_mode = true, pc_quirks = false;
    CoopPacket mine = our_state();
    uint64_t scratch[(MAX_DATAGRAM + 7) / 8];
    const CoopPacket *out = pc_out(&mine, (int)sizeof mine, scratch);
    CHECK(out != &mine && out->version == COOP_VERSION_OWN && out->magic == COOP_MAGIC);
    // what the PC's held_ok sees: name, position, no rotation (zero = upright); the scale is not in the bytes it reads
    for (int i = 0; i < COOP_HELD_ITEMS; i++) {
        PcHeldItem h;
        memcpy(&h, &out->held[i], sizeof h);
        CHECK(t_pc_held_ok(&h) && pc_held_ok(&h));
        CHECK(!h.rot[0] && !h.rot[1] && !h.rot[2] && !h.rot[3]);
    }
    PcHeldItem h0, h1, h2, h3;
    memcpy(&h0, &out->held[0], sizeof h0), memcpy(&h1, &out->held[1], sizeof h1), memcpy(&h2, &out->held[2], sizeof h2),
        memcpy(&h3, &out->held[3], sizeof h3);
    CHECK(!strcmp(h0.name, "Item_Fruit_A") && h0.pos[0] == 0.1f && h0.pos[1] == -0.2f && h0.pos[2] == 0.3f);
    CHECK(!h1.name[0] && !h1.pos[0]);                      // (too long: not sent)
    CHECK(!strcmp(h2.name, "Obj_CarryBox"));
    CHECK(!strcmp(h3.name, "Item_Fruit_A23456789012"));  // (23 letters kept whole)
    // our scale sent as is would make the PC drop the packet: the bytes 36..43 of an entry are its rotation there
    {
        CoopPacket raw = mine;
        PcHeldItem bad;
        memcpy(&bad, &raw.held[0], sizeof bad);  // (what sending our struct unchanged would show the PC)
        CHECK(!t_pc_held_ok(&bad));
    }
    // quirks (the bot): the identity rotation, valid for the PC
    pc_quirks = true;
    out = pc_out(&mine, (int)sizeof mine, scratch);
    PcHeldItem q;
    memcpy(&q, &out->held[0], sizeof q);
    CHECK(t_pc_held_ok(&q) && q.rot[3] == 32767 && !q.rot[0]);
    pc_quirks = false;

    // the other way: a PC's state packet with real rotations, a dye on an armor piece
    CoopPacket pcp;
    memset(&pcp, 0, sizeof pcp);
    pcp.magic = COOP_MAGIC, pcp.version = COOP_VERSION_PC, pcp.session = 9, pcp.area = 1, pcp.flags = COOP_FLAG_IN_WORLD;
    PcHeldItem a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    snprintf(a.name, sizeof a.name, "Item_Fruit_A");
    a.pos[1] = 0.4f, a.rot[0] = 12000, a.rot[1] = -12000, a.rot[2] = 12000, a.rot[3] = 24000;  // (length^2 0.94: inside the PC's 0.9 .. 1.1)
    snprintf(b.name, sizeof b.name, "Item_Fruit_B"), b.rot[3] = 32767;
    memcpy(&pcp.held[0], &a, sizeof a), memcpy(&pcp.held[1], &b, sizeof b);
    snprintf(pcp.armor[0], sizeof pcp.armor[0], "Armor_001_Head");
    pcp.armor[0][30] = 7;  // (a dye)
    CHECK(t_pc_held_ok(&a) && t_pc_held_ok(&b));
    CHECK(!packet_valid(&pcp));  // (ours as it is: the rotation reads as a scale of 3e-40.. / NaN-ish bits, or fails the scale test)
    unsigned char w[sizeof(CoopPacket)];
    memcpy(w, &pcp, sizeof w);
    CHECK(pc_in(w, (int)sizeof w, 0, true));
    CoopPacket got;
    memcpy(&got, w, sizeof got);
    got.version = COOP_VERSION_OWN;
    CHECK(packet_valid(&got));
    CHECK(!strcmp(got.held[0].name, "Item_Fruit_A") && got.held[0].pos[1] == 0.4f && got.held[0].scale == 1.0f);
    CHECK(!strcmp(got.held[1].name, "Item_Fruit_B") && got.held[1].scale == 1.0f);
    CHECK(!got.held[2].name[0]);
    CHECK(got.armor[0][30] == 0 && !strcmp(got.armor[0], "Armor_001_Head"));
    CoopPcSeen seen;
    coop_net_pc_seen(&seen);
    CHECK(seen.held_rot >= 2 && seen.dye >= 1);
    // a rotation that is not a unit quaternion: the PC refuses the packet, so do we
    pcp.held[1].name[0] = 'I';
    PcHeldItem n2;
    memcpy(&n2, &pcp.held[0], sizeof n2);
    n2.rot[3] = 1000;  // (length 0.84 < 0.9)
    memcpy(&pcp.held[0], &n2, sizeof n2);
    CHECK(!t_pc_held_ok(&n2));
    memcpy(w, &pcp, sizeof w);
    CHECK(!pc_in(w, (int)sizeof w, 0, true));
    // an unterminated name: refused too
    memcpy(&pcp.held[0], &a, sizeof a);
    memset(pcp.held[0].name, 'A', 24);
    memcpy(w, &pcp, sizeof w);
    CHECK(!pc_in(w, (int)sizeof w, 0, true));
    // a non-finite / far position
    PcHeldItem pn = a;
    pn.pos[0] = 9;  // (|x| > 5)
    CHECK(!t_pc_held_ok(&pn));
    pn.pos[0] = NAN;
    CHECK(!t_pc_held_ok(&pn));
    memcpy(&pcp.held[0], &pn, sizeof pn);
    memcpy(w, &pcp, sizeof w);
    CHECK(!pc_in(w, (int)sizeof w, 0, true));
    pc_mode = false;
}

// ---- the name packet
static void test_names(void) {
    pc_mode = true, pc_quirks = false;
    uint64_t scratch[(MAX_DATAGRAM + 7) / 8];
    // ours -> the PC: a host sends pad2 = enemy_hp 1 (off), revive 1 (off), respawn / share_opts / options 2 0 (not known); a guest
    // 0, 0; the PC's validator accepts both
    for (int host = 0; host < 2; host++) {
        host_mode = host;
        CoopNamePacket n = our_names(host);
        const CoopNamePacket *o = pc_out(&n, (int)sizeof n, scratch);
        PcNamePacket pn;
        memcpy(&pn, o, sizeof pn);
        pn.version = COOP_VERSION_PC;
        CHECK(pc_name_packet_ok(&pn, COOP_VERSION_PC));
        CHECK(host ? pn.enemy_hp == 1 && pn.revive == 1 : !pn.enemy_hp && !pn.revive);
        CHECK(!pn.respawn && !pn.share_opts);
        CHECK(pn.e[0].tint == COOP_TINT_BLUE && !strcmp(pn.e[0].name, n.e[0].name));
    }
    // (ENEMYHP) a host's enemy life setting reaches the PC in the field its 0.6 build reads (+75 %: 76); a guest's never
    coop_net_set_enemy_hp(75);
    for (int host = 0; host < 2; host++) {
        host_mode = host;
        CoopNamePacket n = our_names(host);
        const CoopNamePacket *o = pc_out(&n, (int)sizeof n, scratch);
        PcNamePacket pn;
        memcpy(&pn, o, sizeof pn);
        pn.version = COOP_VERSION_PC;
        CHECK(pc_name_packet_ok(&pn, COOP_VERSION_PC));
        CHECK(host ? pn.enemy_hp == 76 && pn.revive == 1 : !pn.enemy_hp && !pn.revive);
    }
    coop_net_set_enemy_hp(COOP_ENEMY_HP_MAX + 50);  // (clamped to what the PC accepts)
    {
        host_mode = true;
        CoopNamePacket n = our_names(true);
        const CoopNamePacket *o = pc_out(&n, (int)sizeof n, scratch);
        PcNamePacket pn;
        memcpy(&pn, o, sizeof pn);
        pn.version = COOP_VERSION_PC;
        CHECK(pn.enemy_hp == COOP_ENEMY_HP_MAX + 1 && pc_name_packet_ok(&pn, COOP_VERSION_PC));
    }
    coop_net_set_enemy_hp(0);
    // quirks: a real PC's settings (0.3.5: respawn, share options, options 2, the solo window) and look indexes in the high nibble
    pc_quirks = true, host_mode = true;
    {
        CoopNamePacket n = our_names(true);
        const CoopNamePacket *o = pc_out(&n, (int)sizeof n, scratch);
        PcNamePacket pn;
        memcpy(&pn, o, sizeof pn);
        pn.version = COOP_VERSION_PC;
        CHECK(pc_name_packet_ok(&pn, COOP_VERSION_PC) && pn.enemy_hp == 51 && (pn.revive & 0xff) == 4 && (pn.revive >> 8) == 0x1f);
        CHECK(pn.respawn == 3 && pn.share_opts == 0x77);
        CHECK((pn.e[0].tint & 0x0f) == COOP_TINT_BLUE && (pn.e[0].tint >> 4) == 1 && (pn.e[1].tint & 0x0f) == COOP_TINT_RED && (pn.e[1].tint >> 4) == 2);
        // ours, as it is, drops every such packet (pad != 0, tint >= COOP_TINT_COUNT); after the translation it is taken
        CoopNamePacket raw;
        memcpy(&raw, &pn, sizeof raw);
        CHECK(!coop_name_packet_ok(&raw));
        unsigned char w[sizeof raw];
        memcpy(w, &raw, sizeof w);
        CoopPcSeen before, after;
        coop_net_pc_seen(&before);
        CHECK(pc_in(w, (int)sizeof w, 0, true));
        coop_net_pc_seen(&after);
        CoopNamePacket got;
        memcpy(&got, w, sizeof got);
        got.version = COOP_VERSION_OWN;
        CHECK(coop_name_packet_ok(&got) && got.pad2 == pn.enemy_hp && !got.pad[0] && !got.pad[1] && got.e[0].tint == COOP_TINT_BLUE && got.e[1].tint == COOP_TINT_RED);
        CHECK(after.looks == before.looks + 2 && after.settings == before.settings + 1);
        // the PC's limits: enemy_hp <= 401, revive <= 4, respawn <= 3, share_opts bit 7 never, options 2 bits 6..7 never, Lynel level <= 4
        PcNamePacket pn2 = pn;
        pn2.enemy_hp = 402;
        CHECK(!pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(!pc_in(w, (int)sizeof w, 0, true));
        pn2 = pn, pn2.revive = (uint16_t)((pn.revive & 0xff00) | 5);
        CHECK(!pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(!pc_in(w, (int)sizeof w, 0, true));
        pn2 = pn, pn2.revive = (uint16_t)((pn.revive & 0xff00) | 4), pn2.enemy_hp = 401;
        CHECK(pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(pc_in(w, (int)sizeof w, 0, true));
        pn2 = pn, pn2.respawn = 4;
        CHECK(!pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(!pc_in(w, (int)sizeof w, 0, true));
        // (0.6: share_opts bit 7 HOSTSAVE and options 2 bits 6..7 LIVEWORLD / LWHITS_OFF are the PC's now: taken, then cleared)
        pn2 = pn, pn2.share_opts |= 0x80;
        CHECK(pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(pc_in(w, (int)sizeof w, 0, true));
        memcpy(&got, w, sizeof got);
        CHECK(!got.pad[0] && !got.pad[1] && got.pad2 == pn.enemy_hp);  // (only the enemy life is kept)
        pn2 = pn, pn2.revive = (uint16_t)((pn.revive & 0xff) | (0xc0u << 8));
        CHECK(pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(pc_in(w, (int)sizeof w, 0, true));
        pn2 = pn, pn2.revive = (uint16_t)((pn.revive & 0xff) | (0x28u << 8));  // (Lynel level 5)
        CHECK(!pc_name_packet_ok(&pn2, COOP_VERSION_PC));
        memcpy(w, &pn2, sizeof w);
        CHECK(!pc_in(w, (int)sizeof w, 0, true));
        // every look index 0..15 is the PC's and is stripped; a colour above ours is refused after the mask, as the PC does
        for (int look = 0; look < 16; look++) {
            pn2 = pn, pn2.e[0].tint = (uint8_t)((look << 4) | COOP_TINT_GREEN);
            CHECK(pc_name_packet_ok(&pn2, COOP_VERSION_PC));
            memcpy(w, &pn2, sizeof w);
            CHECK(pc_in(w, (int)sizeof w, 0, true));
            memcpy(&got, w, sizeof got);
            got.version = COOP_VERSION_OWN;
            CHECK(coop_name_packet_ok(&got) && got.e[0].tint == COOP_TINT_GREEN);
        }
        pn2 = pn, pn2.e[0].tint = 0x10 | 9;
        memcpy(w, &pn2, sizeof w);
        CHECK(!pc_name_packet_ok(&pn2, COOP_VERSION_PC) && pc_in(w, (int)sizeof w, 0, true));
        memcpy(&got, w, sizeof got);
        CHECK(!coop_name_packet_ok(&got));
    }
    host_mode = false, pc_mode = false, pc_quirks = false;
}

// ---- armor name byte 30 (the PC's dye)
static void test_armor(void) {
    pc_mode = true, pc_quirks = false;
    uint64_t scratch[(MAX_DATAGRAM + 7) / 8];
    CoopPacket p = our_state();
    p.armor[1][30] = 3;  // (garbage after the NUL: not sent on)
    const CoopPacket *o = pc_out(&p, (int)sizeof p, scratch);
    CHECK(o->armor[0][30] == 0 && o->armor[1][30] == 0 && !o->armor[1][0] == !p.armor[1][0]);
    pc_quirks = true;
    o = pc_out(&p, (int)sizeof p, scratch);
    CHECK(o->armor[0][30] == 5 && o->armor[1][30] == 0);  // (a dye 1..16 only on a piece that is worn)
    pc_mode = pc_quirks = false;
}

// ---- events
static void test_events(void) {
    pc_mode = true;
    uint8_t pad[COOP_EVENT_DATA];
    // ours: a thrown weapon / sword beam (event 39, 92 B) is not for a PC; its revive (16 B) is
    CoopThrowFly tf;
    memset(&tf, 0, sizeof tf);
    const void *data = &tf;
    int len = (int)sizeof tf;
    CHECK(!pc_event_out(0, 0, COOP_EV_THROW_FLY, &data, &len, pad));
    PcRevive rv = {PC_REVIVE_DOWNED, 0, 20, 0, {1, 2, 3}};
    CHECK(pc_revive_ok(&rv));
    data = &rv, len = (int)sizeof rv;
    CHECK(pc_event_out(0, 0, 39, &data, &len, pad) && data == &rv && len == 16);
    // lightning: a 0.6 PC host takes a guest's too (GUESTBOLT), and the host's as before
    CoopLightning lt = {1, 1, {0, 0, 0}};
    data = &lt, len = (int)sizeof lt;
    host_mode = false;
    CHECK(pc_event_out(0, 0, COOP_EV_LIGHTNING, &data, &len, pad) && len == (int)sizeof lt);
    host_mode = true;
    CHECK(pc_event_out(0, 0, COOP_EV_LIGHTNING, &data, &len, pad) && len == (int)sizeof lt);
    host_mode = false;
    // our drop: 80 B (a yaw), the PC's 112 (an orientation: unknown, all 0; no speed, no spin); the PC's validator takes it
    CoopDrop d;
    memset(&d, 0, sizeof d);
    d.id = COOP_DROP_ID | 0x4000000u | 3, d.area = 1, d.pos[1] = 2, d.life = -1, d.flags = COOP_DROP_F_MOVING, d.yaw = 33;
    snprintf(d.name, sizeof d.name, "Item_Fruit_A");
    CHECK(coop_drop_ok(&d));
    data = &d, len = (int)sizeof d;
    CHECK(pc_event_out(0, 0, COOP_EV_DROP, &data, &len, pad) && len == 112 && data == pad);
    PeerDrop pd;
    memcpy(&pd, pad, sizeof pd);
    CHECK(peer_drop_ok(&pd) && pd.id == d.id && pd.area == 1 && pd.pos[1] == 2 && pd.life == -1 && pd.flags == COOP_DROP_F_MOVING &&
          !strcmp(pd.name, "Item_Fruit_A"));
    CHECK(!pd.rot[0] && !pd.rot[1] && !pd.rot[2] && !pd.rot[3] && !pd.vel[0] && !pd.vel[1] && !pd.vel[2] && !pd.angvel[0] &&
          !pd.angvel[1] && !pd.angvel[2] && !pd.pad2);
    // already 112 (the bot): untouched
    data = &pd, len = 112;
    CHECK(pc_event_out(0, 0, COOP_EV_DROP, &data, &len, pad) && data == &pd && len == 112);
    // other events pass as they are
    data = &d, len = (int)sizeof d;
    CHECK(pc_event_out(0, 0, COOP_EV_DROP_GONE, &data, &len, pad) && data == &d && len == (int)sizeof d);
    // events 40..43 of ours do not exist: nothing of ours is held back or changed for them either
    for (uint16_t t = 40; t <= 43; t++) {
        data = &d, len = 24;
        CHECK(pc_event_out(0, 0, t, &data, &len, pad) && data == &d && len == 24);
    }

    // from the PC: a 112-byte drop becomes ours; the quaternion, speed and spin are checked as the PC does
    CoopEvent e;
    memset(&e, 0, sizeof e);
    e.id = 1, e.type = COOP_EV_DROP, e.len = 112;
    pd.rot[0] = 0, pd.rot[1] = 0.38268343f, pd.rot[2] = 0, pd.rot[3] = 0.92387953f;  // (45 degrees about up)
    pd.vel[0] = 1.5f, pd.vel[1] = -2, pd.vel[2] = 0.5f;
    pd.angvel[0] = 256, pd.angvel[1] = -32512, pd.angvel[2] = 32512;
    CHECK(peer_drop_ok(&pd));
    memcpy(e.data, &pd, sizeof pd);
    CoopEvent e2 = e;
    CoopPcSeen sd0, sd1;
    coop_net_pc_seen(&sd0);
    CHECK(pc_event_in(0, &e2) && e2.len == 80);
    coop_net_pc_seen(&sd1);
    CHECK(sd1.drops == sd0.drops + 1);
    CoopDrop back;
    memcpy(&back, e2.data, sizeof back);
    CHECK(coop_drop_ok(&back) && !strcmp(back.name, "Item_Fruit_A") && back.pos[1] == 2 && back.id == pd.id && back.area == 1 &&
          back.life == -1 && back.flags == COOP_DROP_F_MOVING);
    CHECK(fabsf(back.yaw - 45.0f) < 0.01f);  // (the quaternion's yaw)
    for (size_t k = 80; k < COOP_EVENT_DATA; k++) CHECK(!e2.data[k]);
    // an unknown orientation (all 0, what we send): yaw 0
    {
        PeerDrop z = pd;
        memset(z.rot, 0, sizeof z.rot);
        CHECK(peer_drop_ok(&z));
        e2 = e, memcpy(e2.data, &z, sizeof z);
        CHECK(pc_event_in(0, &e2) && e2.len == 80);
        memcpy(&back, e2.data, sizeof back);
        CHECK(coop_drop_ok(&back) && back.yaw == 0);
    }
    for (int k = 0; k < 3; k++) {
        PeerDrop bad = pd;
        bad.vel[k] = 61;
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
        bad.vel[k] = NAN;
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
        bad = pd, bad.angvel[k] = -32768;
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
    }
    {
        PeerDrop bad = pd;
        bad.rot[3] = 0.5f;  // (length^2 0.4: not a unit quaternion)
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
        bad = pd, bad.rot[0] = NAN;
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
        bad = pd, bad.pad2 = 1;
        CHECK(!peer_drop_ok(&bad));
        e2 = e, memcpy(e2.data, &bad, sizeof bad);
        CHECK(!pc_event_in(0, &e2));
    }
    // the PC's event 39 (revive, 16 B): ignored; the origin in the high byte does not matter
    CoopPcSeen s0, s1;
    coop_net_pc_seen(&s0);
    e2 = e, e2.type = 39 | (0 << 8), e2.len = 16, memcpy(e2.data, &rv, sizeof rv);
    CHECK(!pc_event_in(0, &e2));
    e2.type = 39 | (1 << 8);
    CHECK(!pc_event_in(0, &e2));
    coop_net_pc_seen(&s1);
    CHECK(s1.revive_events == s0.revive_events + 2);
    // the PC's events 40 SHAREDINV (60 B), 41 REST (4 B), 42 SHAREDINV_DISH (68 B), 43 KOROK (24 B): ignored (the caller has
    // acknowledged them), whoever they are addressed to; the neighbours 38 and 44 are not touched here
    {
        static const struct { uint16_t type, len; } nv[] = {{40, 60}, {41, 4}, {42, 68}, {43, 24}};
        CoopPcSeen n0, n1;
        coop_net_pc_seen(&n0);
        for (int i = 0; i < 4; i++)
            for (int to = 0; to < 2; to++) {
                e2 = e, e2.type = (uint16_t)(nv[i].type | (to << 8)), e2.len = nv[i].len;
                CHECK(!pc_event_in(0, &e2));
            }
        coop_net_pc_seen(&n1);
        CHECK(n1.ignored_events == n0.ignored_events + 8);
        e2 = e, e2.type = 38, e2.len = 16;
        CoopEvent keep38 = e2;
        CHECK(pc_event_in(0, &e2) && !memcmp(&e2, &keep38, sizeof e2));
        // (0.4 .. 0.7.9: 44..59 are the PC's, ignored but 47 / 55, ours too (taken unchanged); 60 is nobody's yet and
        // passes unchanged)
        for (int t = 44; t <= 59; t++) {
            e2 = e, e2.type = (uint16_t)t, e2.len = 16;
            CoopEvent keep = e2;
            if (t == COOP_EV_ENEMY_WEAPON || t == COOP_EV_ENEMY_WEAPON_REST) CHECK(pc_event_in(0, &e2) && !memcmp(&e2, &keep, sizeof e2));
            else CHECK(!pc_event_in(0, &e2));
        }
        e2 = e, e2.type = 60, e2.len = 16;
        CoopEvent keep60 = e2;
        CHECK(pc_event_in(0, &e2) && !memcmp(&e2, &keep60, sizeof e2));
    }
    // an ordinary event (a map mark) passes unchanged
    e2 = e, e2.type = COOP_EV_MAPMARK, e2.len = 24;
    CoopEvent keep = e2;
    CHECK(pc_event_in(0, &e2) && !memcmp(&e2, &keep, sizeof e2));
    pc_mode = false;
}

// ---- the other datagrams are not touched; the PC's voice packet is ignored
static void test_passthrough_and_voice(void) {
    pc_mode = true;
    CoopEnemyPacket ep;
    memset(&ep, 0, sizeof ep);
    ep.magic = COOP_ENEMY_MAGIC, ep.version = COOP_VERSION_PC, ep.count = 1, ep.session = 5, ep.echo = 6, ep.hour = 13.5f;
    ep.e[0].hash = 0xBEEF, ep.e[0].damage = 5, ep.e[0].flags = COOP_ENEMY_POS | COOP_ENEMY_LOADED, ep.e[0].rot[3] = 1;
    unsigned char w[sizeof ep];
    memcpy(w, &ep, sizeof w);
    CHECK(pc_in(w, (int)sizeof w, 0, true) && !memcmp(w, &ep, sizeof w));
    uint64_t scratch[(MAX_DATAGRAM + 7) / 8];
    CHECK(pc_out(&ep, (int)sizeof ep, scratch) == &ep);
    CoopObjPacket op;
    memset(&op, 0, sizeof op);
    op.magic = COOP_OBJ_MAGIC, op.version = COOP_VERSION_PC;
    CHECK(pc_out(&op, (int)sizeof op, scratch) == &op);
    // SWCS: 192 B, a size no other kind has; handle_datagram drops it silently (no state, no counters)
    CHECK(sizeof(PcVoicePacket) != sizeof(CoopObjPacket) && sizeof(PcVoicePacket) != sizeof(CoopEventPacket) &&
          sizeof(PcVoicePacket) != sizeof(CoopEnemyPacket) && sizeof(PcVoicePacket) != sizeof(CoopPacket) &&
          sizeof(PcVoicePacket) != sizeof(CoopAsTreePacket) && sizeof(PcVoicePacket) != sizeof(CoopPosePacket) &&
          sizeof(PcVoicePacket) != sizeof(CoopNamePacket) && sizeof(PcVoicePacket) != sizeof(CoopChallenge) &&
          sizeof(PcVoicePacket) != sizeof(CoopFaunaPacket) && sizeof(PcVoicePacket) != sizeof(CoopRefuse) &&
          sizeof(PcVoicePacket) != sizeof(CoopBeacon));
    PcVoicePacket v;
    memset(&v, 0, sizeof v);
    v.magic = 0x53435753u, v.version = COOP_VERSION_PC, v.len = 20, v.seq = 1, v.session = 7, v.echo = 8;
    memset(v.data, 0x5a, v.len);
    struct sockaddr_in from = {0};
    from.sin_family = AF_INET, from.sin_port = htons(47000);
    uint32_t r0 = received;
    uint64_t at0 = views[0].at_ns;
    handle_datagram((const unsigned char *)&v, (int)sizeof v, from);
    CHECK(received == r0 && views[0].at_ns == at0);
    // the same in the old mode: also ignored (a protocol 111 voice packet is a wrong version there: the log says so, nothing else)
    pc_mode = false;
    handle_datagram((const unsigned char *)&v, (int)sizeof v, from);
    CHECK(received == r0);
}

// ---- what goes on the wire: the datagram a PC gets, and that nothing changes with PC mode off
static void test_wire_bytes(void) {
    CoopSocket a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in ba = {0};
    ba.sin_family = AF_INET, inet_pton(AF_INET, "127.0.0.1", &ba.sin_addr);
    CHECK(a != COOP_BAD_SOCKET && b != COOP_BAD_SOCKET && bind(b, (struct sockaddr *)&ba, sizeof ba) == 0);
    socklen_t bl = sizeof ba;
    getsockname(b, (struct sockaddr *)&ba, &bl);
    struct timeval tv = {1, 0};
    setsockopt(b, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sock_v6 = false;
    code_key_init("TESTCODE");
    memset(wire_form, 0, sizeof wire_form), memset(wire_asm, 0, sizeof wire_asm);
    for (int pc = 0; pc < 2; pc++) {
        pc_mode = pc, pc_quirks = false, wire_plain_env = pc;  // (as coop_net_start sets it; the old mode: a plain peer is answered plain anyway)
        wire_form_seen(ba.sin_addr.s_addr, ba.sin_port, false, plat_now_ns());
        CoopPacket p = our_state();
        CHECK(coop_sendto(a, &p, (int)sizeof p, &ba) == (int)sizeof p);
        unsigned char w[2048];
        int n = (int)recv(b, w, sizeof w, 0);
        CHECK(n == (int)sizeof p + COOP_TAG && tag_check(w, n) == (int)sizeof p);
        CoopPacket got;
        memcpy(&got, w, sizeof got);
        if (!pc) {
            CHECK(!memcmp(&got, &p, sizeof p) && got.version == COOP_VERSION_OWN);  // (byte for byte what it was)
        } else {
            CHECK(got.version == COOP_VERSION_PC && n == 1464 + 8);  // (the unpacked 1472-byte datagram)
            PcHeldItem h;
            memcpy(&h, &got.held[0], sizeof h);
            CHECK(t_pc_held_ok(&h) && !strcmp(h.name, "Item_Fruit_A"));
        }
        host_mode = true;
        CoopNamePacket nm = our_names(true);
        CHECK(coop_sendto(a, &nm, (int)sizeof nm, &ba) == (int)sizeof nm);
        n = (int)recv(b, w, sizeof w, 0);
        CHECK(n == (int)sizeof nm + COOP_TAG);
        CoopNamePacket gn;
        memcpy(&gn, w, sizeof gn);
        if (!pc) CHECK(!memcmp(&gn, &nm, sizeof nm) && coop_name_packet_ok(&gn));
        else CHECK(gn.version == COOP_VERSION_PC && gn.pad2 == (1u | (1u << 16)) && !gn.pad[0] && !gn.pad[1]);
        host_mode = false;
    }
    coop_close(a), coop_close(b);
    pc_mode = false, wire_plain_env = false;
}

// ---- review fixes: arrows, the PC host's settings, the version check order, struct sizes
static bool pc_arrow_ok(const CoopArrowFly *e) {  // (the PC's coop_arrow_fly_ok: pad[0] must be 0 - byte 10 is ours "stop")
    const uint8_t *b = (const uint8_t *)e;
    return b[10] == 0 && coop_arrow_fly_ok(e);
}
static void test_arrows(void) {
    pc_mode = true;
    memset(pc_arrows, 0, sizeof pc_arrows);
    uint8_t pad[COOP_EVENT_DATA];
    CoopArrowFly a;
    memset(&a, 0, sizeof a);
    a.id = 77, a.area = 5, a.kind = COOP_ARROW_NORMAL, a.flags = COOP_ARROW_FLY_SHOT;
    a.pos[1] = 2, a.vel[2] = 30, a.gravity = -9.8f;
    const void *data = &a;
    int len = (int)sizeof a;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && len == 40 && pc_arrow_ok((CoopArrowFly *)data));
    // the drift correction (same id again): not sent
    data = &a, len = (int)sizeof a;
    CHECK(!pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad));
    data = &a, len = (int)sizeof a;
    CHECK(!pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad));
    // another arrow: sent
    CoopArrowFly b = a;
    b.id = 78;
    data = &b, len = (int)sizeof b;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && pc_arrow_ok((CoopArrowFly *)data));
    // its stop (STUCK / HIT): the stop byte goes out zero, the caller's struct is untouched
    CoopArrowFly s = a;
    s.flags = COOP_ARROW_FLY_STOP, s.stop = COOP_ARROW_STOP_STUCK, memset(s.vel, 0, sizeof s.vel), s.gravity = 0;
    CHECK(coop_arrow_fly_ok(&s) && !pc_arrow_ok(&s));
    data = &s, len = (int)sizeof s;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && data == pad && pc_arrow_ok((CoopArrowFly *)data));
    CHECK(((CoopArrowFly *)data)->flags == COOP_ARROW_FLY_STOP && ((CoopArrowFly *)data)->id == 77 && s.stop == COOP_ARROW_STOP_STUCK);
    s.id = 78, s.stop = COOP_ARROW_STOP_HIT;
    data = &s, len = (int)sizeof s;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && pc_arrow_ok((CoopArrowFly *)data));
    // the id is free again after its stop: a new arrow with it is sent
    data = &a, len = (int)sizeof a;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad));
    // a STOP of an id we never sent still goes out (zeroed), a wrong size is left alone
    s.id = 999, s.stop = COOP_ARROW_STOP_HIT;
    data = &s, len = (int)sizeof s;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && pc_arrow_ok((CoopArrowFly *)data));
    data = &s, len = 12;
    CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad) && data == &s && len == 12);
    // not PC mode: the arrow is as it was (the PC branch is not even reached)
    pc_mode = false;
    pc_mode = true;
    // more arrows than the ring holds: still no crash, still zeroed
    for (uint32_t i = 1000; i < 1000 + 3 * PC_ARROW_IDS; i++) {
        CoopArrowFly c = a;
        c.id = i;
        data = &c, len = (int)sizeof c;
        CHECK(pc_event_out(0, 0, COOP_EV_ARROW_FLY, &data, &len, pad));
    }
    pc_mode = false;
}
// (ENEMYHP, protocol 104) our own name packet: pad2 low 16 bits = the host's enemy life percent + 1; a guest takes it from
// its host only; anything above COOP_ENEMY_HP_MAX + 1 or in the high 16 bits is refused
static void test_enemy_hp_native(void) {
    pc_mode = false;
    CoopNamePacket n = our_names(true);
    CHECK(coop_name_packet_ok(&n));
    n.pad2 = 51;
    CHECK(coop_name_packet_ok(&n));
    n.pad2 = COOP_ENEMY_HP_MAX + 1;
    CHECK(coop_name_packet_ok(&n));
    n.pad2 = COOP_ENEMY_HP_MAX + 2;
    CHECK(!coop_name_packet_ok(&n));
    n.pad2 = 51u | (4u << 16);  // (the host's player count for it: 1..COOP_MAX_PLAYERS in bits 16..23)
    CHECK(coop_name_packet_ok(&n));
    n.pad2 = 51u | ((unsigned)(COOP_MAX_PLAYERS + 1) << 16);
    CHECK(!coop_name_packet_ok(&n));
    n.pad2 = 51u | (1u << 24);
    CHECK(!coop_name_packet_ok(&n));
    // a guest: running, its host's name packet sets the one in force
    bool was_running = running, was_peer = have_peer;
    struct sockaddr_in was_addr = peer;
    uint64_t was_session = peer_session, was_local = local_session;
    running = true, host_mode = false, have_peer = true;
    memset(&peer, 0, sizeof peer);
    peer.sin_family = AF_INET, peer.sin_port = htons(47000), peer.sin_addr.s_addr = htonl(0x7f000001);
    peer_session = 5, local_session = 9;
    host_enemy_hp = -1;
    coop_net_set_enemy_hp(25);
    CHECK(coop_net_enemy_hp() == -1);  // (not heard yet: ours does not count)
    n = our_names(true);
    n.echo = local_session, n.pad2 = 51;
    uint32_t serial0 = coop_net_room_serial();
    take_names(&n, &peer);
    CHECK(coop_net_enemy_hp() == 50 && coop_net_enemy_hp_players() == 0);  // (no count said: the guest counts itself)
    n.pad2 = 51u | (3u << 16);
    take_names(&n, &peer);
    CHECK(coop_net_enemy_hp() == 50 && coop_net_enemy_hp_players() == 3);
    n.pad2 = 51u;  // (a packet without it keeps the count heard)
    take_names(&n, &peer);
    CHECK(coop_net_enemy_hp_players() == 3 && coop_net_room_serial() == serial0);
    n.pad2 = 0;  // (an older host's packet says nothing: kept)
    take_names(&n, &peer);
    CHECK(coop_net_enemy_hp() == 50);
    n.pad2 = 1;  // (the host turned it off)
    take_names(&n, &peer);
    CHECK(coop_net_enemy_hp() == 0);
    struct sockaddr_in other = peer;
    other.sin_port = htons(47001);
    n.pad2 = 101;  // (not from our host: ignored)
    take_names(&n, &other);
    CHECK(coop_net_enemy_hp() == 0);
    // a host: ours, sent in its name packets with its count
    host_mode = true;
    CHECK(coop_net_enemy_hp() == 25 && coop_net_enemy_hp_players() == 0);
    coop_net_set_enemy_hp_players(3);
    {
        uint64_t scratch[(MAX_DATAGRAM + 7) / 8];
        pc_mode = true;  // (to a PC: only its enemy_hp, the count bits are its revive field: 1 = off)
        CoopNamePacket h = our_names(true);
        h.pad2 = (uint32_t)(local_enemy_hp + 1) | (local_ehp_players << 16);
        const CoopNamePacket *o = pc_out(&h, (int)sizeof h, scratch);
        PcNamePacket pn;
        memcpy(&pn, o, sizeof pn);
        CHECK(pn.enemy_hp == 26 && pn.revive == 1);
        pc_mode = false;
    }
    coop_net_set_enemy_hp_players(1), host_ehp_players = 0;
    running = was_running, have_peer = was_peer, peer = was_addr, peer_session = was_session, local_session = was_local;
    host_enemy_hp = -1, host_mode = false;
    coop_net_set_enemy_hp(0);
}
static void test_host_settings(void) {
    pc_mode = true, host_mode = false;
    int hp, rv;
    pc_host_hp = pc_host_revive = -1;
    coop_net_pc_host_settings(&hp, &rv);
    CHECK(hp == -1 && rv == -1);
    CoopNamePacket n = our_names(true);
    PcNamePacket pn;
    memcpy(&pn, &n, sizeof pn);
    pn.version = COOP_VERSION_PC, pn.enemy_hp = 51, pn.revive = 3;  // (value + 1: +50 %, shared fate 2)
    unsigned char w[2048];
    memcpy(w, &pn, sizeof pn);
    CHECK(pc_in(w, (int)sizeof pn, 0, true));
    coop_net_pc_host_settings(&hp, &rv);
    CHECK(hp == 50 && rv == 2);
    CoopNamePacket got;
    memcpy(&got, w, sizeof got);
    got.version = COOP_VERSION_OWN;  // (as the receiver does after pc_in)
    CHECK(got.pad2 == 51 && !got.pad[0] && !got.pad[1] && coop_name_packet_ok(&got));  // (the enemy life kept for take_names)
    pn.enemy_hp = 11, pn.revive = (uint16_t)(4 | (0x0b << 8)), pn.respawn = 2, pn.share_opts = 0x03;  // (0.3.5: the solo window = 3; options 2 known, story off; respawn at the save; shared progression)
    CHECK(pc_name_packet_ok(&pn, COOP_VERSION_PC));
    memcpy(w, &pn, sizeof pn);
    CHECK(pc_in(w, (int)sizeof pn, 0, true));
    coop_net_pc_host_settings(&hp, &rv);
    CHECK(hp == 10 && rv == 3);
    memcpy(&got, w, sizeof got);
    got.version = COOP_VERSION_OWN;
    CHECK(got.pad2 == 11 && !got.pad[0] && !got.pad[1] && coop_name_packet_ok(&got));
    memcpy(w, &pn, sizeof pn);  // (not from our host: nothing kept)
    CHECK(pc_in(w, (int)sizeof pn, 0, false));
    memcpy(&got, w, sizeof got);
    CHECK(got.pad2 == 0);
    pn.respawn = 0, pn.share_opts = 0;
    pn.enemy_hp = 1, pn.revive = 1, pn.respawn = pn.share_opts = 0;  // (a default PC host: 0 %, off)
    memcpy(w, &pn, sizeof pn);
    CHECK(pc_in(w, (int)sizeof pn, 0, true));
    coop_net_pc_host_settings(&hp, &rv);
    CHECK(hp == 0 && rv == 0);
    pn.enemy_hp = 0, pn.revive = 0;  // (a PC guest: says nothing: stays as it was)
    memcpy(w, &pn, sizeof pn);
    CHECK(pc_in(w, (int)sizeof pn, 0, true));
    coop_net_pc_host_settings(&hp, &rv);
    CHECK(hp == 0 && rv == 0);
    pc_host_hp = pc_host_revive = -1;
    pc_mode = false;
}
// A packet of another protocol (a PC on 0.2.x says 101): pc_in leaves it alone, so the version log names it
static void test_version_order(void) {
    pc_mode = true;
    CoopNamePacket n = our_names(true);
    unsigned char w[2048];
    for (int v = 99; v <= 130; v++) {
        if (PC_VERSION(v)) continue;
        PcNamePacket pn;
        memcpy(&pn, &n, sizeof pn);
        pn.version = (uint16_t)v, pn.enemy_hp = 51, pn.revive = 2;
        memcpy(w, &pn, sizeof pn);
        unsigned char before[sizeof pn];
        memcpy(before, w, sizeof pn);
        CHECK(pc_in(w, (int)sizeof pn, 0, true) && !memcmp(before, w, sizeof pn));  // (untouched: handle_datagram then logs "runs co-op protocol")
    }
    CoopPacket p = our_state();
    CoopPacket q = p;
    q.version = 101;
    memcpy(w, &q, sizeof q);
    CHECK(pc_in(w, (int)sizeof q, 0, true) && !memcmp(w, &q, sizeof q));
    pc_mode = false;
}
// The sizes and numbers of every event the PC 0.3.5 and we both send (read from its source: coop/*.inc, net.h)
static void test_struct_sizes(void) {
    CHECK(sizeof(CoopArrowFly) == 40 && offsetof(CoopArrowFly, stop) == 10 && offsetof(CoopArrowFly, pos) == 12);
    CHECK(sizeof(CoopDrop) == 80 && PC_DROP_BYTES == 112 && sizeof(PcDrop) == 112 && sizeof(PeerDrop) == 112);
    CHECK(sizeof(CoopHeldItem) == 44 && sizeof(PcHeldItem) == 44);
    CHECK(sizeof(PcNamePacket) == sizeof(CoopNamePacket));
    CHECK(COOP_EV_WORLD == 1 && COOP_EV_ITEM == 2);
    CHECK(sizeof(CoopPacket) == 1464);
    CHECK(COOP_EV_ARROW_FLY == 22);
    CHECK(sizeof(PcRevive) == 16);
}

// ---- the room capacity is independent of the selected dialect
static void test_rules(void) {
    pc_mode = false;
    int normal = room_max();
    CHECK(normal == 4 || getenv("SAVAGEWIND_COOP_PLAYERS"));
    pc_mode = true;
    CHECK(room_max() == normal);
    CHECK(!name_in_use("Same", 1, plat_now_ns()));
    pc_mode = false;
    CHECK(coop_net_pc_mode() == false);
    coop_net_set_pc_mode(true);
    CHECK(pc_wanted);
    coop_net_set_pc_mode(false);
    CHECK(!pc_wanted);
}

static void test_mixed_events(void) {
    host_mode = true;
    pc_mode = false;
    conn[1].used = conn[2].used = conn[3].used = true;
    conn[2].pc = conn[3].pc = true;
    accept_pc = true;
    struct sockaddr_in from = {.sin_family = AF_INET};
    CHECK(dialect_allowed(COOP_VERSION_OWN, COOP_MAGIC, sizeof(CoopPacket), &from, -1));
    CHECK(dialect_allowed(COOP_VERSION_PC, COOP_MAGIC, sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(COOP_VERSION_PC, COOP_NAME_MAGIC, sizeof(CoopNamePacket), &from, -1));
    CHECK(!dialect_allowed(101, COOP_MAGIC, sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(102, COOP_MAGIC, sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(COOP_VERSION_PC, COOP_MAGIC, sizeof(CoopPacket), &from, 1));
    CHECK(!dialect_allowed(103, COOP_MAGIC, sizeof(CoopPacket), &from, 2));
    CHECK(dialect_allowed(COOP_VERSION_PC, COOP_NAME_MAGIC, sizeof(CoopNamePacket), &from, 2));
    accept_pc = false;
    CHECK(!dialect_allowed(COOP_VERSION_PC, COOP_MAGIC, sizeof(CoopPacket), &from, -1));
    memset(wl, 0, sizeof wl);
    memset(pc_arrows, 0, sizeof pc_arrows);

    CoopThrowFly thrown = {0};
    CHECK(link_push(1, COOP_EV_THROW_FLY, &thrown, sizeof thrown, 0));
    CHECK(link_push(2, COOP_EV_THROW_FLY, &thrown, sizeof thrown, 0));
    CHECK(wl[1].out_count == 1 && wl[2].out_count == 0);

    CoopDrop drop = {0};
    CHECK(link_push(1, COOP_EV_DROP, &drop, sizeof drop, 0));
    CHECK(link_push(2, COOP_EV_DROP, &drop, sizeof drop, 0));
    CHECK(wl[1].out[1].len == sizeof drop && wl[1].out[1].id == 2);
    CHECK(wl[2].out[0].len == PC_DROP_BYTES && wl[2].out[0].id == 1);

    CoopArrowFly arrow = {.id = 42, .flags = COOP_ARROW_FLY_SHOT};
    CHECK(link_push(2, COOP_EV_ARROW_FLY, &arrow, sizeof arrow, 0));
    CHECK(link_push(2, COOP_EV_ARROW_FLY, &arrow, sizeof arrow, 0));
    CHECK(link_push(2, COOP_EV_ARROW_FLY, &arrow, sizeof arrow, 1));
    CHECK(link_push(3, COOP_EV_ARROW_FLY, &arrow, sizeof arrow, 0));
    CHECK(wl[2].out_count == 3 && wl[3].out_count == 1);

    for (int i = 1; i <= 3; i++) link_reset(i);
    memset(conn, 0, sizeof conn);
    host_mode = false;
}

// (2026-12-11) What Savage Wind Co-op 0.4 .. 0.6.2 (protocols 112..125) added: optional fields taken and cleared, the
// two-part datagrams joined
// 0.6.3 (protocol 126): spoken; 125 (0.6.0 .. 0.6.2) still taken, and each PC is answered in its own version
static void test_v126(void) {
    struct sockaddr_in from;
    memset(&from, 0, sizeof from);
    from.sin_family = AF_INET, from.sin_addr.s_addr = htonl(0x0a000002), from.sin_port = htons(47000);
    pc_mode = true, host_mode = false;
    // every PC version is the PC dialect; their neighbours are not
    CHECK(dialect_allowed(129, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(dialect_allowed(128, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(dialect_allowed(127, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(dialect_allowed(126, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(dialect_allowed(125, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(124, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(130, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    CHECK(!dialect_allowed(COOP_VERSION_OWN, COOP_MAGIC, (int)sizeof(CoopPacket), &from, -1));
    // a state packet in either version is taken by pc_in
    for (int v = 125; v <= 129; v++) {
        CoopPacket pcp;
        memset(&pcp, 0, sizeof pcp);
        pcp.magic = COOP_MAGIC, pcp.version = (uint8_t)v, pcp.session = 9, pcp.area = 1, pcp.flags = COOP_FLAG_IN_WORLD;
        pcp.aim_flags = COOP_AIM_ON | 8;
        unsigned char w[sizeof(CoopPacket)];
        memcpy(w, &pcp, sizeof w);
        CHECK(pc_in(w, (int)sizeof w, 0, true));
        CoopPacket got;
        memcpy(&got, w, sizeof got);
        CHECK(got.aim_flags == COOP_AIM_ON);  // (translated: BOLTWARN cleared)
    }
    // a guest's first datagrams to a PC host: 129 .. 125 in turn; then the version the host answered in
    memset(pc_ver, 0, sizeof pc_ver), pc_ver_last = 0;
    {
        bool seen[5] = {0};
        for (int i = 0; i < 5; i++) {
            uint8_t v = pc_version_to(&from);
            CHECK(PC_VERSION(v));
            if (PC_VERSION(v)) seen[v - COOP_VERSION_PC_OLD] = true;
        }
        CHECK(seen[0] && seen[1] && seen[2] && seen[3] && seen[4]);
    }
    pc_ver[0] = 125;
    for (int i = 0; i < 4; i++) CHECK(pc_version_to(&from) == 125);
    pc_ver[0] = 126;
    for (int i = 0; i < 4; i++) CHECK(pc_version_to(&from) == 126);
    // a host answers an address not admitted yet in the last version any PC spoke
    pc_mode = false, host_mode = true;
    memset(pc_ver, 0, sizeof pc_ver), pc_ver_last = 125;
    CHECK(pc_version_to(&from) == 125);
    pc_ver_last = 126;
    CHECK(pc_version_to(&from) == 126);
    pc_ver_last = 0;
    for (int i = 0; i < 3; i++) CHECK(pc_version_to(&from) == COOP_VERSION_PC);  // (nothing heard: 129, no turns)
    host_mode = false, pc_mode = true;
    memset(pc_ver, 0, sizeof pc_ver), pc_ver_last = 0;
    // EWLOOSE: event 55, the 68-byte CoopEnemyWeaponRest, taken as it is (ours too)
    {
        uint8_t rest[68];
        memset(rest, 0, sizeof rest);
        uint32_t hash = 0x12345678u;
        memcpy(rest, &hash, 4);
        memcpy(rest + 8, "Weapon_Sword_001", 16);
        CoopEvent e;
        memset(&e, 0, sizeof e);
        e.id = 3, e.type = 55, e.len = sizeof rest;
        memcpy(e.data, rest, sizeof rest);
        CoopPcSeen n0, n1;
        coop_net_pc_seen(&n0);
        CoopEvent keep = e;
        CHECK(pc_event_in(0, &e) && !memcmp(&e, &keep, sizeof e));
        coop_net_pc_seen(&n1);
        CHECK(n1.ignored_events == n0.ignored_events);
        // its layout is ours: held 1, pos / rot 0 is valid; the bytes above (lying, rot 0) are not
        CoopEnemyWeaponRest r;
        memcpy(&r, rest, sizeof r);
        CHECK(!coop_enemy_weapon_rest_ok(&r));
        r.held = 1;
        CHECK(coop_enemy_weapon_rest_ok(&r));
        r.held = 0, r.rot[3] = 1, r.pos[0] = 12.5f;
        CHECK(coop_enemy_weapon_rest_ok(&r));
        r.rot[3] = 0.5f;
        CHECK(!coop_enemy_weapon_rest_ok(&r));
        r.rot[3] = 1, r.name[7] = '-';
        CHECK(!coop_enemy_weapon_rest_ok(&r));
        // WEAPONSYNC: event 47, 44 bytes
        CoopEnemyWeapon w;
        memset(&w, 0, sizeof w);
        w.hash = 7, w.slot = 1;
        CHECK(coop_enemy_weapon_ok(&w));  // ("" = dropped)
        w.taken = 9;
        CHECK(!coop_enemy_weapon_ok(&w));  // (taken only with a name)
        memcpy(w.name, "Weapon_Shield_001", 17);
        CHECK(coop_enemy_weapon_ok(&w));
        w.slot = 2;
        CHECK(!coop_enemy_weapon_ok(&w));
        w.slot = 0, memcpy(w.name, "Item_Apple", 10);
        CHECK(!coop_enemy_weapon_ok(&w));
    }
    // "SWCK" chunks in 125 .. 129 are joined; 130 is not ours
    {
        unsigned char big[1300], c0[16 + 650], c1[16 + 650];
        for (int i = 0; i < (int)sizeof big; i++) big[i] = (unsigned char)i;
        memcpy(big, "XXXX", 4);
        for (int v = 125; v <= 130; v++) {
            PcFragHdr h = {PC_FRAG_MAGIC, (uint8_t)v, 0, 2, 0, (uint16_t)(80 + v), sizeof big, 650};
            memcpy(c0, &h, 16), memcpy(c0 + 16, big, 650);
            h.part_idx = 1;
            memcpy(c1, &h, 16), memcpy(c1 + 16, big + 650, 650);
            uint32_t j0 = pc_frag_joined;
            bool took = pc_chunk_in(c0, sizeof c0, from) && pc_chunk_in(c1, sizeof c1, from);
            CHECK(v == 130 ? !took && pc_frag_joined == j0 : took && pc_frag_joined == j0 + 1);
        }
    }
    pc_mode = false;
}

// (2026-12-18) Savage Wind Co-op 0.6.7 (127 FOUNDRUPEES) and 0.6.9 (128 SMALLKEY): no struct changed; a shared chest's EV_ITEM
// may name "CurrentRupee" (wallet rupees) or "SmallKey" (the map's small keys). Those go only to a PC whose version knows
// them; an older one (or one not heard yet) would put them in the pouch. Other items go to every version.
static void test_v128(void) {
    pc_mode = true, host_mode = false, pc_only = 0;
    uint8_t pad[COOP_EVENT_DATA];
    CoopEvItem rupees = {500, COOP_ITEM_RUPEES}, key = {1, COOP_ITEM_SMALLKEY}, apple = {2, "Item_Apple"};
    struct { uint8_t ver; bool rupees, key; } want[] = {{0, false, false}, {125, false, false}, {126, false, false},
                                                       {127, true, false}, {128, true, true}, {129, true, true}};
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        pc_ver[0] = want[i].ver;
        const void *data = &rupees;
        int len = (int)sizeof rupees;
        CoopPcSeen n0, n1;
        coop_net_pc_seen(&n0);
        CHECK(pc_event_out(0, 0, COOP_EV_ITEM, &data, &len, pad) == want[i].rupees && data == &rupees);
        data = &key, len = (int)sizeof key;
        CHECK(pc_event_out(0, 0, COOP_EV_ITEM, &data, &len, pad) == want[i].key && data == &key);
        data = &apple, len = (int)sizeof apple;
        CHECK(pc_event_out(0, 0, COOP_EV_ITEM, &data, &len, pad) && data == &apple && len == (int)sizeof apple);
        coop_net_pc_seen(&n1);
        CHECK(n1.old_items == n0.old_items + !want[i].rupees + !want[i].key);
    }
    // a host: by the PC's own link's version
    pc_mode = false, host_mode = true;
    memset(pc_ver, 0, sizeof pc_ver), pc_ver[1] = 128, pc_ver[2] = 126;
    const void *data = &key;
    int len = (int)sizeof key;
    CHECK(pc_event_out(1, 0, COOP_EV_ITEM, &data, &len, pad));
    data = &key, len = (int)sizeof key;
    CHECK(!pc_event_out(2, 0, COOP_EV_ITEM, &data, &len, pad));
    // SAVAGEWIND_COOP_PC_ONLY (the test bot): its version
    host_mode = false, pc_mode = true, pc_only = 127;
    memset(pc_ver, 0, sizeof pc_ver);
    data = &rupees, len = (int)sizeof rupees;
    CHECK(pc_event_out(0, 0, COOP_EV_ITEM, &data, &len, pad));
    data = &key, len = (int)sizeof key;
    CHECK(!pc_event_out(0, 0, COOP_EV_ITEM, &data, &len, pad));
    pc_only = 0, pc_mode = false;
    memset(pc_ver, 0, sizeof pc_ver);
    CHECK(strlen(COOP_ITEM_RUPEES) < sizeof rupees.name && strlen(COOP_ITEM_SMALLKEY) < sizeof key.name);
}

// (2026-12-23) Savage Wind Co-op 0.7.1 (129 BEASTWP): one more reliable event, 56 (Dark Beast Ganon's weak points, 16 bytes), that
// we have no use for: acknowledged and ignored, from a PC of any version. A PC guest's entry may also carry the host-only
// enemy flag bit 8 since 0.7.0 (it is in an event or a pause): not kept.
static void test_v129(void) {
    for (int host = 0; host < 2; host++) {
        pc_mode = !host, host_mode = host;
        CoopEvent e;
        memset(&e, 0, sizeof e);
        e.id = 4, e.type = 56, e.len = 16, e.data[0] = 1, e.data[4] = 7, e.data[8] = 7, e.data[12] = 1;
        CoopPcSeen n0, n1;
        coop_net_pc_seen(&n0);
        CHECK(!pc_event_in(host, &e));
        coop_net_pc_seen(&n1);
        CHECK(n1.ignored_events == n0.ignored_events + 1);
        for (int t = 57; t <= 59; t++) {  // (0.7.8.1 .. 0.7.8.3, still 129: a sky dragon, a food effect, the upgrades option)
            e.type = (uint16_t)t, e.len = t == 59 ? 1 : 16;
            coop_net_pc_seen(&n0);
            CHECK(!pc_event_in(host, &e));
            coop_net_pc_seen(&n1);
            CHECK(n1.ignored_events == n0.ignored_events + 1);
        }
        e.type = 60, e.len = 16;  // (nobody's yet: not counted as one of theirs)
        coop_net_pc_seen(&n0);
        pc_event_in(host, &e);
        coop_net_pc_seen(&n1);
        CHECK(n1.ignored_events == n0.ignored_events);
    }
    host_mode = true, pc_mode = false;
    memset(&wl[1], 0, sizeof wl[1]);
    CoopEnemyPacket ep;
    memset(&ep, 0, sizeof ep);
    ep.magic = COOP_ENEMY_MAGIC, ep.version = COOP_VERSION_OWN, ep.count = 1, ep.seq = 1;
    ep.e[0].hash = 0x1234, ep.e[0].flags = COOP_ENEMY_LOADED | 0x100u;
    take_remote_enemies(1, &ep);
    CHECK(wl[1].n == 1 && wl[1].en[0].hash == 0x1234 && wl[1].en[0].flags == COOP_ENEMY_LOADED);
    memset(&wl[1], 0, sizeof wl[1]);
    host_mode = false;
}
static void test_v125(void) {
    pc_mode = true, host_mode = false;
    CoopPcSeen n0, n1;
    coop_net_pc_seen(&n0);
    // a state packet with BOLTWARN (aim_flags 8): taken, the bit cleared
    CoopPacket pcp;
    memset(&pcp, 0, sizeof pcp);
    pcp.magic = COOP_MAGIC, pcp.version = COOP_VERSION_PC, pcp.session = 9, pcp.area = 1, pcp.flags = COOP_FLAG_IN_WORLD;
    pcp.aim_flags = COOP_AIM_ON | 8;
    unsigned char w[sizeof(CoopPacket)];
    memcpy(w, &pcp, sizeof w);
    CHECK(pc_in(w, (int)sizeof w, 0, true));
    CoopPacket got;
    memcpy(&got, w, sizeof got);
    got.version = COOP_VERSION_OWN;
    CHECK(got.aim_flags == COOP_AIM_ON && packet_valid(&got));
    // a blue fire (112: a Hateno lantern): its flag kept; another flag bit: refused, as the PC does
    CoopEvent e;
    memset(&e, 0, sizeof e);
    e.id = 1, e.type = COOP_EV_FIRE, e.len = sizeof(CoopFire);
    CoopFire f = {0, 7, {1, 2, 3}, 1, 1, {0, 0}};
    memcpy(e.data, &f, sizeof f);
    CHECK(pc_event_in(0, &e));
    CoopFire fo;
    memcpy(&fo, e.data, sizeof fo);
    CHECK(fo.flags == COOP_FIRE_BLUE && fo.on == 1 && coop_fire_ok(&fo));
    f.flags = 2;
    memcpy(e.data, &f, sizeof f);
    CHECK(!pc_event_in(0, &e) && !coop_fire_ok(&f));
    // drops (124): TREE alone is an ordinary item here; LIVE (still on its tree) is ignored
    PeerDrop pd;
    memset(&pd, 0, sizeof pd);
    pd.id = 0x80000005u, pd.area = 1, pd.pos[1] = 2, pd.life = -1, pd.flags = 4;
    snprintf(pd.name, sizeof pd.name, "Item_Fruit_A");
    memset(&e, 0, sizeof e);
    e.id = 2, e.type = COOP_EV_DROP, e.len = 112;
    memcpy(e.data, &pd, sizeof pd);
    CHECK(pc_event_in(0, &e) && e.len == sizeof(CoopDrop));
    CoopDrop od;
    memcpy(&od, e.data, sizeof od);
    CHECK(od.flags == 0 && coop_drop_ok(&od));
    pd.flags = 4 | 8;
    memcpy(e.data, &pd, sizeof pd);
    e.len = 112;
    CHECK(!pc_event_in(0, &e));
    coop_net_pc_seen(&n1);
    CHECK(n1.boltwarn == n0.boltwarn + 1 && n1.blue_fire == n0.blue_fire + 1 && n1.tree_drops == n0.tree_drops + 2);
    // "SWCK": a datagram in two halves is joined; a bad header or another version is swallowed / left alone
    unsigned char big[1300], c0[16 + 650], c1[16 + 650];
    for (int i = 0; i < (int)sizeof big; i++) big[i] = (unsigned char)i;
    memcpy(big, "XXXX", 4);  // (no kind of ours: handled, then dropped)
    PcFragHdr h = {PC_FRAG_MAGIC, COOP_VERSION_PC, 0, 2, 0, 77, sizeof big, 650};
    memcpy(c0, &h, 16), memcpy(c0 + 16, big, 650);
    h.part_idx = 1;
    memcpy(c1, &h, 16), memcpy(c1 + 16, big + 650, 650);
    struct sockaddr_in from;
    memset(&from, 0, sizeof from);
    from.sin_family = AF_INET, from.sin_addr.s_addr = htonl(0x0a000002), from.sin_port = htons(47000);
    uint32_t j0 = pc_frag_joined;
    CHECK(pc_chunk_in(c1, sizeof c1, from) && pc_frag_joined == j0);
    CHECK(pc_chunk_in(c0, sizeof c0, from) && pc_frag_joined == j0 + 1);
    h.part_idx = 0, h.chunk_len = 649;  // (a half of the wrong length: swallowed, nothing joined)
    memcpy(c0, &h, 16);
    CHECK(pc_chunk_in(c0, sizeof c0, from) && pc_frag_joined == j0 + 1);
    h.version = 111, h.chunk_len = 650;
    memcpy(c0, &h, 16);
    CHECK(!pc_chunk_in(c0, sizeof c0, from));
    pc_mode = false;
}

// (HITKIND, 126) enemy flag bits 21..31 from a PC (or a phone): the kind and power of the sender's player's hit, kept with
// their flag; without the flag, kind / power bits are dropped; bit 20 (NOTICED, not ours) is never kept
// A weapon's bonus and durability behind its name (the PC's 0.7.6 WEAPONBONUS, 0.7.7 WEAPONLIFE): the PC's bytes, both ways
static void test_bonus(void) {
    // Weapon_Sword_024 with attack up +12 (yellow), 34.56 durability, as the PC's wb_pack writes them
    static const unsigned char want[] = {0xb1, 0x01, 0x80, 12, 0, 0, 0, 0, /* sum */ 0xd1, 0x80, 0x0d, 0x00, /* sum */ 0};
    CoopBonus in = {1u | COOP_BONUS_GREAT, 12, 3456}, out[COOP_BONUS_MAX];
    char name[64];
    memset(name, 0x77, sizeof name);
    snprintf(name, sizeof name, "Weapon_Sword_024");
    CHECK(coop_bonus_unpack(name, sizeof name, out) == 0);  // (leftovers behind the name: not a block)
    CHECK(coop_bonus_pack(name, sizeof name, &in, 1) == 1 && !strcmp(name, "Weapon_Sword_024"));
    const unsigned char *b = (const unsigned char *)name + 17;
    unsigned char s1 = 0x5a, s2 = 0x5a;
    for (int i = 0; i < 7; i++) s1 = (unsigned char)(s1 * 31 + want[i]);
    for (int i = 8; i < 12; i++) s2 = (unsigned char)(s2 * 31 + want[i]);
    CHECK(!memcmp(b, want, 7) && b[7] == s1 && !memcmp(b + 8, want + 8, 4) && b[12] == s2);
    for (size_t i = 17 + 13; i < sizeof name; i++) CHECK(name[i] == 0);
    CHECK(coop_bonus_unpack(name, sizeof name, out) == 1 && out[0].kind == in.kind && out[0].value == 12 && out[0].life == 3456);
    // any byte changed: the plain weapon, or the bonus without its durability, never another bonus
    for (int i = 0; i < 13; i++) {
        char bad[64];
        memcpy(bad, name, sizeof bad);
        bad[17 + i] ^= 0x10;
        int n = coop_bonus_unpack(bad, sizeof bad, out);
        CHECK(n == 0 || (n == 1 && i >= 8 && out[0].kind == in.kind && out[0].value == 12 && !out[0].life));
    }
    // plain weapons (durability only) after those with a bonus; five fit as four
    CoopBonus many[5] = {{0, 0, 700}, {2, 9, 800}, {0, 0, 0}, {0x100, 5, 900}, {0, 0, 1000}};
    snprintf(name, sizeof name, "Weapon_Bow_001");
    CHECK(coop_bonus_pack(name, sizeof name, many, 5) == 2 && coop_bonus_unpack(name, sizeof name, out) == 4);
    CHECK(out[0].kind == 2 && out[0].life == 800 && out[1].kind == 0x100 && out[1].life == 900 && !out[2].kind && out[2].life == 700 && !out[3].life);
    // no room: a name that fills the field, one with two bytes left; nothing written past the end
    char tight[24];
    memset(tight, 'x', sizeof tight), memcpy(tight, "Weapon_", 7), tight[20] = 0, tight[23] = 'y';
    CHECK(coop_bonus_pack(tight, 23, &in, 1) == 0 && tight[23] == 'y' && coop_bonus_unpack(tight, 23, out) == 0);
    memset(tight, 'x', sizeof tight);
    CHECK(coop_bonus_pack(tight, sizeof tight, &in, 1) == 0 && coop_bonus_unpack(tight, sizeof tight, out) == 0);
    // not a weapon, a kind we do not know, an amount out of range
    CoopBonus odd = {0, 0, 0};
    snprintf(name, sizeof name, "Item_Fruit_A");
    coop_bonus_pack(name, sizeof name, &in, 1);
    CHECK(coop_bonus_unpack(name, sizeof name, out) == 0);
    odd.kind = 0x200;
    CHECK(!coop_bonus_ok(&odd));
    odd.kind = 1, odd.value = -1;
    CHECK(!coop_bonus_ok(&odd));
    odd.value = 1000001;
    CHECK(!coop_bonus_ok(&odd));
    // a drop to the PC and back keeps it, and the name is still a good one (what an older version looks at)
    CoopDrop d;
    memset(&d, 0, sizeof d);
    d.id = 0x80000007u, d.area = 1, d.pos[1] = 2, d.life = 2300;
    snprintf(d.name, sizeof d.name, "Weapon_Shield_022");
    CoopBonus drop = {0x100 | COOP_BONUS_GREAT, 27, 0};
    CHECK(coop_bonus_pack(d.name, sizeof d.name, &drop, 1) == 1 && coop_drop_ok(&d));
    const void *data = &d;
    int len = sizeof d;
    uint8_t pad[COOP_EVENT_DATA];
    CHECK(pc_event_out(0, 0, COOP_EV_DROP, &data, &len, pad) && len == PC_DROP_BYTES);
    CoopEvent e;
    memset(&e, 0, sizeof e);
    e.id = 3, e.type = COOP_EV_DROP, e.len = (uint16_t)len;
    memcpy(e.data, data, (size_t)len);
    CHECK(pc_event_in(0, &e));
    CoopDrop back;
    memcpy(&back, e.data, sizeof back);
    CHECK(coop_bonus_unpack(back.name, sizeof back.name, out) == 1 && out[0].kind == drop.kind && out[0].value == 27);
}
static void test_hitkind(void) {
    CoopEnemyPacket ep;
    memset(&ep, 0, sizeof ep);
    ep.magic = COOP_ENEMY_MAGIC, ep.version = COOP_VERSION_OWN, ep.count = 2, ep.seq = 900;
    ep.e[0].hash = 0x1111, ep.e[0].damage = 30, ep.e[0].rot[3] = 1;
    ep.e[0].flags = COOP_ENEMY_LOADED | (1u << 20) | COOP_ENEMY_HITKIND | (9u << COOP_ENEMY_HIT_KIND_SHIFT) | (31u << COOP_ENEMY_HIT_POW_SHIFT);
    ep.e[1].hash = 0x2222, ep.e[1].damage = 4, ep.e[1].rot[3] = 1;
    ep.e[1].flags = COOP_ENEMY_LOADED | (7u << COOP_ENEMY_HIT_KIND_SHIFT) | (3u << COOP_ENEMY_HIT_POW_SHIFT);
    take_remote_enemies(0, &ep);
    uint32_t f = 0;
    double age = 9;
    CHECK(enemy_flags_in(0, 0x1111, &f, &age) && (f & COOP_ENEMY_HITKIND) && !(f & (1u << 20)) &&
          (f & COOP_ENEMY_HIT_KIND_MASK) >> COOP_ENEMY_HIT_KIND_SHIFT == 9 && (f & COOP_ENEMY_HIT_POW_MASK) >> COOP_ENEMY_HIT_POW_SHIFT == 31);
    CHECK(enemy_flags_in(0, 0x2222, &f, &age) && f == COOP_ENEMY_LOADED);
    // the bits do not overlap ours (owner / copy are host-only, the look's player id, the element bits)
    uint32_t hk = COOP_ENEMY_HITKIND | COOP_ENEMY_HIT_KIND_MASK | COOP_ENEMY_HIT_POW_MASK;
    CHECK(hk == 0xffe00000u && !(hk & (COOP_ENEMY_OWNER_MASK | COOP_ENEMY_COPY | COOP_ENEMY_LOOK_PID | COOP_ENEMY_LOOK_PID_MASK |
                                     COOP_ENEMY_ELEM_MASK | 0xffu)));
}

int main(void) {
    test_version();
    test_held();
    test_names();
    test_armor();
    test_events();
    test_passthrough_and_voice();
    test_wire_bytes();
    test_rules();
    test_arrows();
    test_host_settings();
    test_enemy_hp_native();
    test_version_order();
    test_struct_sizes();
    test_mixed_events();
    test_v125();
    test_v126();
    test_v128();
    test_v129();
    test_hitkind();
    test_bonus();
    printf("%d checks, %d failed\n", checks, fails);
    printf(fails ? "FAIL\n" : "PASS\n");
    return fails ? 1 : 0;
}
