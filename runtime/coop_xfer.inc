// Part of runtime/coop_net.c (included there, same translation unit): the host's world sent to a guest (BOTWRecompAndroid,
// 2026-11-30), and which guests play in it. Nothing here knows what a save is: two byte strings (runtime/coop_session.c
// makes them) are compressed, hashed and fetched over the game's own UDP socket, by pull:
//   guest ASK -> host INFO (id, sizes, hash; or "preparing", or a refusal), guest WANT (a window of chunk numbers) ->
//   host DATA (one chunk each, 1024 B: one frame on the wire), until the guest has them all. What is lost is asked for
//   again after a round trip; the guest's window grows until something is lost (a slow link is not flooded), and the host
//   never sends a guest more than SAVAGEWIND_COOP_XFER_KBPS (default 1024) KB a second.
//   guest HELLO (every 2 s): the id of the world it plays in, and how many saves it has loaded (coop_session.c's journal).
// The same session rules as every other datagram kind: tagged with the room's code, only from / to an admitted guest at its
// address, echoing our session. A build that does not know them ignores them (by size and magic).
// The receiver is fed hostile bytes: sizes are capped, every index is checked, and the result must have the hash.
#define COOP_XFER_MAGIC 0x54435753u  // "SWCT"
#define XFER_CHUNK 1024
#define XFER_WINDOW 128
#define XFER_A_MAX (2u << 20)
#define XFER_B_MAX (64u << 10)
#define XFER_WIRE_MAX (XFER_A_MAX + XFER_B_MAX + (XFER_A_MAX + XFER_B_MAX) / 255 + 64)
#define XFER_CHUNKS_MAX ((XFER_WIRE_MAX + XFER_CHUNK - 1) / XFER_CHUNK)
#define XFER_FRESH_NS 3000000000ull      // a read of the host's save answers ASKs this long
#define XFER_SILENT_NS 15000000000ull    // nothing heard that long: given up
#define XFER_PREPARE_NS 90000000000ull   // "preparing" that long: given up
enum { XF_ASK = 1, XF_INFO, XF_WANT, XF_DATA, XF_HELLO };
enum { XF_READY, XF_PREPARING, XF_REFUSED, XF_GONE };
typedef struct {
    uint32_t magic;
    uint8_t version, kind, status, reason;  // status XF_*, reason COOP_WORLD_*: INFO only (else 0)
    uint64_t session, echo, id;
} CoopXferHead;
typedef struct { CoopXferHead h; uint32_t wire, a, b, pad; uint64_t hash; } CoopXferInfo;
typedef struct { CoopXferHead h; uint32_t base, bits[XFER_WINDOW / 32], pad; } CoopXferWant;
typedef struct { CoopXferHead h; uint32_t index, len; uint8_t data[XFER_CHUNK]; } CoopXferData;  // (cut after len)
typedef struct { CoopXferHead h; uint32_t epoch, pad; } CoopXferHello;
_Static_assert(sizeof(CoopXferHead) == 32 && sizeof(CoopXferInfo) == 56 && sizeof(CoopXferWant) == 56 &&
               sizeof(CoopXferData) == 40 + XFER_CHUNK && sizeof(CoopXferHello) == 40, "co-op transfer wire layout");
_Static_assert(sizeof(CoopXferData) <= MAX_DATAGRAM && sizeof(CoopXferData) <= WIRE_FRAG_MAX, "a chunk is one frame");

