// (BOTWRecompAndroid, 2026-11-30) Co-op over the internet with no server of ours: a STUN client for our public address,
// invite / reply codes, and probes that find the way to the host (and punch through NATs from both sides at once).
// Included by coop_net.c (it uses the socket, the book of IPv6 addresses and the tag); see coop_net.h for the API.
//
// The only outside contact is one STUN Binding request (RFC 8489) per server over the game socket, made only after the
// player asked for internet play (coop_net_internet(true)). The server sees the device's IP address and nothing of
// the game; its answer says what address and port the NAT gave this socket.
//
// Invite code: "BOTW-" + base32 of  version, flags (bit 0: a reply, bit 1: has a room code), count, the candidates
// (kind, address 4 or 16 bytes, port) and the room code, then a CRC-16. A guest probes every candidate every 200 ms
// with a tagged "SWCP" ping (32 B, the same size back: a pong echoes the nonce and the clock, so it is also the round
// trip). The first answer wins: LAN, else IPv6, else the public IPv4 (waiting 300 ms for a better one). When both
// sides are behind NATs that only let in who they sent to, the guest's reply code gives the host the guest's addresses
// and the host pings them too, so both NATs open at once.
// Everything socket related runs on the network thread (inet_tick); the API calls only change state under istun_lock.
#ifndef COOP_STUN_INC
#define COOP_STUN_INC

#define STUN_COOKIE 0x2112a442u
#define STUN_T 4        // targets: server (0, 1) x family (v4, v6)
#define STUN_TRIES 5
#define STUN_REFRESH_NS 15000000000ull
#define INV_MAX 6
#define INV_VERSION 1
#define INV_CODE_MAX 16  // the room code in an invite (the longest invite then fits the 128-byte join address field)
#define PROBE_MAGIC 0x50435753u  // "SWCP"
#define PROBE_EVERY_NS 200000000ull
#define PROBE_SLOW_NS 2000000000ull
#define PROBE_TIMEOUT_NS 20000000000ull
#define PROBE_PREFER_NS 300000000ull
#define PUNCH_NS 30000000000ull
#define DEFAULT_STUN1 "stun.cloudflare.com:3478"
#define DEFAULT_STUN2 "stun.cloudflare.com:53"

static pthread_mutex_t istun_lock = PTHREAD_MUTEX_INITIALIZER;

// "host", "host:port", "[v6]", "[v6]:port" or a bare IPv6 literal (two or more colons: no port) -> host without brackets
static bool split_hostport(const char *s, char *host, size_t cap, int *port, int def) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && strchr(" \t\r\n", s[n - 1])) n--;
    char tmp[160];
    if (!n || n >= sizeof tmp) return false;
    memcpy(tmp, s, n), tmp[n] = 0;
    char *h = tmp, *ps = NULL;
    if (tmp[0] == '[') {
        char *e = strchr(tmp, ']');
        if (!e) return false;
        *e = 0, h = tmp + 1;
        if (e[1] == ':') ps = e + 2;
        else if (e[1]) return false;
    } else {
        char *c = strchr(tmp, ':');
        if (c && !strchr(c + 1, ':')) *c = 0, ps = c + 1;  // (exactly one colon: host:port)
    }
    *port = def;
    if (ps) {
        char *end;
        long v = strtol(ps, &end, 10);
        if (!*ps || *end || v < 1 || v > 65535) return false;
        *port = (int)v;
    }
    if (!*h || strlen(h) >= cap) return false;
    memcpy(host, h, strlen(h) + 1);
    return true;
}
// An address literal or a name (A and AAAA: IPv4 first unless the name only has IPv6). Blocking when it is a name.
static bool resolve_any(const char *host, struct sockaddr_storage *out) {
    memset(out, 0, sizeof *out);
    struct sockaddr_in *a4 = (struct sockaddr_in *)out;
    struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)out;
    if (inet_pton(AF_INET, host, &a4->sin_addr) == 1) { a4->sin_family = AF_INET; return true; }
    if (inet_pton(AF_INET6, host, &a6->sin6_addr) == 1) { a6->sin6_family = AF_INET6; return true; }
    struct addrinfo hints, *res = NULL, *v4 = NULL, *v6 = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &res) || !res) return false;
    for (struct addrinfo *r = res; r; r = r->ai_next) {
        if (r->ai_family == AF_INET && !v4) v4 = r;
        if (r->ai_family == AF_INET6 && !v6) v6 = r;
    }
    struct addrinfo *pick = v4 ? v4 : v6;
    bool ok = pick && pick->ai_addrlen <= sizeof *out;
    if (ok) memcpy(out, pick->ai_addr, pick->ai_addrlen);
    freeaddrinfo(res);
    return ok;
}

