// Unit tests of the internet layer inside runtime/coop_net.c (it is included, like the upstream test does): invite codec,
// STUN parser, IPv6 address book, address parsing, the wire form on a real socket, the sizes of the game's datagrams
// before and after packing. Run it under sanitizers:
//   clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_GNU_SOURCE -Iruntime
//       -o /tmp/test_coop_net_units tools/test_coop_net_units.c -lpthread -lm && /tmp/test_coop_net_units
// (tools/test_coop_net_units.sh does it.)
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
static uint64_t rng = 0x0123456789abcdefull;
static uint32_t rnd(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return (uint32_t)((rng * 0x2545f4914f6cdd1dull) >> 32);
}
static float frnd(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() % 100000) / 100000.0f; }

// ---- invite codec
static void test_invite(void) {
    Invite v;
    memset(&v, 0, sizeof v);
    v.n = 3;
    cand_from_text(&v.c[0], COOP_CAND_PUBLIC4, "203.0.113.77", 51234);
    cand_from_text(&v.c[1], COOP_CAND_IPV6, "2001:db8:1234:5678::9", 47000);
    cand_from_text(&v.c[2], COOP_CAND_LAN, "192.168.0.17", 47000);
    snprintf(v.code, sizeof v.code, "K7QMXA2D");
    char txt[256];
    CHECK(invite_to_text(&v, txt, sizeof txt));
    printf("invite: %s (%zu chars)\n", txt, strlen(txt));
    CHECK(!strncmp(txt, "BOTW-", 5));
    CHECK(coop_net_is_invite(txt));
    Invite w;
    CHECK(invite_from_text(txt, &w) && !w.reply && w.n == 3 && !strcmp(w.code, "K7QMXA2D"));
    CHECK(!memcmp(&w.c[0], &v.c[0], sizeof w.c[0]) && !memcmp(&w.c[1], &v.c[1], sizeof w.c[1]) && !memcmp(&w.c[2], &v.c[2], sizeof w.c[2]));
    CoopInvite ci;
    CHECK(coop_net_invite_parse(txt, &ci) && ci.n == 3 && ci.c[0].port == 51234 && !strcmp(ci.c[0].addr, "203.0.113.77") &&
          ci.c[1].kind == COOP_CAND_IPV6 && !strcmp(ci.c[1].addr, "2001:db8:1234:5678::9") && ci.c[2].kind == COOP_CAND_LAN);

    // pasted: lower case, spaces, line breaks, text around it, a trailing full stop, 0/1/8 for O/I/B
    char mangled[512] = "Join my room! ";
    for (const char *p = txt; *p; p++) {
        if (*p == '-' && rnd() % 2) strcat(mangled, rnd() % 2 ? "\n" : " ");
        else { char c[2] = {(char)(rnd() % 2 ? *p | 32 : *p), 0}; strcat(mangled, c); }
    }
    strcat(mangled, ". See you there");
    CHECK(invite_from_text(mangled, &w) && w.n == 3 && !strcmp(w.code, "K7QMXA2D"));
    char amb[256];
    snprintf(amb, sizeof amb, "%s", txt);
    for (char *p = amb + 5; *p; p++) *p = *p == 'O' ? '0' : *p == 'I' ? '1' : *p == 'B' ? '8' : *p;
    CHECK(invite_from_text(amb, &w) && w.n == 3);
    // a wrong character, a truncated or extended code: the checksum says no
    for (size_t i = 5; i < strlen(txt) - 1; i++) {  // (the last letter is half padding: a change there may not matter)
        if (txt[i] == '-') continue;
        char t2[256];
        snprintf(t2, sizeof t2, "%s", txt);
        t2[i] = t2[i] == 'A' ? 'B' : 'A';
        CHECK(!invite_from_text(t2, &w));
    }
    for (size_t cut = 5; cut < strlen(txt) - 1; cut++) {
        char t2[256];
        snprintf(t2, sizeof t2, "%.*s", (int)cut, txt);
        CHECK(!invite_from_text(t2, &w));
    }
    CHECK(!coop_net_is_invite("BOTW-") && !coop_net_is_invite("") && !coop_net_is_invite(NULL) && !coop_net_is_invite("192.168.0.4:47000"));
    CHECK(!coop_net_is_invite("botw-host.example.com") && !coop_net_is_invite("xx"));
    // no room code; a reply code
    v.code[0] = 0, v.reply = true, v.n = 2;
    CHECK(invite_to_text(&v, txt, sizeof txt) && invite_from_text(txt, &w) && w.reply && !w.code[0] && w.n == 2);
    // fuzz: bytes must never crash the unpacker, and a changed code is (almost always) refused
    int accepted = 0;
    for (int iter = 0; iter < 200000; iter++) {
        uint8_t b[100];
        int n = (int)(rnd() % 100);
        for (int i = 0; i < n; i++) b[i] = (uint8_t)rnd();
        if (n > 3 && iter % 2) b[0] = INV_VERSION, b[1] &= 3, b[2] = (uint8_t)(1 + rnd() % INV_MAX);
        accepted += invite_unpack(b, n, &w);
        char t3[200];
        int tl = (int)(rnd() % 150);
        memcpy(t3, "botw-", 5);
        for (int i = 5; i < tl + 5; i++) t3[i] = (char)(rnd() % 3 ? b32_alphabet[rnd() % 32] : (char)rnd());
        t3[tl + 5] = 0;
        accepted += invite_from_text(t3, &w);
    }
    printf("invite fuzz: %d accepted of 400000 random inputs\n", accepted);
    CHECK(accepted < 40);  // (16-bit checksum + the structure: a handful by chance at most)
    // the longest code fits the text buffer and the join address field (128 bytes)
    Invite big;
    memset(&big, 0, sizeof big);
    big.n = 3;
    cand_from_text(&big.c[0], COOP_CAND_PUBLIC4, "255.255.255.255", 65535);
    cand_from_text(&big.c[1], COOP_CAND_IPV6, "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", 65535);
    cand_from_text(&big.c[2], COOP_CAND_LAN, "10.255.255.255", 65535);
    memset(big.code, 'Z', 17);
    CHECK(!invite_to_text(&big, txt, sizeof txt));  // (a room code of more than 16 characters does not fit an invite)
    big.code[16] = 0;
    CHECK(invite_to_text(&big, txt, sizeof txt) && strlen(txt) < 128);  // (the longest fits the join address field, 128 bytes)
    printf("invite, longest possible (3 addresses, 16 character room code): %zu chars\n", strlen(txt));
}