// ---- compression: the LZ4 block format (a token with the literal and match lengths, 16-bit offsets, matches of 4 or more).
// A save's values are mostly zeros and repeats (513 KB -> 8 to 20 KB).
#define LZ_HASH_BITS 14
static uint32_t lz_bound(uint32_t n) { return n + n / 255 + 16; }
static uint8_t *lz_len(uint8_t *o, uint32_t n) {  // (a length's bytes after the token's 15)
    for (; n >= 255; n -= 255) *o++ = 255;
    *o++ = (uint8_t)n;
    return o;
}
// out: lz_bound(n) bytes. Returns the length (0: n is 0 or out of memory).
static uint32_t lz_pack(const uint8_t *in, uint32_t n, uint8_t *out) {
    uint32_t *at = n ? calloc((size_t)1 << LZ_HASH_BITS, sizeof *at) : NULL;  // (position + 1)
    if (!at) return 0;
    uint8_t *o = out;
    uint32_t i = 0, lit = 0;
    while (i + 12 < n) {
        uint32_t v;
        memcpy(&v, in + i, 4);
        uint32_t h = (v * 2654435761u) >> (32 - LZ_HASH_BITS), c = at[h];
        at[h] = i + 1;
        if (!c-- || i - c > 65535 || memcmp(in + c, in + i, 4)) { i++; continue; }
        uint32_t m = 4;
        while (i + m < n - 5 && in[c + m] == in[i + m]) m++;
        uint32_t L = i - lit;
        *o++ = (uint8_t)((L < 15 ? L : 15) << 4 | (m - 4 < 15 ? m - 4 : 15));
        if (L >= 15) o = lz_len(o, L - 15);
        memcpy(o, in + lit, L), o += L;
        *o++ = (uint8_t)(i - c), *o++ = (uint8_t)((i - c) >> 8);
        if (m - 4 >= 15) o = lz_len(o, m - 4 - 15);
        i += m, lit = i;
    }
    uint32_t L = n - lit;  // (the last block: literals only)
    *o++ = (uint8_t)((L < 15 ? L : 15) << 4);
    if (L >= 15) o = lz_len(o, L - 15);
    memcpy(o, in + lit, L), o += L;
    free(at);
    return (uint32_t)(o - out);
}
// Exactly `expect` bytes come out of exactly n bytes, or it fails.
static bool lz_unpack(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t expect) {
    uint32_t i = 0, o = 0;
    while (i < n) {
        uint8_t t = in[i++], b;
        uint32_t L = t >> 4, m = t & 15, off;
        if (L == 15) do {
            if (i >= n || L > expect) return false;
            b = in[i++], L += b;
        } while (b == 255);
        if (L > n - i || L > expect - o) return false;
        memcpy(out + o, in + i, L);
        i += L, o += L;
        if (i == n) return o == expect && !m;
        if (n - i < 2) return false;
        off = (uint32_t)in[i] | (uint32_t)in[i + 1] << 8, i += 2;
        if (!off || off > o) return false;
        if (m == 15) do {
            if (i >= n || m > expect) return false;
            b = in[i++], m += b;
        } while (b == 255);
        m += 4;
        if (m > expect - o) return false;
        for (; m; m--, o++) out[o] = out[o - off];
    }
    return false;  // (must end in literals)
}

static struct {
    // host: the world offered now and the one before (a guest still fetching it), what was asked for
    struct XferOffer { uint64_t id, hash, ok_ns; uint8_t *w; uint32_t wn, an, bn; } off[2];
    bool wanted;
    int refuse;  // COOP_WORLD_*: why there is none
    uint64_t refuse_ns;
    double tokens[COOP_MAX_PLAYERS];  // bytes each guest may be sent now
    uint64_t token_ns[COOP_MAX_PLAYERS];
    uint64_t ready_ns[COOP_MAX_PLAYERS], ready_session[COOP_MAX_PLAYERS];
    struct { uint64_t session, id, at_ns; uint32_t epoch; } hello[COOP_MAX_PLAYERS];
    // guest: what it is fetching
    int state, error;  // COOP_FETCH_*, COOP_WORLD_*
    uint64_t session, id, hash, since_ns, heard_ns, next_ns, cut_ns;
    uint32_t wn, an, bn, chunks, got, first, requests, again;
    double window, thresh;
    uint8_t *w, *raw, *have;
    uint64_t *req;
} xf;
static uint64_t xf_hello_id;  // (guest: the world it plays in; kept over a network stop / start)
static uint32_t xf_hello_epoch;