// ---- this device's addresses
static bool v6_global(const uint8_t *a) {  // 2000::/3, not 6to4 (2002::/16) or Teredo (2001:0::/32)
    return (a[0] & 0xe0) == 0x20 && !(a[0] == 0x20 && a[1] == 0x02) && !(a[0] == 0x20 && a[1] == 0x01 && !a[2] && !a[3]);
}
static bool v4_vpn(uint32_t host_order) { return (host_order & 0xffc00000u) == 0x64400000u; }  // 100.64.0.0/10
// The address the kernel would send from towards the internet: a UDP connect sends nothing, it only picks a route.
static bool route_src(int family, uint8_t *addr, const struct sockaddr_storage *target) {
    CoopSocket s = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    if (s == COOP_BAD_SOCKET) return false;
    struct sockaddr_storage d, me;
    socklen_t ml = sizeof me, dl;
    memset(&d, 0, sizeof d);
    if (family == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)&d;
        a->sin_family = AF_INET, a->sin_port = htons(53);
        if (target && target->ss_family == AF_INET) a->sin_addr = ((const struct sockaddr_in *)target)->sin_addr;
        else inet_pton(AF_INET, "8.8.8.8", &a->sin_addr);
        dl = sizeof *a;
    } else {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&d;
        a->sin6_family = AF_INET6, a->sin6_port = htons(53);
        if (target && target->ss_family == AF_INET6) a->sin6_addr = ((const struct sockaddr_in6 *)target)->sin6_addr;
        else inet_pton(AF_INET6, "2001:4860:4860::8888", &a->sin6_addr);
        dl = sizeof *a;
    }
    bool ok = connect(s, (struct sockaddr *)&d, dl) == 0 && getsockname(s, (struct sockaddr *)&me, &ml) == 0 && me.ss_family == family;
    if (ok) {
        if (family == AF_INET) memcpy(addr, &((struct sockaddr_in *)&me)->sin_addr, 4);
        else memcpy(addr, &((struct sockaddr_in6 *)&me)->sin6_addr, 16);
    }
    coop_close(s);
    return ok;
}
// Our addresses (LAN first, then VPN, then global IPv6): the route's source address first, then the interfaces'.
static int local_addrs(CoopLocalAddr *out, int max, const struct sockaddr_storage *stun_target) {
    int n = 0;
    uint8_t a[16];
    char t[64];
    bool lan = false;
#define ADD_ADDR(k, fam, bytes) do { inet_ntop((fam), (bytes), t, sizeof t); bool dup_ = false; \
        for (int i_ = 0; i_ < n; i_++) dup_ |= !strcmp(out[i_].addr, t); \
        if (!dup_ && n < max) out[n].kind = (k), snprintf(out[n].addr, sizeof out[n].addr, "%s", t), n++; } while (0)
    if (route_src(AF_INET, a, stun_target)) {
        uint32_t h = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
        // (100.64/10 on the default route is the carrier's CGNAT or a VPN's: the interfaces below tell)
        if (a[0] != 127 && !(a[0] == 169 && a[1] == 254) && a[0] && !v4_vpn(h)) { ADD_ADDR(COOP_ADDR_LAN, AF_INET, a); lan = true; }
    }
    bool v6 = false;
    if (route_src(AF_INET6, a, NULL) && v6_global(a)) { ADD_ADDR(COOP_ADDR_IPV6, AF_INET6, a); v6 = true; }
#ifndef _WIN32
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
            if (!i->ifa_addr || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
            // The mobile network's interfaces (POCO: rmnet_data3 with a CGNAT 100.x shown as a VPN's, 2026-11-30): nobody
            // reaches them from outside, and its IPv6 counts only when it is the default route (above)
            if (strstr(i->ifa_name, "rmnet") || strstr(i->ifa_name, "ccmni") || strstr(i->ifa_name, "pdp") || strstr(i->ifa_name, "wwan")) continue;
            if (i->ifa_addr->sa_family == AF_INET) {
                const uint8_t *b = (const uint8_t *)&((struct sockaddr_in *)i->ifa_addr)->sin_addr;
                uint32_t h = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
                if (b[0] == 127 || b[0] == 0 || (b[0] == 169 && b[1] == 254)) continue;
                ADD_ADDR(v4_vpn(h) ? COOP_ADDR_VPN : COOP_ADDR_LAN, AF_INET, b);
            } else if (i->ifa_addr->sa_family == AF_INET6) {
                const uint8_t *b = (const uint8_t *)&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr;
                if (v6_global(b) && (!v6 || n < max)) ADD_ADDR(COOP_ADDR_IPV6, AF_INET6, b);
            }
        }
        freeifaddrs(ifs);
    }
#endif
#undef ADD_ADDR
    (void)lan;
    // LAN first, then VPN, then IPv6 (a stable sort by kind)
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && out[j].kind < out[j - 1].kind; j--) { CoopLocalAddr x = out[j]; out[j] = out[j - 1], out[j - 1] = x; }
    return n;
}

// ---- STUN (RFC 8489 Binding over the game socket)
typedef struct { bool v6; uint8_t addr[16]; uint16_t port; } StunMapped;  // port in host order
static void stun_make_request(uint8_t *out, const uint8_t txid[12]) {  // 20 bytes
    memset(out, 0, 20);
    out[0] = 0x00, out[1] = 0x01;  // Binding request, no attributes
    out[4] = 0x21, out[5] = 0x12, out[6] = 0xa4, out[7] = 0x42;
    memcpy(out + 8, txid, 12);
}
// A Binding success response to the request with this transaction id: the address it reports (XOR-MAPPED-ADDRESS,
// else the old MAPPED-ADDRESS). Bytes from the network: every length is checked.
static bool stun_parse(const uint8_t *w, int n, const uint8_t txid[12], StunMapped *out) {
    if (n < 20 || (w[0] & 0xc0) || w[0] != 0x01 || w[1] != 0x01) return false;
    unsigned len = ((unsigned)w[2] << 8) | w[3];
    if ((len & 3) || 20 + len > (unsigned)n) return false;
    if (w[4] != 0x21 || w[5] != 0x12 || w[6] != 0xa4 || w[7] != 0x42 || memcmp(w + 8, txid, 12)) return false;
    bool have_xor = false, have_plain = false;
    StunMapped x = {0}, p = {0};
    unsigned off = 20;
    while (off + 4 <= 20 + len) {
        unsigned type = ((unsigned)w[off] << 8) | w[off + 1], alen = ((unsigned)w[off + 2] << 8) | w[off + 3];
        const uint8_t *v = w + off + 4;
        if (off + 4 + alen > 20 + len) return false;
        if ((type == 0x0020 || type == 0x0001) && alen >= 8) {
            bool xo = type == 0x0020;
            StunMapped m = {0};
            bool ok = false;
            if (v[1] == 1 && alen == 8) {
                m.v6 = false, m.port = (uint16_t)(((unsigned)v[2] << 8) | v[3]);
                memcpy(m.addr, v + 4, 4);
                if (xo) {
                    m.port ^= (uint16_t)(STUN_COOKIE >> 16);
                    for (int i = 0; i < 4; i++) m.addr[i] ^= w[4 + i];
                }
                ok = true;
            } else if (v[1] == 2 && alen == 20) {
                m.v6 = true, m.port = (uint16_t)(((unsigned)v[2] << 8) | v[3]);
                memcpy(m.addr, v + 4, 16);
                if (xo) {
                    m.port ^= (uint16_t)(STUN_COOKIE >> 16);
                    for (int i = 0; i < 16; i++) m.addr[i] ^= w[4 + i];  // (cookie, then the transaction id)
                }
                ok = true;
            }
            if (ok && m.port) {
                if (xo && !have_xor) x = m, have_xor = true;
                if (!xo && !have_plain) p = m, have_plain = true;
            }
        }
        off += 4 + ((alen + 3) & ~3u);
    }
    if (have_xor) *out = x;
    else if (have_plain) *out = p;
    else return false;
    return true;
}