// ---- STUN
static int stun_make_response(uint8_t *out, const uint8_t txid[12], bool v6, const uint8_t *addr, uint16_t port, bool xor_) {
    uint8_t *p = out;
    memset(p, 0, 20);
    p[0] = 0x01, p[1] = 0x01, p[4] = 0x21, p[5] = 0x12, p[6] = 0xa4, p[7] = 0x42;
    memcpy(p + 8, txid, 12);
    int o = 20;
    out[o++] = 0x80, out[o++] = 0x22, out[o++] = 0, out[o++] = 4, memcpy(out + o, "test", 4), o += 4;  // SOFTWARE first: skipped
    int al = v6 ? 16 : 4;
    out[o++] = 0, out[o++] = xor_ ? 0x20 : 0x01, out[o++] = 0, out[o++] = (uint8_t)(4 + al);
    out[o++] = 0, out[o++] = v6 ? 2 : 1;
    uint16_t px = xor_ ? (uint16_t)(port ^ (STUN_COOKIE >> 16)) : port;
    out[o++] = (uint8_t)(px >> 8), out[o++] = (uint8_t)px;
    for (int i = 0; i < al; i++) out[o++] = xor_ ? (uint8_t)(addr[i] ^ out[4 + i]) : addr[i];
    out[2] = 0, out[3] = (uint8_t)(o - 20);
    return o;
}
static void test_stun(void) {
    uint8_t txid[12], req[20], resp[128];
    for (int i = 0; i < 12; i++) txid[i] = (uint8_t)(i * 7 + 1);
    stun_make_request(req, txid);
    CHECK(req[0] == 0 && req[1] == 1 && req[2] == 0 && req[3] == 0 && !memcmp(req + 4, "\x21\x12\xa4\x42", 4) && !memcmp(req + 8, txid, 12));
    const uint8_t a4[4] = {203, 0, 113, 9}, a6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0xab, 0xcd};
    StunMapped m;
    int n = stun_make_response(resp, txid, false, a4, 40001, true);
    CHECK(stun_parse(resp, n, txid, &m) && !m.v6 && m.port == 40001 && !memcmp(m.addr, a4, 4));
    n = stun_make_response(resp, txid, true, a6, 47000, true);
    CHECK(stun_parse(resp, n, txid, &m) && m.v6 && m.port == 47000 && !memcmp(m.addr, a6, 16));
    n = stun_make_response(resp, txid, false, a4, 1234, false);  // an old server: MAPPED-ADDRESS
    CHECK(stun_parse(resp, n, txid, &m) && m.port == 1234 && !memcmp(m.addr, a4, 4));
    // wrong transaction id, wrong type, short, cookie off, length lies
    uint8_t other[12] = {0};
    n = stun_make_response(resp, txid, false, a4, 40001, true);
    CHECK(!stun_parse(resp, n, other, &m));
    CHECK(!stun_parse(resp, 19, txid, &m) && !stun_parse(resp, 0, txid, &m));
    uint8_t bad[128];
    memcpy(bad, resp, (size_t)n), bad[1] = 0x11;  // an error response
    CHECK(!stun_parse(bad, n, txid, &m));
    memcpy(bad, resp, (size_t)n), bad[4] ^= 1;
    CHECK(!stun_parse(bad, n, txid, &m));
    memcpy(bad, resp, (size_t)n), bad[3] += 4;
    CHECK(!stun_parse(bad, n, txid, &m));
    for (int cut = 0; cut < n; cut++) CHECK(!stun_parse(resp, cut, txid, &m));  // (cut anywhere: the length field no longer fits)
    n = stun_make_response(resp, txid, false, a4, 0, false);  // a mapped port of 0 is no answer
    CHECK(!stun_parse(resp, n, txid, &m));
    // fuzz: random bytes and flipped real answers, no crash, no read past the datagram (ASan)
    int accepted = 0;
    for (int iter = 0; iter < 300000; iter++) {
        uint8_t b[128];
        int len = stun_make_response(b, txid, iter & 1, iter & 1 ? a6 : a4, (uint16_t)rnd(), iter % 3 != 0);
        int mode = (int)(rnd() % 4);
        if (mode == 0) for (int k = (int)(rnd() % 3); k >= 0; k--) b[rnd() % (unsigned)len] ^= (uint8_t)(1u << (rnd() % 8));
        else if (mode == 1) len = (int)(rnd() % (unsigned)(len + 1));
        else if (mode == 2) { for (int k = 20; k < len; k++) b[k] = (uint8_t)rnd(); }
        else { len = (int)(rnd() % 128); for (int k = 0; k < len; k++) b[k] = (uint8_t)rnd(); }
        // (a copy of exactly len bytes: ASan sees any read beyond)
        uint8_t *exact = malloc((size_t)len + 1);
        memcpy(exact, b, (size_t)len);
        accepted += stun_parse(exact, len, txid, &m);
        free(exact);
    }
    printf("stun fuzz: %d accepted of 300000\n", accepted);
    // the received-datagram filter: only what carries the cookie is "not a game datagram"
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    CHECK(!stun_rx((const unsigned char *)"SWCOxxxxxxxxxxxxxxxxxxxxxxxxxxx", 32, (struct sockaddr_storage *)&sa));
}