static uint64_t xf_hash(const uint8_t *d, size_t n) { return siphash24(0x426f7457436f6f70ull, 0x576f726c64536176ull, d, n); }
static CoopXferHead xf_head(int kind, uint64_t echo, uint64_t id) {
    return (CoopXferHead){.magic = COOP_XFER_MAGIC, .version = COOP_VERSION_OWN, .kind = (uint8_t)kind, .session = local_session, .echo = echo, .id = id};
}

// ---- host
static void xf_offer_free(struct XferOffer *o) {
    free(o->w);
    memset(o, 0, sizeof *o);
}
bool coop_net_offer_wanted(void) {
    pthread_mutex_lock(&lock);
    bool w = running && host_mode && xf.wanted;
    pthread_mutex_unlock(&lock);
    return w;
}
bool coop_net_offer_world(const void *a, size_t an, const void *b, size_t bn, uint64_t *id) {
    if (!a || !an || an > XFER_A_MAX || bn > XFER_B_MAX || (bn && !b)) return false;
    uint32_t n = (uint32_t)(an + bn);
    struct XferOffer o = {.an = (uint32_t)an, .bn = (uint32_t)bn, .ok_ns = plat_now_ns()};
    uint8_t *raw = malloc(n);
    o.w = malloc(lz_bound(n));
    if (raw) memcpy(raw, a, an), memcpy(raw + an, bn ? b : "", bn);
    if (raw && o.w) o.wn = lz_pack(raw, n, o.w), o.hash = xf_hash(raw, n);
    free(raw);
    if (!o.wn || !random_bytes(&o.id, sizeof o.id)) { free(o.w); return false; }
    if (!o.id) o.id = 1;
    pthread_mutex_lock(&lock);
    bool ok = running && host_mode;
    if (ok) {
        xf_offer_free(&xf.off[1]);
        xf.off[1] = xf.off[0], xf.off[0] = o;
        xf.wanted = false, xf.refuse = 0;
    }
    pthread_mutex_unlock(&lock);
    if (!ok) free(o.w);
    else LOG("[coop] the world offered: %u bytes, %u on the wire\n", n, o.wn);
    if (id) *id = o.id;
    return ok;
}
bool coop_net_offer_same(void) {
    pthread_mutex_lock(&lock);
    bool ok = xf.off[0].id != 0;
    if (ok) xf.off[0].ok_ns = plat_now_ns(), xf.wanted = false, xf.refuse = 0;
    pthread_mutex_unlock(&lock);
    return ok;
}
void coop_net_offer_refuse(int reason) {
    pthread_mutex_lock(&lock);
    xf.refuse = reason, xf.refuse_ns = plat_now_ns(), xf.wanted = false;
    pthread_mutex_unlock(&lock);
}
bool coop_net_guest_world(int pid, uint64_t *id, uint32_t *epoch, uint64_t *session) {
    if (pid < 1 || pid >= COOP_MAX_PLAYERS) return false;
    pthread_mutex_lock(&lock);
    bool ok = running && host_mode && conn[pid].used && xf.hello[pid].id && xf.hello[pid].session == conn[pid].session &&
              plat_now_ns() - xf.hello[pid].at_ns < CONN_FORGET_NS;
    if (ok && id) *id = xf.hello[pid].id;
    if (ok && epoch) *epoch = xf.hello[pid].epoch;
    if (ok && session) *session = xf.hello[pid].session;
    pthread_mutex_unlock(&lock);
    return ok;
}