static struct {
    bool on, resolved;
    uint32_t gen, resolved_gen;
    char host[2][96];
    int port[2];
    struct {
        bool have, got;
        struct sockaddr_storage a;
        uint8_t txid[12];
        int sent;
        uint64_t next_ns;
        StunMapped m;
    } t[STUN_T];
    int state;
    uint64_t refresh_ns;
    StunMapped pub4, pub6;
    bool have4, have6, nat_hard, nat_unknown;
    unsigned changed;
    CoopLocalAddr la[12];
    int la_n;
    uint64_t la_ns;
} inet = {.host = {DEFAULT_STUN1, DEFAULT_STUN2}, .port = {0, 0}};

void coop_net_internet_servers(const char *a, const char *b) {
    pthread_mutex_lock(&istun_lock);
    const char *v[2] = {a, b}, *def[2] = {DEFAULT_STUN1, DEFAULT_STUN2};
    for (int i = 0; i < 2; i++) {
        if (!v[i]) continue;
        snprintf(inet.host[i], sizeof inet.host[i], "%s", *v[i] ? v[i] : def[i]);
    }
    pthread_mutex_unlock(&istun_lock);
}

typedef struct { uint32_t gen; char host[2][96]; } ResolveJob;
static void *stun_resolve_thread(void *arg) {
    ResolveJob *j = arg;
    struct sockaddr_storage a[STUN_T];
    bool have[STUN_T] = {false};
    for (int s = 0; s < 2; s++) {
        char host[96];
        int port;
        if (!j->host[s][0] || !strcmp(j->host[s], "off") || !split_hostport(j->host[s], host, sizeof host, &port, 3478)) continue;
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC, hints.ai_socktype = SOCK_DGRAM;
        char ps[8];
        snprintf(ps, sizeof ps, "%d", port);
        if (getaddrinfo(host, ps, &hints, &res) || !res) continue;
        for (struct addrinfo *r = res; r; r = r->ai_next) {
            int i = s * 2 + (r->ai_family == AF_INET6);
            if ((r->ai_family != AF_INET && r->ai_family != AF_INET6) || have[i] || r->ai_addrlen > sizeof a[i]) continue;
            memset(&a[i], 0, sizeof a[i]);
            memcpy(&a[i], r->ai_addr, r->ai_addrlen);
            have[i] = true;
        }
        freeaddrinfo(res);
    }
    pthread_mutex_lock(&istun_lock);
    if (inet.gen == j->gen && inet.on) {
        for (int i = 0; i < STUN_T; i++) {
            inet.t[i].have = have[i], inet.t[i].got = false, inet.t[i].sent = 0, inet.t[i].next_ns = 0;
            if (have[i]) inet.t[i].a = a[i];
        }
        inet.resolved = true, inet.resolved_gen = j->gen;
    }
    pthread_mutex_unlock(&istun_lock);
    free(j);
    return NULL;
}

// (istun_lock held) look the servers up again (a name lookup can take seconds: on a thread of its own)
static void stun_resolve_start(void) {
    ResolveJob *j = malloc(sizeof *j);
    if (!j) return;
    const char *e1 = getenv("SAVAGEWIND_COOP_STUN"), *e2 = getenv("SAVAGEWIND_COOP_STUN2");
    j->gen = inet.gen;
    snprintf(j->host[0], sizeof j->host[0], "%s", e1 && *e1 ? e1 : inet.host[0]);
    snprintf(j->host[1], sizeof j->host[1], "%s", e2 && *e2 ? e2 : inet.host[1]);
    pthread_t t;
    if (pthread_create(&t, NULL, stun_resolve_thread, j)) free(j);
    else pthread_detach(t);
}
void coop_net_internet(bool on) {
    if (pc_mode) return;  // (no STUN in PC mode)
    pthread_mutex_lock(&istun_lock);
    if (on == inet.on) { pthread_mutex_unlock(&istun_lock); return; }
    inet.on = on, inet.gen++;
    inet.resolved = false;
    inet.state = on ? COOP_INET_ASKING : COOP_INET_IDLE;
    inet.have4 = inet.have6 = inet.nat_hard = inet.nat_unknown = false;
    inet.changed = 0;
    inet.refresh_ns = 0;
    for (int i = 0; i < STUN_T; i++) inet.t[i].have = inet.t[i].got = false;
    if (on) stun_resolve_start();
    pthread_mutex_unlock(&istun_lock);
}

