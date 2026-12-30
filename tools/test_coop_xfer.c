// Unit and fuzz tests of runtime/coop_xfer.inc (compression, the host's and the guest's side of the transfer) and of
// coop_session.c's save packing. Both are included. Run by tools/test_coop_session.sh under ASan / UBSan.
// Usage: test_coop_xfer <romfs> <table cache> <save_0 folder>...   (only read; nothing of a save is printed)
#include "../runtime/coop_net.c"
#include "../runtime/coop_session.c"

#include <signal.h>
#include <sys/wait.h>
#include <time.h>

bool g_benchmark;
static uint64_t fake_ns;  // (0: the real clock)
uint64_t plat_now_ns(void) {
    struct timespec t;
    if (fake_ns) return fake_ns;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
bool fs_save_lock(void) { return true; }
void fs_save_unlock(void) {}
bool fs_save_pending(void) { return false; }
int fs_save_slot(void) { return -1; }
uint32_t fs_save_commits(uint64_t *ns) { if (ns) *ns = 0; return 0; }
uint32_t fs_save_loads(void) { return 0; }
void rt_request_reboot(int kind) { (void)kind; }
int rt_game_version(void) { return 190; }
bool rt_coop_wanted(void) { return true; }
uint64_t rt_coop_world_ns(void) { return 1; }
static const char *romfs;
uint8_t *fs_romfs_original(const char *path, size_t *size) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", romfs, path);
    return read_file(p, 1u << 30, size);
}

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static uint64_t rng = 0x9876543210abcdefull;
static uint32_t rnd(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return (uint32_t)((rng * 0x2545f4914f6cdd1dull) >> 32);
}

static void test_lz(void) {
    static uint8_t in[300000], out[300000 + 300000 / 255 + 16], back[300000];
    for (int it = 0; it < 3000; it++) {
        uint32_t n = it < 300 ? (uint32_t)it : 1 + rnd() % (it % 10 ? 4000 : sizeof in);
        int kind = it % 5;
        for (uint32_t i = 0; i < n; i++)
            in[i] = kind == 0 ? (uint8_t)rnd() : kind == 1 ? 0 : kind == 2 ? (uint8_t)(rnd() % 3) : kind == 3 ? (uint8_t)(i / 4 % 7) : rnd() % 20 ? 0 : (uint8_t)rnd();
        uint32_t k = lz_pack(in, n, out);
        CHECK(n ? k > 0 && k <= lz_bound(n) : k == 0);
        if (!k) continue;
        uint8_t *exact = malloc(k), *dst = malloc(n);  // (exact sizes: the sanitizer sees any overrun)
        memcpy(exact, out, k);
        CHECK(lz_unpack(exact, k, dst, n) && !memcmp(dst, in, n));
        CHECK(!lz_unpack(exact, k, dst, n - 1) && !lz_unpack(exact, k - 1, dst, n));
        free(exact), free(dst);
    }
    int taken = 0;
    for (int it = 0; it < 400000; it++) {  // hostile bytes
        uint32_t n = 1 + rnd() % 200, e = 1 + rnd() % 600;
        uint8_t *a = malloc(n), *d = malloc(e);
        for (uint32_t i = 0; i < n; i++) a[i] = rnd() % 4 ? (uint8_t)rnd() : 0xff;
        if (it % 2) {  // a good one, damaged
            for (uint32_t i = 0; i < e; i++) d[i] = (uint8_t)(rnd() % 4);
            uint8_t *p = malloc(lz_bound(e));
            uint32_t k = lz_pack(d, e, p);
            if (k) p[rnd() % k] ^= (uint8_t)(1 << rnd() % 8), taken += lz_unpack(p, k, back, e);
            free(p);
        }
        taken += lz_unpack(a, n, d, e);
        free(a), free(d);
    }
    printf("lz fuzz: %d damaged inputs decoded to something (the hash says no)\n", taken);
}