static double xf_rate(void) {  // bytes a second
    static double r;
    if (!r) {
        const char *e = getenv("SAVAGEWIND_COOP_XFER_KBPS");
        r = (e && atoi(e) > 0 ? atoi(e) : 1024) * 1024.0;
    }
    return r;
}
// Keep a transfer already handed to a guest exclusive until it finishes or times out.
static bool xf_blocks_pc(uint64_t now) {
    for (int g = 1; g < COOP_MAX_PLAYERS; g++) {
        if (!conn_recent(g, now)) continue;
        if (xf.ready_session[g] == conn[g].session && now - xf.ready_ns[g] <= CONN_FORGET_NS) return true;
        if (xf.hello[g].id && xf.hello[g].session == conn[g].session &&
            now - xf.hello[g].at_ns <= CONN_FORGET_NS) return true;
    }
    return false;
}

static void xf_info(int g, const struct sockaddr_in *to, uint64_t now) {  // (lock held) what there is, to guest g
    CoopXferInfo q = {.h = xf_head(XF_INFO, conn[g].session, 0)};
    const struct XferOffer *o = &xf.off[0];
    if (world_locked_by_pc(now))
        q.h.status = XF_REFUSED, q.h.reason = COOP_WORLD_HOST_IN_SESSION;
    else if (xf.refuse && now - xf.refuse_ns < XFER_FRESH_NS) q.h.status = XF_REFUSED, q.h.reason = (uint8_t)xf.refuse;
    else if (o->id && now - o->ok_ns < XFER_FRESH_NS && !xf.wanted) {
        q.h.status = XF_READY, q.h.id = o->id, q.wire = o->wn, q.a = o->an, q.b = o->bn, q.hash = o->hash;
        xf.ready_session[g] = conn[g].session, xf.ready_ns[g] = now;
    }
    else q.h.status = XF_PREPARING, xf.wanted = true;  // (coop_session.c reads the save and offers it)
    coop_sendto(sock, &q, (int)sizeof q, to);
}
static void xf_host_rx(int g, const CoopXferHead *h, const unsigned char *wire, int n, uint64_t now) {  // (lock held)
    if (h->status || h->reason) return;
    const struct sockaddr_in *to = &conn[g].addr;
    if (h->kind == XF_ASK && n == (int)sizeof *h) xf_info(g, to, now);
    else if (world_locked_by_pc(now)) return;
    else if (h->kind == XF_HELLO && n == (int)sizeof(CoopXferHello)) {
        CoopXferHello q;
        memcpy(&q, wire, sizeof q);
        if (!h->id || q.pad) return;
        if (xf.hello[g].id != h->id || xf.hello[g].session != h->session) LOG("[coop] player %d is in our world\n", g);
        xf.hello[g].session = h->session, xf.hello[g].id = h->id, xf.hello[g].epoch = q.epoch, xf.hello[g].at_ns = now;
    } else if (h->kind == XF_WANT && n == (int)sizeof(CoopXferWant)) {
        CoopXferWant q;
        memcpy(&q, wire, sizeof q);
        xf.ready_session[g] = conn[g].session, xf.ready_ns[g] = now;
        const struct XferOffer *o = &xf.off[h->id && h->id == xf.off[1].id];
        if (!h->id || o->id != h->id) {
            CoopXferInfo gone = {.h = xf_head(XF_INFO, conn[g].session, h->id)};
            gone.h.status = XF_GONE;
            coop_sendto(sock, &gone, (int)sizeof gone, to);
            return;
        }
        uint32_t chunks = (o->wn + XFER_CHUNK - 1) / XFER_CHUNK;
        if (q.pad || q.base >= chunks) return;
        double rate = xf_rate(), most = rate / 8 > 65536 ? 65536 : rate / 8 < 4096 ? 4096 : rate / 8;
        xf.tokens[g] += xf.token_ns[g] ? (double)(now - xf.token_ns[g]) * 1e-9 * rate : most;
        if (xf.tokens[g] > most) xf.tokens[g] = most;
        xf.token_ns[g] = now;
        for (uint32_t k = 0; k < XFER_WINDOW && q.base + k < chunks; k++) {
            if (!(q.bits[k / 32] >> (k % 32) & 1)) continue;
            uint32_t i = q.base + k, len = i + 1 < chunks ? XFER_CHUNK : o->wn - i * XFER_CHUNK;
            if (xf.tokens[g] < len) break;  // (asked for again later)
            xf.tokens[g] -= len + 60;
            CoopXferData d;
            d.h = xf_head(XF_DATA, conn[g].session, o->id), d.index = i, d.len = len;
            memcpy(d.data, o->w + (size_t)i * XFER_CHUNK, len);
            coop_sendto(sock, &d, (int)(offsetof(CoopXferData, data) + len), to);
        }
    }
}