static void stun_new_txid(int i) {
    if (!random_bytes(inet.t[i].txid, 12)) {
        uint64_t x = plat_now_ns() ^ ((uint64_t)i << 56) ^ 0x9e3779b97f4a7c15ull;
        memcpy(inet.t[i].txid, &x, 8), memcpy(inet.t[i].txid + 8, &x, 4);
    }
}
// (istun_lock held) What the answers so far say: our mappings, a changed address, the NAT type once the round is done.
static void stun_recalc(bool round_done) {
    StunMapped n4 = {0}, n6 = {0};
    bool h4 = false, h6 = false;
    for (int s = 0; s < 2 && !h4; s++) if (inet.t[s * 2].got) n4 = inet.t[s * 2].m, h4 = true;
    for (int s = 0; s < 2 && !h6; s++) if (inet.t[s * 2 + 1].got) n6 = inet.t[s * 2 + 1].m, h6 = true;
    if (h4 && inet.have4 && (n4.port != inet.pub4.port || memcmp(n4.addr, inet.pub4.addr, 4))) {
        inet.changed++;
        LOG("[coop] our public address changed: %u.%u.%u.%u:%u (an invite made before no longer works)\n", n4.addr[0], n4.addr[1],
            n4.addr[2], n4.addr[3], n4.port);
    }
    if (h4) inet.pub4 = n4, inet.have4 = true;
    if (h6) inet.pub6 = n6, inet.have6 = true;
    if (inet.t[0].got && inet.t[2].got)
        inet.nat_hard = inet.t[0].m.port != inet.t[2].m.port || memcmp(inet.t[0].m.addr, inet.t[2].m.addr, 4), inet.nat_unknown = false;
    else if (round_done && inet.have4) inet.nat_hard = false, inet.nat_unknown = true;
    if (inet.have4 || inet.have6) inet.state = COOP_INET_READY;
}

// A datagram that looks like a STUN message (the cookie where the transaction id starts): ours or not, it is not a game
// datagram. Looked at before the tag check (a STUN server does not know the room code).
static bool stun_rx(const unsigned char *w, int n, const struct sockaddr_storage *from) {
    if (n < 20 || (w[0] & 0xc0) || w[4] != 0x21 || w[5] != 0x12 || w[6] != 0xa4 || w[7] != 0x42) return false;
    struct sockaddr_in from4;
    bool is4 = addr_from_storage(from, false, &from4);  // (a v4-mapped source is a v4 one)
    pthread_mutex_lock(&istun_lock);
    for (int i = 0; i < STUN_T && inet.on; i++) {
        if (!inet.t[i].have || inet.t[i].got) continue;
        const struct sockaddr_storage *t = &inet.t[i].a;
        bool same;  // only the server we asked may answer (and with our transaction id)
        if (t->ss_family == AF_INET) {
            const struct sockaddr_in *t4 = (const struct sockaddr_in *)t;
            same = is4 && t4->sin_addr.s_addr == from4.sin_addr.s_addr && t4->sin_port == from4.sin_port;
        } else {
            const struct sockaddr_in6 *t6 = (const struct sockaddr_in6 *)t, *f6 = (const struct sockaddr_in6 *)from;
            same = from->ss_family == AF_INET6 && !memcmp(&t6->sin6_addr, &f6->sin6_addr, 16) && t6->sin6_port == f6->sin6_port;
        }
        StunMapped m;
        if (!same || !stun_parse(w, n, inet.t[i].txid, &m)) continue;
        inet.t[i].got = true, inet.t[i].m = m;
        stun_recalc(false);
        break;
    }
    pthread_mutex_unlock(&istun_lock);
    return true;
}

// (net thread, every 50 ms)
static void stun_tick(uint64_t now, bool idle_host) {
    static const unsigned backoff_ms[STUN_TRIES] = {250, 500, 1000, 1500, 2000};
    pthread_mutex_lock(&istun_lock);
    if (!inet.on || !inet.resolved) { pthread_mutex_unlock(&istun_lock); return; }
    bool any = false, done = true, got = false;
    for (int i = 0; i < STUN_T; i++) {
        if (!inet.t[i].have) continue;
        any = true;
        if (inet.t[i].got) { got = true; continue; }
        if (inet.t[i].sent < STUN_TRIES && now >= inet.t[i].next_ns) {
            if (!inet.t[i].sent) stun_new_txid(i);
            uint8_t req[20];
            stun_make_request(req, inet.t[i].txid);
            raw_sendto_ss(sock, req, sizeof req, &inet.t[i].a);
            inet.t[i].next_ns = now + backoff_ms[inet.t[i].sent] * 1000000ull;
            inet.t[i].sent++;
        }
        if (inet.t[i].sent < STUN_TRIES || now < inet.t[i].next_ns) done = false;
    }
    if (!any || (done && !got)) {
        if (!inet.have4 && !inet.have6 && inet.state != COOP_INET_FAILED) {
            inet.state = COOP_INET_FAILED;
            LOG("[coop] STUN: no answer from %s (offline, blocked, or no such server)\n", inet.host[0]);
        }
        if (!inet.refresh_ns) inet.refresh_ns = now + STUN_REFRESH_NS;
    }
    if (done && any) {
        stun_recalc(true);
        if (!inet.refresh_ns) inet.refresh_ns = now + STUN_REFRESH_NS;
    }
    // Keep the NAT mapping alive while nobody plays (a host with an invite and no guests), and try again after a failure
    if (inet.refresh_ns && now >= inet.refresh_ns && (idle_host || inet.state == COOP_INET_FAILED)) {
        for (int i = 0; i < STUN_T; i++) inet.t[i].got = false, inet.t[i].sent = 0, inet.t[i].next_ns = 0;
        inet.refresh_ns = 0;
        if (!any) inet.resolved = false, stun_resolve_start();  // (no server was found: look them up again)
    }
    pthread_mutex_unlock(&istun_lock);
}

// ---- invite / reply codes
typedef struct { uint8_t kind; uint8_t addr[16]; uint16_t port; } Cand;  // port in host order; 16 bytes iff COOP_CAND_IPV6
typedef struct { bool reply; int n; Cand c[INV_MAX]; char code[33]; } Invite;