// ---- the save's packing, on real saves
static void test_saves(int n, char **dirs) {
    for (int i = 0; i < n; i++)
        for (int slot = 0; slot < 8; slot++) {
            char p[1200];
            size_t ng, ns, nb;
            snprintf(p, sizeof p, "%s/%d/game_data.sav", dirs[i], slot);
            uint8_t *d = read_file(p, COOP_SAVE_MAX, &ng);
            if (!d) continue;
            uint8_t *s = coop_session_strip(&table, d, ng, &ns);
            if (!s) { free(d); continue; }  // (another version)
            uint8_t *lz = malloc(lz_bound((uint32_t)ns)), *raw_lz = malloc(lz_bound((uint32_t)ng));
            uint32_t k = lz_pack(s, (uint32_t)ns, lz), rk = lz_pack(d, (uint32_t)ng, raw_lz);
            uint8_t *b = coop_session_unstrip(&table, s, ns, &nb);
            CHECK(b && nb == ng && !memcmp(b, d, ng));
            printf("save %d/%d: %zu bytes; compressed alone %u, its values %zu -> %u on the wire\n", i, slot, ng, rk, ns, k);
            CHECK(k < 200000);
            free(b);
            for (int it = 0; it < 200; it++) {  // damaged: refused or a save of the right form, never a crash
                size_t cut = it % 3 ? ns : rnd() % ns;
                uint8_t *c = malloc(cut ? cut : 1);
                memcpy(c, s, cut);
                if (cut) c[rnd() % (it % 2 && cut > 8 ? 8 : cut)] ^= (uint8_t)(1 + rnd() % 255);
                b = coop_session_unstrip(&table, c, cut, &nb);
                CHECK(!b || nb == ng);
                free(b), free(c);
            }
            free(s), free(d), free(lz), free(raw_lz);
        }
}