// ---- guest
static void xf_fetch_free(void) {  // (lock held)
    free(xf.w), free(xf.raw), free(xf.have), free(xf.req);
    xf.w = xf.raw = xf.have = NULL, xf.req = NULL;
    xf.wn = xf.an = xf.bn = xf.chunks = xf.got = xf.first = 0;
    xf.id = 0;
}
static void xf_fail(int why) {
    LOG("[coop] the host's world not fetched (reason %d, %u of %u chunks)\n", why, xf.got, xf.chunks);
    xf_fetch_free();
    xf.state = COOP_FETCH_FAILED, xf.error = why;
}
static void xf_ask(uint64_t now) {  // (lock held) start asking (again)
    xf_fetch_free();
    xf.state = COOP_FETCH_ASKING, xf.error = 0, xf.session = peer_session, xf.since_ns = xf.heard_ns = now, xf.next_ns = 0;
}
bool coop_net_fetch_world(void) {
    pthread_mutex_lock(&lock);
    bool ok = running && !host_mode && !pc_mode && !guest_mixed && have_peer && xf.state != COOP_FETCH_ASKING && xf.state != COOP_FETCH_LOADING;
    if (ok) xf.again = xf.requests = 0, xf_ask(plat_now_ns());
    pthread_mutex_unlock(&lock);
    return ok;
}
void coop_net_fetch_cancel(void) {
    pthread_mutex_lock(&lock);
    xf_fetch_free();
    xf.state = COOP_FETCH_IDLE, xf.error = 0;
    pthread_mutex_unlock(&lock);
}
void coop_net_fetch_status(CoopFetchStatus *out) {
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&lock);
    out->state = running ? xf.state : COOP_FETCH_FAILED, out->error = running ? xf.error : COOP_WORLD_LOST;
    out->total = xf.wn;
    out->done = xf.got >= xf.chunks ? xf.wn : xf.got * XFER_CHUNK;
    pthread_mutex_unlock(&lock);
}
bool coop_net_fetch_take(uint8_t **a, size_t *an, uint8_t **b, size_t *bn, uint64_t *id) {
    pthread_mutex_lock(&lock);
    bool ok = xf.state == COOP_FETCH_DONE && xf.raw;
    if (ok) {
        *a = malloc(xf.an), *b = malloc(xf.bn ? xf.bn : 1);
        ok = *a && *b;
        if (ok) {
            memcpy(*a, xf.raw, xf.an), memcpy(*b, xf.raw + xf.an, xf.bn);
            *an = xf.an, *bn = xf.bn, *id = xf.id;
        } else free(*a), free(*b);
        xf_fetch_free();
        xf.state = COOP_FETCH_IDLE;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
void coop_net_session_set(uint64_t id, uint32_t epoch) {
    pthread_mutex_lock(&lock);
    xf_hello_id = id, xf_hello_epoch = epoch;
    pthread_mutex_unlock(&lock);
}

// (lock held) Ask for what is missing, at most a window of it on its way at once
static void xf_request(uint64_t now, bool tick) {
    uint64_t rto = (uint64_t)(pings[0] >= 0 ? pings[0] : 200) * 2000000ull + 80000000ull;
    if (rto > 2000000000ull) rto = 2000000000ull;
    while (xf.first < xf.chunks && xf.have[xf.first]) xf.first++;
    uint32_t end = xf.first + XFER_WINDOW < xf.chunks ? xf.first + XFER_WINDOW : xf.chunks, flying = 0;
    bool lost = false;
    for (uint32_t i = xf.first; i < end; i++) {
        if (xf.have[i] || !xf.req[i]) continue;
        if (now - xf.req[i] < rto) flying++;
        else lost = true;
    }
    if (lost && now - xf.cut_ns > rto) {
        xf.window = xf.window * 0.7 < 4 ? 4 : xf.window * 0.7;
        xf.thresh = xf.window, xf.cut_ns = now;
    }
    int room = (int)xf.window - (int)flying;
    if (room <= 0 || (!tick && room < 4 && flying)) return;  // (a few at a time)
    CoopXferWant q = {.h = xf_head(XF_WANT, peer_session, xf.id), .base = xf.first};
    bool any = false;
    for (uint32_t i = xf.first; i < end && room; i++) {
        if (xf.have[i] || (xf.req[i] && now - xf.req[i] < rto)) continue;
        q.bits[(i - xf.first) / 32] |= 1u << ((i - xf.first) % 32);
        xf.req[i] = now, room--, any = true;
    }
    if (any) xf.requests++, coop_sendto(sock, &q, (int)sizeof q, &peer);
}
static void xf_finish(uint64_t now) {  // (lock held) every chunk is here
    xf.raw = malloc((size_t)xf.an + xf.bn);
    if (!xf.raw) { xf_fail(COOP_WORLD_MEMORY); return; }
    if (!lz_unpack(xf.w, xf.wn, xf.raw, xf.an + xf.bn) || xf_hash(xf.raw, (size_t)xf.an + xf.bn) != xf.hash) { xf_fail(COOP_WORLD_DAMAGED); return; }
    LOG("[coop] the host's world fetched: %u bytes (%u on the wire) in %.1f s, %u requests\n", xf.an + xf.bn, xf.wn,
        (now - xf.since_ns) * 1e-9, xf.requests);
    xf.state = COOP_FETCH_DONE;
}
static void xf_guest_rx(const CoopXferHead *h, const unsigned char *wire, int n, uint64_t now) {  // (lock held)
    if (h->kind == XF_INFO && n == (int)sizeof(CoopXferInfo)) {
        CoopXferInfo q;
        memcpy(&q, wire, sizeof q);
        if (q.pad) return;
        if (xf.state == COOP_FETCH_LOADING && h->status == XF_GONE && h->id == xf.id) {  // (the host's save changed twice meanwhile)
            if (++xf.again > 5) xf_fail(COOP_WORLD_LOST);
            else xf_ask(now);
            return;
        }
        if (xf.state != COOP_FETCH_ASKING) return;
        xf.heard_ns = now;
        if (h->status == XF_REFUSED) {
            xf_fail(h->reason >= COOP_WORLD_HOST_FIRST && h->reason <= COOP_WORLD_HOST_LAST ? h->reason : COOP_WORLD_HOST_ERROR);
            return;
        }
        if (h->status != XF_READY) return;
        if (!h->id || !q.a || q.a > XFER_A_MAX || q.b > XFER_B_MAX || !q.wire || q.wire > lz_bound(q.a + q.b)) { xf_fail(COOP_WORLD_DAMAGED); return; }
        uint32_t chunks = (q.wire + XFER_CHUNK - 1) / XFER_CHUNK;
        xf.w = malloc(q.wire), xf.have = calloc(chunks, 1), xf.req = calloc(chunks, sizeof *xf.req);
        if (!xf.w || !xf.have || !xf.req) { xf_fail(COOP_WORLD_MEMORY); return; }
        xf.id = h->id, xf.hash = q.hash, xf.wn = q.wire, xf.an = q.a, xf.bn = q.b, xf.chunks = chunks;
        xf.got = xf.first = 0, xf.window = 16, xf.thresh = 96, xf.cut_ns = now;
        xf.since_ns = now;
        xf.state = COOP_FETCH_LOADING;
        xf_request(now, true);
    } else if (h->kind == XF_DATA && n > (int)offsetof(CoopXferData, data) && n <= (int)sizeof(CoopXferData)) {
        uint32_t index, len;
        memcpy(&index, wire + offsetof(CoopXferData, index), 4);
        memcpy(&len, wire + offsetof(CoopXferData, len), 4);
        if (xf.state != COOP_FETCH_LOADING || h->id != xf.id || index >= xf.chunks ||
            len != (index + 1 < xf.chunks ? XFER_CHUNK : xf.wn - index * XFER_CHUNK) || n != (int)(offsetof(CoopXferData, data) + len)) return;
        xf.heard_ns = now;
        if (xf.have[index]) return;
        memcpy(xf.w + (size_t)index * XFER_CHUNK, wire + offsetof(CoopXferData, data), len);
        xf.have[index] = 1, xf.got++;
        xf.window += xf.window < xf.thresh ? 1 : 1 / xf.window;
        if (xf.window > 96) xf.window = 96;
        if (xf.got == xf.chunks) xf_finish(now);
        else xf_request(now, false);
    }
}

// A datagram that starts with "SWCT" (its tag was right)
static void xfer_rx(const unsigned char *wire, int n, const struct sockaddr_in *from) {
    CoopXferHead h;
    if (n < (int)sizeof h) return;
    memcpy(&h, wire, sizeof h);
    if (h.version != COOP_VERSION_OWN) return;
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns();
    int pid = sender_of(from, h.session, h.echo, 0);  // (host: the admitted guest at that address; guest: 0, its host)
    if (host_mode && pid > 0) xf_host_rx(pid, &h, wire, n, now);
    else if (!host_mode && pid == 0) xf_guest_rx(&h, wire, n, now);
    pthread_mutex_unlock(&lock);
}
// (net thread) after every datagram and at least every send interval
static void xfer_tick(uint64_t now) {
    static uint64_t next_ns;
    if (now < next_ns) return;
    next_ns = now + 20000000ull;
    pthread_mutex_lock(&lock);
    bool up = !host_mode && have_peer && peer_session;
    if (xf.state == COOP_FETCH_ASKING) {
        if (now - xf.heard_ns > XFER_SILENT_NS) xf_fail(up ? COOP_WORLD_NO_ANSWER : COOP_WORLD_LOST);
        else if (now - xf.since_ns > XFER_PREPARE_NS) xf_fail(COOP_WORLD_NO_ANSWER);
        else if (up && now >= xf.next_ns) {
            xf.next_ns = now + 400000000ull;
            xf.session = peer_session;
            CoopXferHead q = xf_head(XF_ASK, peer_session, 0);
            coop_sendto(sock, &q, (int)sizeof q, &peer);
        }
    } else if (xf.state == COOP_FETCH_LOADING) {
        if (now - xf.heard_ns > XFER_SILENT_NS) xf_fail(COOP_WORLD_LOST);
        else if (up && peer_session != xf.session) {  // (the host restarted: its offer is another)
            if (++xf.again > 5) xf_fail(COOP_WORLD_LOST);
            else xf_ask(now);
        } else if (up) xf_request(now, true);
    }
    static uint64_t hello_ns;
    static uint32_t hello_epoch;
    if (up && xf_hello_id && (now >= hello_ns || hello_epoch != xf_hello_epoch)) {
        hello_ns = now + 2000000000ull, hello_epoch = xf_hello_epoch;
        CoopXferHello q = {.h = xf_head(XF_HELLO, peer_session, xf_hello_id), .epoch = xf_hello_epoch};
        coop_sendto(sock, &q, (int)sizeof q, &peer);
    }
    pthread_mutex_unlock(&lock);
}
// (lock held) the network stopped: everything fetched or offered is forgotten
static void xfer_stop(void) {
    xf_fetch_free();
    xf_offer_free(&xf.off[0]), xf_offer_free(&xf.off[1]);
    memset(&xf, 0, sizeof xf);
}