static uint16_t crc16(const uint8_t *p, int n) {  // CRC-16/CCITT-FALSE
    uint16_t c = 0xffff;
    for (int i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}
static int invite_pack(const Invite *v, uint8_t *out, int cap) {
    int o = 0;
    size_t cl = strlen(v->code);
    if (v->n < 1 || v->n > INV_MAX || cl > INV_CODE_MAX || cap < 64) return -1;
    out[o++] = INV_VERSION;
    out[o++] = (uint8_t)((v->reply ? 1 : 0) | (cl ? 2 : 0));
    out[o++] = (uint8_t)v->n;
    for (int i = 0; i < v->n; i++) {
        const Cand *c = &v->c[i];
        int al = c->kind == COOP_CAND_IPV6 ? 16 : 4;
        if (c->kind < COOP_CAND_PUBLIC4 || c->kind > COOP_CAND_LAN || !c->port || o + 3 + al > cap - 36) return -1;
        out[o++] = c->kind;
        memcpy(out + o, c->addr, (size_t)al), o += al;
        out[o++] = (uint8_t)(c->port >> 8), out[o++] = (uint8_t)c->port;
    }
    if (cl) {
        out[o++] = (uint8_t)cl;
        memcpy(out + o, v->code, cl), o += (int)cl;
    }
    uint16_t crc = crc16(out, o);
    out[o++] = (uint8_t)(crc >> 8), out[o++] = (uint8_t)crc;
    return o;
}
// in: bytes of a code (more may follow it: the text around it); the checksum is the proof it is whole
static bool invite_unpack(const uint8_t *in, int n, Invite *v) {
    memset(v, 0, sizeof *v);
    if (n < 3 || in[0] != INV_VERSION || (in[1] & ~3) || in[2] < 1 || in[2] > INV_MAX) return false;
    int o = 3;
    v->reply = in[1] & 1, v->n = in[2];
    for (int i = 0; i < v->n; i++) {
        Cand *c = &v->c[i];
        if (o >= n) return false;
        c->kind = in[o++];
        if (c->kind < COOP_CAND_PUBLIC4 || c->kind > COOP_CAND_LAN) return false;
        int al = c->kind == COOP_CAND_IPV6 ? 16 : 4;
        if (o + al + 2 > n) return false;
        memcpy(c->addr, in + o, (size_t)al), o += al;
        c->port = (uint16_t)(((unsigned)in[o] << 8) | in[o + 1]), o += 2;
        if (!c->port) return false;
    }
    if (in[1] & 2) {
        if (o >= n || in[o] < 1 || in[o] > INV_CODE_MAX || o + 1 + in[o] > n) return false;
        int cl = in[o++];
        for (int i = 0; i < cl; i++)
            if (in[o + i] < 0x20 || in[o + i] > 0x7e) return false;
        memcpy(v->code, in + o, (size_t)cl), v->code[cl] = 0, o += cl;
    }
    if (o + 2 > n) return false;
    return crc16(in, o) == (uint16_t)(((unsigned)in[o] << 8) | in[o + 1]);
}
static const char b32_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
// "BOTW-" and the bytes in base32, in groups of five letters
static bool invite_to_text(const Invite *v, char *out, size_t cap) {
    uint8_t b[96];
    int n = invite_pack(v, b, sizeof b);
    if (n < 0) return false;
    char raw[160];
    int rl = 0;
    unsigned acc = 0, bits = 0;
    for (int i = 0; i < n; i++) {
        acc = (acc << 8) | b[i], bits += 8;
        while (bits >= 5) raw[rl++] = b32_alphabet[(acc >> (bits - 5)) & 31], bits -= 5;
    }
    if (bits) raw[rl++] = b32_alphabet[(acc << (5 - bits)) & 31];
    size_t o = 0;
    if (cap < 5 + (size_t)rl + (size_t)rl / 5 + 2) return false;
    memcpy(out, "BOTW", 4), o = 4;
    for (int i = 0; i < rl; i++) {
        if (i % 5 == 0) out[o++] = '-';
        out[o++] = raw[i];
    }
    out[o] = 0;
    return true;
}
static bool is_botw_prefix(const char *s) {
    return (s[0] | 32) == 'b' && (s[1] | 32) == 'o' && (s[2] | 32) == 't' && (s[3] | 32) == 'w' && s[4] == '-';
}
// A code in pasted text: the first "BOTW-", then letters and digits, spaces / line breaks / dashes ignored, lower case
// fine; 0, 1, 8 read as O, I, B (they are not in the alphabet).
static bool invite_from_text(const char *text, Invite *v) {
    const char *p = text;
    while (*p && !is_botw_prefix(p)) p++;
    if (!*p) return false;
    p += 5;
    uint8_t b[96];
    int n = 0;
    unsigned acc = 0, bits = 0;
    for (int count = 0; *p && count < 150; p++) {
        char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '-' || c == '_') continue;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c == '0') c = 'O';
        else if (c == '1') c = 'I';
        else if (c == '8') c = 'B';
        const char *k = c ? strchr(b32_alphabet, c) : NULL;
        if (!k) break;
        count++;
        acc = (acc << 5) | (unsigned)(k - b32_alphabet), bits += 5;
        if (bits >= 8) {
            if (n < (int)sizeof b) b[n++] = (uint8_t)(acc >> (bits - 8));
            bits -= 8;
        }
    }
    return invite_unpack(b, n, v);
}
bool coop_net_is_invite(const char *text) {
    Invite v;
    if (!text) return false;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') text++;
    return is_botw_prefix(text) && invite_from_text(text, &v);
}
bool coop_net_invite_normalize(const char *text, char *out, size_t cap) {
    Invite v;
    return text && invite_from_text(text, &v) && invite_to_text(&v, out, cap);
}
bool coop_net_invite_parse(const char *text, CoopInvite *out) {
    Invite v;
    memset(out, 0, sizeof *out);
    if (!text || !invite_from_text(text, &v)) return false;
    out->reply = v.reply, out->n = v.n;
    snprintf(out->code, sizeof out->code, "%s", v.code);
    for (int i = 0; i < v.n; i++) {
        out->c[i].kind = v.c[i].kind, out->c[i].port = v.c[i].port;
        inet_ntop(v.c[i].kind == COOP_CAND_IPV6 ? AF_INET6 : AF_INET, v.c[i].addr, out->c[i].addr, sizeof out->c[i].addr);
    }
    return true;
}
static void mapped_text(const StunMapped *m, char *out, size_t cap) {
    char ip[INET6_ADDRSTRLEN] = "?";
    inet_ntop(m->v6 ? AF_INET6 : AF_INET, m->addr, ip, sizeof ip);
    if (m->v6) snprintf(out, cap, "[%s]:%u", ip, m->port);
    else snprintf(out, cap, "%s:%u", ip, m->port);
}