// ---- the two sides in one process: datagrams by hand
static struct sockaddr_in addr_of(uint32_t ip, uint16_t port) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(ip);
    return a;
}
static void as_host(struct sockaddr_in *from) {
    host_mode = running = true, have_peer = false;
    local_session = 111;
    memset(conn, 0, sizeof conn);
    *from = addr_of(0x7f000001, 9);  // (answers go to the loopback's discard port)
    conn[1].used = true, conn[1].session = 222, conn[1].last_ns = plat_now_ns(), conn[1].addr = *from;
}
static void as_guest(struct sockaddr_in *from) {
    host_mode = false, running = have_peer = true;
    local_session = 222, peer_session = 111, my_id = 1;
    *from = peer = addr_of(0x7f000001, 9);
}
static CoopXferHead head(int kind, uint64_t s, uint64_t e, uint64_t id) {
    return (CoopXferHead){.magic = COOP_XFER_MAGIC, .version = COOP_VERSION_OWN, .kind = (uint8_t)kind, .session = s, .echo = e, .id = id};
}
static void test_sides(void) {
    struct sockaddr_in from, other = addr_of(0x7f000001, 10);
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    sock_v6 = false;
    as_host(&from);
    // an ASK from the admitted guest only, with the right session
    CoopXferHead ask = head(XF_ASK, 222, 111, 0);
    xfer_rx((uint8_t *)&ask, sizeof ask, &other);
    CHECK(!coop_net_offer_wanted());
    ask.session = 223, xfer_rx((uint8_t *)&ask, sizeof ask, &from), ask.session = 222;
    ask.echo = 5, xfer_rx((uint8_t *)&ask, sizeof ask, &from), ask.echo = 111;
    CHECK(!coop_net_offer_wanted());
    xfer_rx((uint8_t *)&ask, sizeof ask - 1, &from), xfer_rx((uint8_t *)&ask, 3, &from);
    CHECK(!coop_net_offer_wanted());
    xfer_rx((uint8_t *)&ask, sizeof ask, &from);
    CHECK(coop_net_offer_wanted());
    uint8_t *a = malloc(700000), b[2000];
    for (int i = 0; i < 700000; i++) a[i] = rnd() % 3 ? 0 : (uint8_t)rnd();
    for (int i = 0; i < 2000; i++) b[i] = (uint8_t)rnd();
    uint64_t id = 0;
    CHECK(!coop_net_offer_world(a, XFER_A_MAX + 1u, b, 1, &id) && !coop_net_offer_world(a, 0, b, 1, &id) && !coop_net_offer_world(a, 1, b, XFER_B_MAX + 1u, &id));
    CHECK(coop_net_offer_world(a, 700000, b, sizeof b, &id) && id && !coop_net_offer_wanted());
    struct XferOffer o = xf.off[0];
    uint8_t *w = malloc(o.wn);
    memcpy(w, o.w, o.wn);
    // HELLO
    CoopXferHello hi = {.h = head(XF_HELLO, 222, 111, id), .epoch = 4};
    CHECK(!coop_net_guest_world(1, NULL, NULL, NULL));
    xfer_rx((uint8_t *)&hi, sizeof hi, &from);
    uint64_t hid, hs;
    uint32_t he;
    CHECK(coop_net_guest_world(1, &hid, &he, &hs) && hid == id && he == 4 && hs == 222 && !coop_net_guest_world(2, NULL, NULL, NULL));
    conn[1].session = 333;  // (a new session of that guest: not in our world until it says so)
    CHECK(!coop_net_guest_world(1, NULL, NULL, NULL));
    conn[1].session = 222;
    // the rate limit: 130 full windows at once give about its burst
    fake_ns = plat_now_ns();
    conn[1].last_ns = fake_ns;
    uint64_t before = wire_tx_plain;
    CoopXferWant want = {.h = head(XF_WANT, 222, 111, id)};
    memset(want.bits, 0xff, sizeof want.bits);
    for (int i = 0; i < 130; i++) xfer_rx((uint8_t *)&want, sizeof want, &from);
    CHECK(wire_tx_plain - before > 30000 && wire_tx_plain - before < 100000);
    fake_ns += 1000000000ull, conn[1].last_ns = fake_ns, before = wire_tx_plain;
    for (int i = 0; i < 100; i++) fake_ns += 10000000, conn[1].last_ns = fake_ns, xfer_rx((uint8_t *)&want, sizeof want, &from);
    CHECK(wire_tx_plain - before > 500000 && wire_tx_plain - before < 1300000);  // (1 MB a second)
    fake_ns = 0;
    // fuzz the host
    for (int it = 0; it < 300000; it++) {
        uint8_t d[1500];
        int n = (int)(rnd() % sizeof d);
        for (int i = 0; i < n; i++) d[i] = (uint8_t)rnd();
        if (it % 4) {
            CoopXferHead h = head((int)(rnd() % 8), 222, 111, rnd() % 2 ? id : rnd());
            h.status = rnd() % 8 ? 0 : (uint8_t)rnd();
            if (n >= (int)sizeof h) memcpy(d, &h, sizeof h);
            static const int sizes[] = {sizeof(CoopXferHead), sizeof(CoopXferInfo), sizeof(CoopXferWant), sizeof(CoopXferData), sizeof(CoopXferHello)};
            if (rnd() % 2) n = sizes[rnd() % 5];
            if (n < (int)sizeof h) n = sizeof h;
            memcpy(d, &h, sizeof h);
            if (rnd() % 2 && n == (int)sizeof(CoopXferWant)) { uint32_t zero = 0; memcpy(d + sizeof(CoopXferWant) - 4, &zero, 4), d[34] = d[35] = 0; }
        }
        uint8_t *exact = malloc(n ? (size_t)n : 1);
        memcpy(exact, d, (size_t)n);
        xfer_rx(exact, n, &from);
        free(exact);
    }
    xfer_stop();
    CHECK(!xf.off[0].w && !coop_net_offer_same());
    // the guest: the whole download by hand, out of order, with repeats, and strangers
    as_guest(&from);
    coop_net_session_set(0, 0);
    CHECK(coop_net_fetch_world() && !coop_net_fetch_world());
    CoopXferInfo info = {.h = head(XF_INFO, 111, 222, o.id), .wire = o.wn, .a = o.an, .b = o.bn, .hash = o.hash};
    info.h.status = XF_PREPARING;
    xfer_rx((uint8_t *)&info, sizeof info, &from);
    CoopFetchStatus fst;
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_ASKING);
    info.h.status = XF_READY;
    xfer_rx((uint8_t *)&info, sizeof info, &other);
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_ASKING);
    xfer_rx((uint8_t *)&info, sizeof info, &from);
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_LOADING && fst.total == o.wn);
    uint32_t chunks = (o.wn + XFER_CHUNK - 1) / XFER_CHUNK;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t k = 0; k < chunks; k++) {
            uint32_t i = (k * 7 + (uint32_t)pass) % chunks;
            if (chunks % 7 == 0) i = chunks - 1 - k;
            CoopXferData d = {.h = head(XF_DATA, 111, 222, o.id), .index = i, .len = i + 1 < chunks ? XFER_CHUNK : o.wn - i * XFER_CHUNK};
            memcpy(d.data, w + (size_t)i * XFER_CHUNK, d.len);
            int n = (int)(offsetof(CoopXferData, data) + d.len);
            xfer_rx((uint8_t *)&d, n - 1, &from);  // (cut: refused)
            xfer_rx((uint8_t *)&d, n, &other);
            if (pass || rnd() % 10) xfer_rx((uint8_t *)&d, n, &from);
            xfer_tick(plat_now_ns());
        }
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_DONE && fst.done == fst.total);
    uint8_t *ga, *gb;
    size_t na, nb;
    uint64_t gid;
    CHECK(coop_net_fetch_take(&ga, &na, &gb, &nb, &gid) && na == 700000 && nb == sizeof b && gid == o.id && !memcmp(ga, a, na) && !memcmp(gb, b, nb));
    free(ga), free(gb);
    CHECK(!coop_net_fetch_take(&ga, &na, &gb, &nb, &gid));
    // one bit wrong: refused by the hash
    CHECK(coop_net_fetch_world());
    xfer_rx((uint8_t *)&info, sizeof info, &from);
    for (uint32_t i = 0; i < chunks; i++) {
        CoopXferData d = {.h = head(XF_DATA, 111, 222, o.id), .index = i, .len = i + 1 < chunks ? XFER_CHUNK : o.wn - i * XFER_CHUNK};
        memcpy(d.data, w + (size_t)i * XFER_CHUNK, d.len);
        if (i == chunks / 2) d.data[5] ^= 1;
        xfer_rx((uint8_t *)&d, (int)(offsetof(CoopXferData, data) + d.len), &from);
    }
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_FAILED && fst.error == COOP_WORLD_DAMAGED);
    // sizes out of bounds, refusals, a gone world, silence
    static const struct { uint32_t wire, a, b; } bad[] = {{10, 0, 0}, {0, 100, 0}, {10, XFER_A_MAX + 1, 0}, {10, 100, XFER_B_MAX + 1}, {0xffffffffu, 100, 1}, {5000, 100, 1}, {10, 0xffffffffu, 0xffffffffu}};
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) {
        CoopXferInfo q = info;
        q.wire = bad[k].wire, q.a = bad[k].a, q.b = bad[k].b;
        CHECK(coop_net_fetch_world());
        xfer_rx((uint8_t *)&q, sizeof q, &from);
        coop_net_fetch_status(&fst);
        CHECK(fst.state == COOP_FETCH_FAILED && fst.error == COOP_WORLD_DAMAGED);
    }
    for (int r = 0; r < 12; r++) {
        CoopXferInfo q = info;
        q.h.status = XF_REFUSED, q.h.reason = (uint8_t)r, q.h.id = 0;
        CHECK(coop_net_fetch_world());
        xfer_rx((uint8_t *)&q, sizeof q, &from);
        coop_net_fetch_status(&fst);
        CHECK(fst.state == COOP_FETCH_FAILED && fst.error >= COOP_WORLD_HOST_FIRST && fst.error <= COOP_WORLD_HOST_LAST);
    }
    CHECK(coop_net_fetch_world());
    xfer_rx((uint8_t *)&info, sizeof info, &from);
    CoopXferInfo gone = info;
    gone.h.status = XF_GONE;
    xfer_rx((uint8_t *)&gone, sizeof gone, &from);
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_ASKING);
    fake_ns = plat_now_ns() + XFER_SILENT_NS + 1000000000ull;
    xfer_tick(fake_ns);
    coop_net_fetch_status(&fst);
    CHECK(fst.state == COOP_FETCH_FAILED && fst.error == COOP_WORLD_NO_ANSWER);
    fake_ns = 0;
    // fuzz the guest, in both of its waiting states
    for (int it = 0; it < 300000; it++) {
        if (it % 50 == 0) {
            coop_net_fetch_cancel();
            coop_net_fetch_world();
            if (it % 100) xfer_rx((uint8_t *)&info, sizeof info, &from);
        }
        uint8_t d[1500];
        int n = (int)(rnd() % sizeof d);
        for (int i = 0; i < n; i++) d[i] = (uint8_t)rnd();
        CoopXferHead h = head((int)(rnd() % 8), 111, 222, rnd() % 4 ? o.id : rnd());
        h.status = rnd() % 4 ? XF_READY : (uint8_t)(rnd() % 5);
        static const int sizes[] = {sizeof(CoopXferHead), sizeof(CoopXferInfo), sizeof(CoopXferWant), sizeof(CoopXferData), sizeof(CoopXferHello)};
        if (it % 4) {
            if (rnd() % 2) n = sizes[rnd() % 5];
            if (n < (int)sizeof h) n = sizeof h;
            memcpy(d, &h, sizeof h);
            if (n == (int)sizeof(CoopXferData)) { uint32_t i = rnd() % (chunks + 2), l = rnd() % 4 ? XFER_CHUNK : rnd(); memcpy(d + 32, &i, 4), memcpy(d + 36, &l, 4); }
            if (n == (int)sizeof(CoopXferInfo) && rnd() % 2) { uint32_t v[4] = {rnd() % 5000, 1 + rnd() % 5000, rnd() % 100, 0}; memcpy(d + 32, v, 16); }
        }
        uint8_t *exact = malloc(n ? (size_t)n : 1);
        memcpy(exact, d, (size_t)n);
        xfer_rx(exact, n, &from);
        free(exact);
    }
    coop_net_fetch_cancel();
    free(a), free(w);
    coop_close(sock);
    running = have_peer = false;
}