// ---- the address book
static struct sockaddr_in6 v6addr(int i, int port) {
    struct sockaddr_in6 a;
    memset(&a, 0, sizeof a);
    a.sin6_family = AF_INET6, a.sin6_port = htons((uint16_t)port);
    a.sin6_addr.s6_addr[0] = 0x20, a.sin6_addr.s6_addr[1] = 0x01, a.sin6_addr.s6_addr[14] = (uint8_t)(i >> 8), a.sin6_addr.s6_addr[15] = (uint8_t)i;
    return a;
}
static void test_book(void) {
    book_clear();
    struct sockaddr_in s[BOOK_N + 8], again;
    struct sockaddr_in6 g;
    for (int i = 0; i < BOOK_N; i++) {
        struct sockaddr_in6 a = v6addr(i, 47000);
        CHECK(book_add(&a, 0, &s[i]) && addr_synth(&s[i]) && s[i].sin_port == htons(47000));
        for (int k = 0; k < i; k++) CHECK(s[k].sin_addr.s_addr != s[i].sin_addr.s_addr);
    }
    struct sockaddr_in6 a0 = v6addr(0, 47000);
    CHECK(book_add(&a0, 0, &again) && again.sin_addr.s_addr == s[0].sin_addr.s_addr);  // the same address: the same entry
    struct sockaddr_in6 a0b = v6addr(0, 47001);
    CHECK(book_add(&a0b, 0, &again) && again.sin_addr.s_addr != s[0].sin_addr.s_addr);  // another port: another entry (an LRU one went)
    CHECK(book_get(&s[0], &g) && !memcmp(&g.sin6_addr, &a0.sin6_addr, 16) && g.sin6_port == htons(47000));  // (0 was just used)
    // the least recently used one is replaced, never one that is live
    book_clear();
    for (int i = 0; i < BOOK_N; i++) { struct sockaddr_in6 a = v6addr(i, 1000); book_add(&a, 0, &s[i]); }
    uint64_t live = 1ull | (1ull << 1);  // entries 0 and 1 belong to connections: they are the oldest
    struct sockaddr_in6 n1 = v6addr(500, 1000), n2 = v6addr(501, 1000);
    struct sockaddr_in t1, t2;
    CHECK(book_add(&n1, live, &t1) && book_add(&n2, live, &t2));
    CHECK(book_get(&s[0], &g) && book_get(&s[1], &g));      // kept
    CHECK(book_get(&s[2], &g) && g.sin6_addr.s6_addr[14] == 1 && g.sin6_addr.s6_addr[15] == 0xf4);  // entry 2 (the oldest not live) was reused
    CHECK(t1.sin_addr.s_addr == s[2].sin_addr.s_addr && t2.sin_addr.s_addr == s[3].sin_addr.s_addr);
    // all live: refused, nothing evicted
    struct sockaddr_in6 n3 = v6addr(900, 1000);
    CHECK(!book_add(&n3, ~0ull, &t1));
    // translation back: a synthetic address on the IPv6 socket goes to its entry; an unknown one nowhere
    struct sockaddr_in none = {.sin_family = AF_INET, .sin_port = htons(5)};
    none.sin_addr.s_addr = htonl(BOOK_PREFIX | 63u + 1u + 100u);
    sock_v6 = false;
    CHECK(raw_sendto(COOP_BAD_SOCKET, "x", 1, &none) == -1);
    CHECK(!book_get(&none, &g));
    // received addresses: v4 as is, v4-mapped as v4, true IPv6 only when asked (after its tag)
    struct sockaddr_storage ss;
    struct sockaddr_in out;
    struct sockaddr_in6 m6;
    memset(&m6, 0, sizeof m6);
    m6.sin6_family = AF_INET6, m6.sin6_port = htons(1234);
    m6.sin6_addr.s6_addr[10] = m6.sin6_addr.s6_addr[11] = 0xff, m6.sin6_addr.s6_addr[12] = 10, m6.sin6_addr.s6_addr[15] = 7;
    memcpy(&ss, &m6, sizeof m6);
    CHECK(addr_from_storage(&ss, false, &out) && out.sin_family == AF_INET && !addr_synth(&out) && ntohs(out.sin_port) == 1234 &&
          !strcmp(addr_str(&out), "10.0.0.7:1234"));
    struct sockaddr_in6 t6 = v6addr(7777, 47000);
    memcpy(&ss, &t6, sizeof t6);
    book_clear();
    CHECK(!addr_from_storage(&ss, false, &out));
    CHECK(addr_from_storage(&ss, true, &out) && addr_synth(&out) && !strcmp(addr_str(&out), "[2001::1e61]:47000"));
    // an unknown synthetic address prints as such, not as a crash
    CHECK(strlen(addr_str(&none)) > 0);
    book_clear();
}