int coop_net_port(void) { return running ? bound_port : 0; }

// (istun_lock held) this device's addresses, refreshed every 5 s
static void local_cached_locked(void) {
    uint64_t now = plat_now_ns();
    if (inet.la_ns && now - inet.la_ns < 5000000000ull) return;
    inet.la_ns = now;
    const struct sockaddr_storage *tgt = inet.t[0].have ? &inet.t[0].a : NULL;
    struct sockaddr_storage copy;
    if (tgt) copy = *tgt, tgt = &copy;
    // (the lookups are quick: a route query and the interface list)
    inet.la_n = local_addrs(inet.la, (int)(sizeof inet.la / sizeof *inet.la), tgt);
}
int coop_net_local_addrs(CoopLocalAddr *out, int max) {
    pthread_mutex_lock(&istun_lock);
    inet.la_ns = 0;
    local_cached_locked();
    int n = inet.la_n < max ? inet.la_n : max;
    if (out && n > 0) memcpy(out, inet.la, sizeof *out * (size_t)n);
    pthread_mutex_unlock(&istun_lock);
    return n;
}
static void cand_from_text(Cand *c, int kind, const char *addr, int port) {
    memset(c, 0, sizeof *c);
    c->kind = (uint8_t)kind, c->port = (uint16_t)port;
    inet_pton(kind == COOP_CAND_IPV6 ? AF_INET6 : AF_INET, addr, c->addr);
}
// Our candidates (reply: the same list). pub4 needs a STUN answer; the LAN one the interfaces; the IPv6 one a global address.
static int own_candidates(Cand *out) {
    int n = 0, port = running ? bound_port : 0;
    if (port <= 0) return 0;
    pthread_mutex_lock(&istun_lock);
    local_cached_locked();
    bool v6_done = false, lan_done = false;
    if (inet.have4 && inet.pub4.port) {
        out[n].kind = COOP_CAND_PUBLIC4, out[n].port = inet.pub4.port;
        memset(out[n].addr, 0, 16), memcpy(out[n].addr, inet.pub4.addr, 4), n++;
    }
    if (inet.have6 && inet.pub6.port && n < INV_MAX) {
        out[n].kind = COOP_CAND_IPV6, out[n].port = inet.pub6.port;
        memcpy(out[n].addr, inet.pub6.addr, 16), n++, v6_done = true;
    }
    for (int i = 0; i < inet.la_n && n < INV_MAX; i++) {
        if (inet.la[i].kind == COOP_ADDR_IPV6 && !v6_done) {
            cand_from_text(&out[n++], COOP_CAND_IPV6, inet.la[i].addr, port), v6_done = true;
        } else if (inet.la[i].kind == COOP_ADDR_LAN && !lan_done) {
            cand_from_text(&out[n++], COOP_CAND_LAN, inet.la[i].addr, port), lan_done = true;
        }
    }
    pthread_mutex_unlock(&istun_lock);
    return n;
}
bool coop_net_invite(char *out, size_t cap) {
    Invite v;
    memset(&v, 0, sizeof v);
    if (!running || !host_mode) return false;
    v.n = own_candidates(v.c);
    if (!v.n) return false;
    pthread_mutex_lock(&lock);
    snprintf(v.code, sizeof v.code, "%s", room_code);
    pthread_mutex_unlock(&lock);
    return invite_to_text(&v, out, cap);
}
bool coop_net_reply(char *out, size_t cap) {
    Invite v;
    memset(&v, 0, sizeof v);
    if (!running || host_mode) return false;
    v.reply = true, v.n = own_candidates(v.c);
    if (!v.n) return false;
    return invite_to_text(&v, out, cap);
}

static void inet_probe_fill(CoopInternetStatus *o);
void coop_net_internet_status(CoopInternetStatus *o) {
    memset(o, 0, sizeof *o);
    o->rtt_ms = -1;
    pthread_mutex_lock(&istun_lock);
    local_cached_locked();
    o->state = inet.state;
    if (inet.have4) mapped_text(&inet.pub4, o->pub4, sizeof o->pub4);
    int port = running ? bound_port : 0;
    for (int i = 0; i < inet.la_n && port > 0; i++) {
        if (inet.la[i].kind == COOP_ADDR_LAN && !o->lan4[0]) snprintf(o->lan4, sizeof o->lan4, "%s:%d", inet.la[i].addr, port);
        if (inet.la[i].kind == COOP_ADDR_IPV6 && !o->pub6[0] && !inet.have6) snprintf(o->pub6, sizeof o->pub6, "[%s]:%d", inet.la[i].addr, port);
    }
    if (inet.have6) mapped_text(&inet.pub6, o->pub6, sizeof o->pub6);
    o->nat_hard = inet.nat_hard, o->nat_unknown = inet.nat_unknown, o->changed = inet.changed;
    inet_probe_fill(o);
    pthread_mutex_unlock(&istun_lock);
}

// ---- probes
typedef struct {
    uint32_t magic;
    uint8_t version, kind, pad[2];  // kind: 1 ping, 2 pong
    uint64_t nonce, t_ns, session;  // a pong echoes the ping's nonce and t_ns; session: the sender's
} CoopProbe;
_Static_assert(sizeof(CoopProbe) == 32, "co-op probe wire layout");
enum { PROBE_PING = 1, PROBE_PONG = 2 };

static struct {
    int state;  // COOP_PROBE_*
    int n;
    struct {
        Cand c;
        struct sockaddr_in to, from;
        uint64_t nonce;
        bool ok;
        int rtt_ms;
    } k[INV_MAX];
    uint64_t started_ns, next_ns, first_pong_ns;
    int via, rtt_ms;
} pr;
static struct {
    int n;
    struct sockaddr_in to[INV_MAX];
    uint64_t nonce[INV_MAX], until_ns, next_ns;
} punch;