// ---- 1.5 MB that does not compress, between two processes over the loopback, with loss and delay both ways
static void test_net(int port, const char *simulated, uint32_t an) {
    setenv("SAVAGEWIND_COOP_SIM", simulated, 1);
    uint8_t *a = malloc(an), b[3000];
    for (uint32_t i = 0; i < an; i++) a[i] = (uint8_t)rnd();
    for (size_t i = 0; i < sizeof b; i++) b[i] = (uint8_t)rnd();
    CoopNetConfig c;
    memset(&c, 0, sizeof c);
    c.mode = COOP_MODE_HOST, c.port = port, c.loopback = true;
    snprintf(c.code, sizeof c.code, "NETTEST");
    fflush(stdout);
    pid_t child = fork();
    struct timespec ms = {0, 20000000};
    uint64_t t0 = plat_now_ns();
    if (!child) {
        nanosleep(&(struct timespec){0, 300000000}, NULL);
        c.mode = COOP_MODE_JOIN, c.port = 0, c.loopback = false;
        snprintf(c.peer, sizeof c.peer, "127.0.0.1:%d", port);
        snprintf(c.name, sizeof c.name, "Guest");
        if (!coop_net_start(&c)) _exit(2);
        bool asked = false;
        CoopFetchStatus f = {0};
        while (plat_now_ns() - t0 < 60000000000ull && f.state != COOP_FETCH_DONE && f.state != COOP_FETCH_FAILED) {
            if (!asked && coop_net_players(3) & 1) asked = coop_net_fetch_world(), t0 = plat_now_ns();
            if (asked) coop_net_fetch_status(&f);
            nanosleep(&ms, NULL);
        }
        uint8_t *ga = NULL, *gb = NULL;
        size_t na = 0, nb = 0;
        uint64_t id;
        bool ok = coop_net_fetch_take(&ga, &na, &gb, &nb, &id) && na == an && nb == sizeof b && !memcmp(ga, a, an) && !memcmp(gb, b, nb);
        printf("net: %u KB incompressible, delay/jitter/loss %s each way: %s in %.1f s\n", an >> 10, simulated, ok ? "whole" : "NOT whole",
               (plat_now_ns() - t0) * 1e-9);
        fflush(stdout);
        free(ga), free(gb);
        coop_net_stop();
        _exit(ok ? 0 : 1);
    }
    CHECK(coop_net_start(&c));
    int status = 0;
    bool done = false;
    while (!done && plat_now_ns() - t0 < 70000000000ull) {
        if (coop_net_offer_wanted()) {
            uint64_t id;
            if (!coop_net_offer_same()) CHECK(coop_net_offer_world(a, an, b, sizeof b, &id));
        }
        done = waitpid(child, &status, WNOHANG) == child;
        nanosleep(&ms, NULL);
    }
    if (!done) kill(child, SIGKILL), waitpid(child, &status, 0);
    CHECK(done && WIFEXITED(status) && !WEXITSTATUS(status));
    coop_net_stop();
    free(a);
}

int main(int argc, char **argv) {
    if (argc < 4) return printf("usage: test_coop_xfer <romfs> <table cache> <save_0>...\n"), 2;
    romfs = argv[1];
    coop_session_paths("/nonexistent", "/tmp", argv[2]);
    test_lz();
    CHECK(table_get() != NULL);
    if (table_ok) test_saves(argc - 3, argv + 3);
    if (!freopen("/dev/null", "w", stderr)) return 2;  // (the fuzz's log lines)
    test_net(47721, "0,0,0", 1500000);
    test_net(47722, "40,20,5", 1500000);
    test_net(47723, "80,40,15", 300000);
    unsetenv("SAVAGEWIND_COOP_SIM"), memset(&sim, 0, sizeof sim);
    test_sides();
    coop_save_table_free(&table);
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