// ---- address text
static void test_addr_text(void) {
    char h[128];
    int p;
    CHECK(split_hostport("1.2.3.4:47000", h, sizeof h, &p, 1) && !strcmp(h, "1.2.3.4") && p == 47000);
    CHECK(split_hostport("1.2.3.4", h, sizeof h, &p, 47000) && !strcmp(h, "1.2.3.4") && p == 47000);
    CHECK(split_hostport("host.example.com:5", h, sizeof h, &p, 1) && !strcmp(h, "host.example.com") && p == 5);
    CHECK(split_hostport("[2001:db8::1]:47001", h, sizeof h, &p, 1) && !strcmp(h, "2001:db8::1") && p == 47001);
    CHECK(split_hostport("[2001:db8::1]", h, sizeof h, &p, 47000) && !strcmp(h, "2001:db8::1") && p == 47000);
    CHECK(split_hostport("2001:db8::1", h, sizeof h, &p, 47000) && !strcmp(h, "2001:db8::1") && p == 47000);
    CHECK(split_hostport("  ::1  ", h, sizeof h, &p, 47000) && !strcmp(h, "::1"));
    CHECK(!split_hostport("", h, sizeof h, &p, 1) && !split_hostport("host:0", h, sizeof h, &p, 1) && !split_hostport("host:70000", h, sizeof h, &p, 1) &&
          !split_hostport("[::1", h, sizeof h, &p, 1) && !split_hostport("[::1]x", h, sizeof h, &p, 1) && !split_hostport("host:abc", h, sizeof h, &p, 1));
    struct sockaddr_storage ss;
    CHECK(resolve_any("127.0.0.1", &ss) && ss.ss_family == AF_INET);
    CHECK(resolve_any("::1", &ss) && ss.ss_family == AF_INET6);
    CHECK(resolve_any("localhost", &ss));  // (v4 first when the name has both)
    CHECK(!resolve_any("no-such-host.invalid", &ss));
}