// LARECOMP_COOP_PROBELOG=1: every 2 s the probes sent and received, IPv4 / IPv6, and the last send error (no addresses)
static struct { uint32_t ping4, ping6, pong4, pong6, rx_ping4, rx_ping6, rx_pong4, rx_pong6, fail; int err; uint64_t next_ns; } plog;
static void probe_log(uint64_t now) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_COOP_PROBELOG") != NULL;
    if (!on || now < plog.next_ns) return;
    plog.next_ns = now + 2000000000ull;
    LOG("[coop] probes: ping sent %u / %u (IPv4 / IPv6), pong sent %u / %u, ping heard %u / %u, pong heard %u / %u, %u failed (errno %d)\n",
        plog.ping4, plog.ping6, plog.pong4, plog.pong6, plog.rx_ping4, plog.rx_ping6, plog.rx_pong4, plog.rx_pong6, plog.fail, plog.err);
}
static void probe_send(const struct sockaddr_in *to, int kind, uint64_t nonce, uint64_t t_ns) {
    if (sock == COOP_BAD_SOCKET) return;
    CoopProbe p;
    memset(&p, 0, sizeof p);
    p.magic = PROBE_MAGIC, p.version = COOP_VERSION_OWN, p.kind = (uint8_t)kind, p.nonce = nonce, p.t_ns = t_ns;  // (session: 0; nobody needs ours)
    unsigned char w[sizeof p + COOP_TAG];
    memcpy(w, &p, sizeof p);
    tag_put(w + sizeof p, siphash24(code_k0, code_k1, w, sizeof p));
    bool six = addr_synth(to);
    if (raw_sendto(sock, w, (int)sizeof w, to) != (int)sizeof w) plog.fail++, plog.err = errno;
    else if (kind == PROBE_PING) six ? plog.ping6++ : plog.ping4++;
    else six ? plog.pong6++ : plog.pong4++;
}
// A candidate as the address this file uses (IPv6: a book entry, only when the socket can send IPv6)
static bool cand_sockaddr(const Cand *c, struct sockaddr_in *out) {
    memset(out, 0, sizeof *out);
    if (c->kind != COOP_CAND_IPV6) {
        out->sin_family = AF_INET, out->sin_port = htons(c->port);
        memcpy(&out->sin_addr, c->addr, 4);
        return !addr_synth(out);  // (240.0.0.0/8 stands for our own address book)
    }
    if (!sock_v6) return false;
    struct sockaddr_in6 a6;
    memset(&a6, 0, sizeof a6);
    a6.sin6_family = AF_INET6, a6.sin6_port = htons(c->port);
    memcpy(&a6.sin6_addr, c->addr, 16);
    return book_add(&a6, book_live_mask(), out);
}

// (the book's live set: connections, probe candidates and the punch list)
static uint64_t book_live_mask(void) {
    uint64_t m = 0;
    struct sockaddr_in a[COOP_MAX_PLAYERS + 1 + 2 * INV_MAX];
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int g = 0; g < COOP_MAX_PLAYERS; g++) if (conn[g].used) a[n++] = conn[g].addr;
    if (have_peer) a[n++] = peer;
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&istun_lock);
    for (int i = 0; i < pr.n; i++) a[n++] = pr.k[i].to;
    for (int i = 0; i < punch.n; i++) a[n++] = punch.to[i];
    pthread_mutex_unlock(&istun_lock);
    for (int i = 0; i < n; i++)
        if (addr_synth(&a[i])) {
            uint32_t k = (ntohl(a[i].sin_addr.s_addr) & 0xffffffu) - 1;
            if (k < BOOK_N) m |= 1ull << k;
        }
    return m;
}

static bool probe_rx(const unsigned char *w, int m, const struct sockaddr_in *from) {
    if (m != (int)sizeof(CoopProbe)) return false;
    CoopProbe p;
    memcpy(&p, w, sizeof p);
    if (p.magic != PROBE_MAGIC) return false;
    uint64_t now = plat_now_ns();
    if (p.pad[0] || p.pad[1]) return true;
    if (p.kind == PROBE_PING) addr_synth(from) ? plog.rx_ping6++ : plog.rx_ping4++;
    else addr_synth(from) ? plog.rx_pong6++ : plog.rx_pong4++;
    if (p.kind == PROBE_PING) {  // (answered only because its tag was right; the pong is as large as the ping)
        static uint64_t win_ns;
        static int win_n;
        if (now - win_ns > 1000000000ull) win_ns = now, win_n = 0;
        if (++win_n <= 100) probe_send(from, PROBE_PONG, p.nonce, p.t_ns);
        return true;
    }
    if (p.kind != PROBE_PONG) return true;
    pthread_mutex_lock(&istun_lock);
    if (pr.state == COOP_PROBE_PROBING || pr.state == COOP_PROBE_TIMEOUT) {
        for (int i = 0; i < pr.n; i++) {
            if (p.nonce != pr.k[i].nonce) continue;
            if (!pr.k[i].ok) {
                pr.k[i].ok = true, pr.k[i].from = *from;
                pr.k[i].rtt_ms = p.t_ns <= now && now - p.t_ns < 60000000000ull ? (int)((now - p.t_ns) / 1000000ull) : -1;
                if (!pr.first_pong_ns) pr.first_pong_ns = now;
            }
            break;
        }
    }
    pthread_mutex_unlock(&istun_lock);
    return true;
}

static const char *cand_name(int kind) { return kind == COOP_CAND_LAN ? "the LAN" : kind == COOP_CAND_IPV6 ? "IPv6" : "the public IPv4 address"; }
static void probe_tick(uint64_t now) {
    struct sockaddr_in chosen;
    bool choose = false;
    int via = 0, rtt = -1;
    pthread_mutex_lock(&istun_lock);
    if (pr.state == COOP_PROBE_PROBING || pr.state == COOP_PROBE_TIMEOUT) {
        uint64_t slow = now - pr.started_ns >= PROBE_TIMEOUT_NS;
        if (slow && pr.state == COOP_PROBE_PROBING) {
            pr.state = COOP_PROBE_TIMEOUT;
            LOG("[coop] no answer from the host after 20 s (still trying, slowly)\n");
        }
        if (now >= pr.next_ns) {
            pr.next_ns = now + (slow ? PROBE_SLOW_NS : PROBE_EVERY_NS);
            for (int i = 0; i < pr.n; i++) probe_send(&pr.k[i].to, PROBE_PING, pr.k[i].nonce, now);
        }
        int best = -1;
        for (int i = 0; i < pr.n; i++)
            if (pr.k[i].ok && (best < 0 || pr.k[i].c.kind > pr.k[best].c.kind ||
                               (pr.k[i].c.kind == pr.k[best].c.kind && pr.k[i].rtt_ms < pr.k[best].rtt_ms)))
                best = i;
        if (best >= 0 && (pr.k[best].c.kind == COOP_CAND_LAN || now - pr.first_pong_ns >= PROBE_PREFER_NS)) {
            choose = true, chosen = pr.k[best].from, via = pr.k[best].c.kind, rtt = pr.k[best].rtt_ms;
            pr.state = COOP_PROBE_CONNECTED, pr.via = via, pr.rtt_ms = rtt;
        }
    }
    if (punch.n && now >= punch.next_ns) {  // (host: the guest's reply code: both NATs open at once)
        if (now >= punch.until_ns) punch.n = 0;
        else {
            punch.next_ns = now + PROBE_EVERY_NS;
            for (int i = 0; i < punch.n; i++) probe_send(&punch.to[i], PROBE_PING, punch.nonce[i], now);
        }
    }
    pthread_mutex_unlock(&istun_lock);
    if (choose) {
        pthread_mutex_lock(&lock);
        peer = chosen, have_peer = true;
        pthread_mutex_unlock(&lock);
        LOG("[coop] the host answered through %s (%s, %d ms)\n", cand_name(via), addr_str(&chosen), rtt);
    }
}

static void inet_tick(uint64_t now) {
    pthread_mutex_lock(&lock);
    bool idle_host = host_mode;
    for (int g = 1; g < COOP_MAX_PLAYERS && idle_host; g++) idle_host = !conn_recent(g, now);
    pthread_mutex_unlock(&lock);
    stun_tick(now, idle_host);
    probe_tick(now);
    probe_log(now);
}
// (coop_net_start) a guest's invite: the candidates to probe
static bool probe_begin(const Invite *v) {
    pthread_mutex_lock(&istun_lock);
    memset(&pr, 0, sizeof pr);
    pthread_mutex_unlock(&istun_lock);
    int n = 0;
    uint64_t now = plat_now_ns();
    struct sockaddr_in to[INV_MAX];
    Cand c[INV_MAX];
    for (int i = 0; i < v->n; i++)
        if (cand_sockaddr(&v->c[i], &to[n])) c[n] = v->c[i], n++;
    if (!n) return false;
    pthread_mutex_lock(&istun_lock);
    pr.n = n, pr.state = COOP_PROBE_PROBING, pr.started_ns = now, pr.rtt_ms = -1;
    for (int i = 0; i < n; i++) {
        pr.k[i].c = c[i], pr.k[i].to = to[i], pr.k[i].rtt_ms = -1;
        random_bytes(&pr.k[i].nonce, sizeof pr.k[i].nonce);
        pr.k[i].nonce |= 1;
    }
    pthread_mutex_unlock(&istun_lock);
    return true;
}
bool coop_net_accept_reply(const char *text) {
    Invite v;
    if (!running || !host_mode || !text || !invite_from_text(text, &v) || !v.reply) return false;
    struct sockaddr_in to[INV_MAX];
    Cand c[INV_MAX];
    int n = 0;
    for (int i = 0; i < v.n; i++)
        if (cand_sockaddr(&v.c[i], &to[n])) c[n] = v.c[i], n++;
    if (!n) return false;
    pthread_mutex_lock(&istun_lock);
    punch.n = n;
    for (int i = 0; i < n; i++) {
        punch.to[i] = to[i];
        random_bytes(&punch.nonce[i], sizeof punch.nonce[i]);
    }
    punch.until_ns = plat_now_ns() + PUNCH_NS, punch.next_ns = 0;
    pthread_mutex_unlock(&istun_lock);
    LOG("[coop] reply code accepted: probing the guest's %d address%s for 30 s\n", n, n == 1 ? "" : "es");
    return true;
}
// coop_net_internet_status's probe part (called from it: istun_lock is held there)
static void inet_probe_fill(CoopInternetStatus *o) {
    o->probe = pr.state, o->via = pr.via, o->rtt_ms = pr.state == COOP_PROBE_CONNECTED ? pr.rtt_ms : -1;
    uint64_t now = plat_now_ns();
    o->probe_s = pr.state == COOP_PROBE_NONE ? 0 : (int)((now - pr.started_ns) / 1000000000ull);
    o->punch_s = punch.n && punch.until_ns > now ? (int)((punch.until_ns - now + 999999999ull) / 1000000000ull) : 0;
}
// the network stops: nothing of the internet state outlives the session (the STUN question is asked again)
static void inet_stop(void) {
    pthread_mutex_lock(&istun_lock);
    memset(&pr, 0, sizeof pr), memset(&punch, 0, sizeof punch);
    inet.on = false, inet.gen++, inet.resolved = false, inet.state = COOP_INET_IDLE;
    inet.have4 = inet.have6 = inet.nat_hard = inet.nat_unknown = false;
    for (int i = 0; i < STUN_T; i++) inet.t[i].have = inet.t[i].got = false;
    pthread_mutex_unlock(&istun_lock);
}
#endif