// ---- the wire form on a real socket: coop_sendto -> frames -> tag -> reassembly, and what a state packet costs
static void fill_state(CoopPacket *p, bool busy) {
    memset(p, 0, sizeof *p);
    p->magic = COOP_MAGIC, p->version = COOP_VERSION_OWN, p->seq = 1234567, p->session = 0x1122334455667788ull, p->echo = 0x8877665544332211ull;
    p->pos[0] = frnd(-2000, 2000), p->pos[1] = frnd(0, 300), p->pos[2] = frnd(-2000, 2000), p->yaw = frnd(-180, 180), p->speed = 3.1f;
    p->anim = COOP_ANIM_RUN, p->anim_seq = 12, p->area = 0xcafe1234u, p->flags = COOP_FLAG_IN_WORLD;
    snprintf(p->weapon, sizeof p->weapon, "Weapon_Sword_070");
    snprintf(p->gear[COOP_GEAR_WEAPON].name, 32, "Weapon_Sword_070"), p->gear[COOP_GEAR_WEAPON].bone = COOP_BONE_WEAPON_R;
    snprintf(p->gear[COOP_GEAR_SHIELD].name, 32, "Weapon_Shield_015"), p->gear[COOP_GEAR_SHIELD].bone = COOP_BONE_WEAPON_L;
    snprintf(p->gear[COOP_GEAR_BOW].name, 32, "Weapon_Bow_033"), p->gear[COOP_GEAR_BOW].bone = COOP_BONE_SPINE_2;
    snprintf(p->gear[COOP_GEAR_GLIDER].name, 32, "PlayerStole2"), p->gear[COOP_GEAR_GLIDER].bone = COOP_BONE_SPINE_2;
    snprintf(p->gear[COOP_GEAR_SLATE].name, 32, "Obj_DRStone_Get"), p->gear[COOP_GEAR_SLATE].bone = COOP_BONE_ROOT;
    for (int g = 0; g < COOP_GEAR_COUNT; g++)
        if (p->gear[g].name[0]) {
            for (int i = 0; i < 12; i++) p->gear[g].rel[i] = (i & 3) == 3 ? frnd(-0.5f, 0.5f) : (i % 5 == 0 ? 1.0f : frnd(-0.3f, 0.3f));
        }
    snprintf(p->armor[0], 32, "Armor_115_Head"), snprintf(p->armor[1], 32, "Armor_115_Upper"), snprintf(p->armor[2], 32, "Armor_115_Lower");
    p->face = 3, p->aim_flags = 0, p->weather = 2, p->moon_day = COOP_MOON_DAY_OFF, p->bloodmoon = 4;
    if (busy) {  // a rider with bombs, held items, shots and a Magnesis beam
        p->flags |= COOP_FLAG_MAGBEAM;
        for (int i = 0; i < 3; i++) p->magbeam_tip[i] = p->pos[i] + frnd(-10, 10);
        for (int b = 0; b < COOP_BOMBS; b++) {
            p->bombs[b].kind = COOP_BOMB_ROUND;
            for (int i = 0; i < 3; i++) p->bombs[b].pos[i] = p->pos[i] + frnd(-5, 5), p->bombs[b].vel[i] = frnd(-3, 3);
            for (int i = 0; i < 9; i++) p->bombs[b].rot[i] = frnd(-1, 1);
        }
        for (int h = 0; h < COOP_HELD_ITEMS; h++) {
            snprintf(p->held[h].name, 32, "Item_Fruit_A");
            for (int i = 0; i < 3; i++) p->held[h].pos[i] = frnd(-0.4f, 0.4f);
        }
        for (int s = 0; s < COOP_SHOT_VIEWS; s++) {
            p->shots[s].kind = COOP_SHOTV_ROCK;
            for (int i = 0; i < 3; i++) p->shots[s].pos[i] = p->pos[i] + frnd(-20, 20), p->shots[s].vel[i] = frnd(-30, 30);
        }
        CoopHorse *h = &p->horse;
        h->flags = COOP_HORSE_SHOWN;
        snprintf(h->body, sizeof h->body, "GameRomHorse00"), snprintf(h->mane, sizeof h->mane, "GameRomHorse00_Mane");
        snprintf(h->saddle, sizeof h->saddle, "GameRomHorse_Saddle_01"), snprintf(h->reins, sizeof h->reins, "GameRomHorse_Reins_01");
        for (int i = 0; i < 12; i++) h->mtx[i] = frnd(-1, 1), h->rel[i] = frnd(-1, 1);
        for (int i = 0; i < 3; i++) h->vel[i] = frnd(-1, 1);
    }
}
static void test_wire_socket(void) {
    CoopSocket a = socket(AF_INET6, SOCK_DGRAM, 0), b = socket(AF_INET6, SOCK_DGRAM, 0);
    int off = 0;
    CHECK(a != COOP_BAD_SOCKET && b != COOP_BAD_SOCKET);
    setsockopt(a, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off), setsockopt(b, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
    struct sockaddr_in6 ba = {0};
    ba.sin6_family = AF_INET6;
    CHECK(bind(b, (struct sockaddr *)&ba, sizeof ba) == 0 && bind(a, (struct sockaddr *)&ba, sizeof ba) == 0);
    socklen_t bl = sizeof ba;
    getsockname(b, (struct sockaddr *)&ba, &bl);
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET, to.sin_port = ba.sin6_port, inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
    struct timeval tv = {1, 0};
    setsockopt(b, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sock_v6 = true;
    code_key_init("TESTCODE");
    memset(wire_form, 0, sizeof wire_form), memset(wire_asm, 0, sizeof wire_asm);

    CoopPacket p;
    for (int busy = 0; busy < 2; busy++) {
        fill_state(&p, busy);
        wire_plain_env = false;
        CHECK(coop_sendto(a, &p, (int)sizeof p, &to) == (int)sizeof p);
        unsigned char w[2048], plain[MAX_DATAGRAM + 1];
        int got = 0, frames = 0, wire_total = 0, biggest = 0;
        while (!got) {
            int n = (int)recv(b, w, sizeof w, 0);
            CHECK(n > 0);
            if (n <= 0) break;
            frames++, wire_total += n, biggest = n > biggest ? n : biggest;
            int m = tag_check(w, n);
            CHECK(m > 0 && wire_is_frame(w, m));
            got = wire_rx(w, m, 1, 2, plat_now_ns(), plain, (int)MAX_DATAGRAM);
        }
        CHECK(got == (int)sizeof p && !memcmp(plain, &p, sizeof p));
        printf("state packet (%s): %zu B + 8 tag = %zu B as UDP payload before; now %d frame(s), %d B, largest %d B\n",
               busy ? "busy: horse, bombs, shots, held items" : "on foot", sizeof p, sizeof p + 8, frames, wire_total, biggest);
        CHECK(biggest <= WIRE_LIMIT);
    }
    // a peer that spoke plain is answered plain: len + 8, as before packing
    wire_form_seen(to.sin_addr.s_addr, to.sin_port, false, plat_now_ns());
    CHECK(coop_sendto(a, &p, (int)sizeof p, &to) == (int)sizeof p);
    unsigned char w[2048];
    int n = (int)recv(b, w, sizeof w, 0);
    CHECK(n == (int)sizeof p + COOP_TAG && tag_check(w, n) == (int)sizeof p && !wire_is_frame(w, n));
    // ...and a challenge reply to a request of that size is not larger than the request
    CHECK(wire_size_one((int)sizeof(CoopChallenge), true) <= n && wire_size_one((int)sizeof(CoopChallenge), false) <= n);
    // the smallest state packet that is valid, packed, is bigger than the 46-byte reply it can draw
    CoopPacket z;
    memset(&z, 0, sizeof z);
    z.magic = COOP_MAGIC, z.version = COOP_VERSION_OWN, z.session = 1;
    WireOut o;
    CHECK(wire_encode((const uint8_t *)&z, (int)sizeof z, 1, &o) && o.n == 1);
    printf("a state packet of zeros packed: %d B + tag; the challenge reply: %d B (packed form) / %d B (plain)\n", o.len[0], wire_size_one(24, false), wire_size_one(24, true));
    CHECK(wire_size_one((int)sizeof(CoopChallenge), false) > o.len[0] + COOP_TAG);  // (host_confirm does not answer one this small)
    wire_form_seen(to.sin_addr.s_addr, to.sin_port, true, plat_now_ns());
    // the old-protocol log path: a datagram with a wrong tag whose first four bytes are a plain magic is still recognised
    uint32_t magic;
    memcpy(&magic, &p, 4);
    CHECK(magic == COOP_MAGIC);
    coop_close(a), coop_close(b);
    sock_v6 = false;
}

// ---- what flies: arrows (the STOP's reason) and thrown weapons / beams (102)
static CoopThrowFly throw_ev(void) {
    CoopThrowFly e;
    memset(&e, 0, sizeof e);
    e.id = COOP_DROP_ID | 5, e.area = 7, e.what = COOP_THROW_WEAPON, e.op = COOP_THROW_SHOT;
    e.pos[0] = 12, e.vel[2] = 14, e.spin[0] = -20, e.gravity = -9.8f, e.q[3] = 32767;
    snprintf(e.name, sizeof e.name, "Weapon_Spear_001");
    return e;
}
#define BAD(field) do { CoopThrowFly x = throw_ev(); x.field; CHECK(!coop_throw_fly_ok(&x)); } while (0)
static void test_fly(void) {
    CoopThrowFly e = throw_ev();
    CHECK(coop_throw_fly_ok(&e));
    e.op = COOP_THROW_MOVE, memset(e.name, 0, sizeof e.name);
    CHECK(coop_throw_fly_ok(&e));
    e.op = COOP_THROW_STOP;
    CHECK(!coop_throw_fly_ok(&e));  // (still moving)
    memset(e.vel, 0, sizeof e.vel), memset(e.spin, 0, sizeof e.spin), e.gravity = 0, e.stop = COOP_THROW_STOP_CAUGHT;
    CHECK(coop_throw_fly_ok(&e));
    e.stop = COOP_THROW_STOPS;
    CHECK(!coop_throw_fly_ok(&e));
    e = throw_ev(), e.what = COOP_THROW_BEAM, e.id = 5, memset(e.name, 0, sizeof e.name);
    CHECK(coop_throw_fly_ok(&e));
    e.id |= COOP_DROP_ID;
    CHECK(!coop_throw_fly_ok(&e));  // (a beam is no drop)
    BAD(id = 0);
    BAD(id = 5);
    BAD(area = 0);
    BAD(what = 3);
    BAD(op = 0);
    BAD(op = 4);
    BAD(stop = 1);
    BAD(pad = 1);
    BAD(pos[1] = NAN);
    BAD(pos[1] = 200000);
    BAD(vel[0] = 201);
    BAD(spin[2] = INFINITY);
    BAD(gravity = 1);
    BAD(q[3] = 0);
    BAD(name[0] = 0);
    BAD(name[7] = 0);
    BAD(name[9] = '/');
    e = throw_ev(), memset(e.name + 7, 'a', sizeof e.name - 7);
    CHECK(!coop_throw_fly_ok(&e));  // (not terminated)
    for (int i = 0; i < 20000; i++) {  // (any bytes: no crash, and what passes is within the limits)
        for (unsigned k = 0; k < sizeof e; k++) ((uint8_t *)&e)[k] = (uint8_t)rnd();
        if (i & 1) e.what = 1 + (i >> 1 & 1), e.op = 1 + (uint8_t)(rnd() % 3), e.stop = e.pad = 0;
        if (coop_throw_fly_ok(&e)) CHECK(fabsf(e.pos[0]) <= 100000 && fabsf(e.vel[0]) <= 200);
    }
    CoopArrowFly a;
    memset(&a, 0, sizeof a);
    a.id = 1, a.area = 2, a.flags = COOP_ARROW_FLY_SHOT, a.vel[0] = 60, a.gravity = -9.8f;
    CHECK(coop_arrow_fly_ok(&a));
    a.stop = COOP_ARROW_STOP_STUCK;
    CHECK(!coop_arrow_fly_ok(&a));
    a.flags = COOP_ARROW_FLY_STOP, a.vel[0] = a.gravity = 0;
    CHECK(coop_arrow_fly_ok(&a));
    a.stop = COOP_ARROW_STOPS;
    CHECK(!coop_arrow_fly_ok(&a));
    a.stop = 0, a.pad = 1;
    CHECK(!coop_arrow_fly_ok(&a));
    // the host relays them to every guest
    CHECK(!ev_pairwise(COOP_EV_THROW_FLY, NULL, 0) && !ev_pairwise(COOP_EV_ARROW_FLY, NULL, 0));
}

typedef struct { const char *name; const void *buf; int len; } Dgram;
static void table_row(const char *name, const void *d, int len) {
    WireOut o;
    CHECK(wire_encode(d, len, 1, &o));
    int tot = 0, big = 0;
    for (int i = 0; i < o.n; i++) tot += o.len[i] + COOP_TAG, big = o.len[i] + COOP_TAG > big ? o.len[i] + COOP_TAG : big;
    CHECK(big <= WIRE_LIMIT);
    printf("  %-34s %5d B -> %5d B in %d frame%s (largest %d B)\n", name, len + COOP_TAG, tot, o.n, o.n == 1 ? "" : "s", big);
}
static void test_sizes(void) {
    printf("sizes on the wire (payload incl. 8 B tag), before -> after:\n");
    static CoopPacket p;
    fill_state(&p, false);
    table_row("state (on foot)", &p, sizeof p);
    fill_state(&p, true);
    table_row("state (rider, bombs, shots, held)", &p, sizeof p);
    memset(&p, 0, sizeof p), p.magic = COOP_MAGIC, p.version = COOP_VERSION_OWN, p.session = 1, p.pos[0] = 3, p.pos[2] = 1, p.area = 1;
    table_row("state (coop_bot -H: bare)", &p, sizeof p);
    static CoopEnemyPacket e;
    memset(&e, 0, sizeof e);
    e.magic = COOP_ENEMY_MAGIC, e.version = COOP_VERSION_OWN, e.count = 8, e.session = 5, e.echo = 6, e.hour = 13.5f;
    for (int i = 0; i < 8; i++) {
        e.e[i].hash = rnd(), e.e[i].damage = rnd() % 200, e.e[i].flags = COOP_ENEMY_LOADED | COOP_ENEMY_POS;
        for (int k = 0; k < 3; k++) e.e[i].pos[k] = frnd(-500, 500);
        e.e[i].rot[1] = 0.38f, e.e[i].rot[3] = 0.92f;
        snprintf(e.e[i].as, 32, i & 1 ? "Walk" : "Wait");
    }
    table_row("enemies (8 running)", &e, sizeof e);
    e.count = 16;
    for (int i = 8; i < 16; i++) e.e[i] = e.e[i - 8], e.e[i].hash = rnd();
    table_row("enemies (16 running)", &e, sizeof e);
    memset(&e, 0, sizeof e), e.magic = COOP_ENEMY_MAGIC, e.version = COOP_VERSION_OWN, e.session = 5, e.echo = 6, e.hour = 13.5f;
    table_row("enemies (none, just the hour)", &e, sizeof e);
    static CoopAsTreePacket t;
    memset(&t, 0, sizeof t);
    t.magic = COOP_ASTREE_MAGIC, t.version = COOP_VERSION_OWN, t.seq = 99, t.session = 5, t.echo = 6;
    for (int i = 0; i < COOP_ASIN_FLOATS; i++) t.t.f[i] = i < 12 ? frnd(-3, 3) : 0;
    for (int i = 0; i < 3; i++) t.t.normal[i] = i == 1 ? 1.0f : 0, t.t.vel[i] = frnd(-0.1f, 0.1f);
    t.t.bools = 0x1001000023ull, t.t.flags = COOP_ASTREE_VALID | COOP_ASTREE_FX;
    for (int i = 0; i < COOP_AS_SLOTS * COOP_AS_LAYERS; i++) t.t.as[i] = (uint16_t)(i < 6 ? 20 + i * 11 : 0), t.t.seq[i] = (uint8_t)(i < 6 ? i : 0);
    for (int i = 0; i < COOP_FX_PROPS; i++) { float f = frnd(0, 3); memcpy(&t.t.fx[i], &f, 4); }
    t.t.fx_mask = 0x3ffff;
    table_row("AS tree (with effect properties)", &t, sizeof t);
    t.t.flags = COOP_ASTREE_VALID, t.t.fx_mask = 0, memset(t.t.fx, 0, sizeof t.t.fx);
    table_row("AS tree (no effects)", &t, sizeof t);
    static CoopObjPacket o4;
    memset(&o4, 0, sizeof o4), o4.magic = COOP_OBJ_MAGIC, o4.version = COOP_VERSION_OWN, o4.count = 6, o4.session = 5, o4.echo = 6;
    for (int i = 0; i < 6; i++) {
        o4.o[i].hash = rnd(), o4.o[i].gen = (uint16_t)i, o4.o[i].flags = 1;
        for (int k = 0; k < 3; k++) o4.o[i].pos[k] = frnd(-500, 500), o4.o[i].vel[k] = frnd(-2, 2);
        o4.o[i].rot[0] = frnd(-1, 1), o4.o[i].rot[3] = 0.5f;
    }
    table_row("objects (6)", &o4, sizeof o4);
    static CoopEventPacket ev;
    memset(&ev, 0, sizeof ev), ev.magic = COOP_EVENT_MAGIC, ev.version = COOP_VERSION_OWN, ev.count = 2, ev.ack = 17, ev.session = 5, ev.echo = 6;
    for (int i = 0; i < 2; i++) {
        ev.e[i].id = (uint32_t)i + 18, ev.e[i].type = 5, ev.e[i].len = 48;
        for (int k = 0; k < 48; k++) ev.e[i].data[k] = (uint8_t)(k % 7 ? 0 : rnd());
    }
    table_row("events (2)", &ev, sizeof ev);
    memset(&ev, 0, sizeof ev), ev.magic = COOP_EVENT_MAGIC, ev.version = COOP_VERSION_OWN, ev.ack = 17, ev.session = 5, ev.echo = 6;
    table_row("events (acknowledgement only)", &ev, sizeof ev);
    static CoopNamePacket nm;
    memset(&nm, 0, sizeof nm), nm.magic = COOP_NAME_MAGIC, nm.version = COOP_VERSION_OWN, nm.count = 3, nm.session = 5, nm.t_ns = 123456789012ull;
    snprintf(nm.e[0].name, COOP_NAME_LEN, "Host"), snprintf(nm.e[1].name, COOP_NAME_LEN, "Ana"), snprintf(nm.e[2].name, COOP_NAME_LEN, "Bob"), nm.e[1].pid = 1, nm.e[2].pid = 2;
    table_row("names (3 players)", &nm, sizeof nm);
    static CoopPosePacket rp;
    memset(&rp, 0, sizeof rp), rp.magic = COOP_POSE_MAGIC, rp.version = COOP_VERSION_OWN, rp.seq = 4;
    rp.pose.count = COOP_POSE_BONES, rp.pose.mask = (1u << COOP_POSE_BONES) - 1;
    for (int i = 0; i < COOP_POSE_BONES; i++) for (int k = 0; k < 4; k++) rp.pose.q[i][k] = (int16_t)(rnd() % 20000 - 10000);
    table_row("ragdoll pose", &rp, sizeof rp);
    static CoopFaunaPacket fp;
    memset(&fp, 0, sizeof fp), fp.magic = COOP_FAUNA_MAGIC, fp.version = COOP_VERSION_OWN, fp.f.area = 9, fp.f.count = 12;
    for (int i = 0; i < 12; i++) { fp.f.a[i].id = rnd() | 1, fp.f.a[i].species = 1; for (int k = 0; k < 3; k++) fp.f.a[i].pos[k] = frnd(-40, 40); }
    table_row("fauna (12 animals)", &fp, sizeof fp);
    CoopChallenge ch = {.magic = COOP_CHALLENGE_MAGIC, .version = COOP_VERSION_OWN, .session = 3, .cookie = 4};
    table_row("challenge", &ch, sizeof ch);
    // one worst-case second at 20 Hz for a host with one guest: everything busy, in bytes per second
    long before = 0, after = 0;
    static const struct { const void *d; int len; } all[] = {{&p, (int)sizeof p}, {&e, (int)sizeof e}, {&t, (int)sizeof t}, {&o4, (int)sizeof o4}, {&ev, (int)sizeof ev}};
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) {
        WireOut o;
        wire_encode(all[i].d, all[i].len, 1, &o);
        before += all[i].len + COOP_TAG;
        for (int k = 0; k < o.n; k++) after += o.len[k] + COOP_TAG;
    }
    printf("  one tick of those five datagrams: %ld B -> %ld B (x20 a second: %ld -> %ld KB/s)\n", before, after, before * 20 / 1000, after * 20 / 1000);
}

int main(void) {
    test_invite();
    test_stun();
    test_book();
    test_addr_text();
    test_wire_socket();
    test_fly();
    test_sizes();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
