// (BOTWRecompAndroid, 2026-11-30) Wire packing and fragmenting for coop_net.c, kept apart so it can be tested alone
// (tools/test_coop_wire.c includes this file). Nothing here touches a socket or the game.
//
// Why: the state packet is 1464 B (+ 8 B tag = 1472 B of UDP payload, a full 1500 B Ethernet packet). Any tunnel,
// IPv6 (+20 B of header) or a 1280 B mobile path fragments it, and a lost fragment loses the whole datagram. So no
// datagram goes out above WIRE_LIMIT (1200 B of UDP payload, tag included).
//
//   1. The datagram is packed with a zero-run code (the state packet is mostly zero-padded 32-byte names):
//        control byte c < 0x80: the next c + 1 bytes are literal; c >= 0x80: (c & 0x7f) + 1 zero bytes.
//      The code never grows its input by more than 1 byte in 128 (one control byte per literal run); when it does
//      not make the datagram smaller, the datagram goes raw (flag bit 0 clear).
//   2. If the result is still above the limit it is split into 2 or more fragments of nearly equal size.
//   Each frame has a 14-byte header (little endian):
//        0 "SWCZ"  4 flags (bit 0: packed)  5 index  6 count  7 0  8 message id  10 encoded length  12 original length
//   and gets its own SipHash tag (coop_sendto), so a fragment is authenticated before it is looked at.
//   Plain datagrams (no SWCZ header) are the old form: the receiver accepts both, and answers each address in the form
//   it last received from it (a peer that cannot unpack, e.g. the PC mod, is answered plain). SAVAGEWIND_COOP_PLAIN=1
//   makes this side send plain only.
// The receiver is fed hostile bytes: every field is checked, nothing is trusted for a length or an index.
#ifndef COOP_WIRE_INC
#define COOP_WIRE_INC
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifndef COOP_TAG
#define COOP_TAG 8
#endif
#define WIRE_LIMIT 1200                         // the largest UDP payload we send, tag included
#define WIRE_MAGIC 0x5a435753u                  // "SWCZ"
#define WIRE_HDR 14
#define WIRE_FRAME_MAX (WIRE_LIMIT - COOP_TAG)  // a frame without its tag
#define WIRE_FRAG_MAX (WIRE_FRAME_MAX - WIRE_HDR)
#define WIRE_ORIG_MAX 2048                      // the largest datagram it carries
#define WIRE_ENC_MAX (WIRE_ORIG_MAX + WIRE_ORIG_MAX / 128 + 2)
#define WIRE_FRAGS_MAX 8  // (a datagram needs 2 at most; more only when a test shrinks the frames)
#define WIRE_ASM_SLOTS 8
#define WIRE_ASM_PER_SENDER 2
#define WIRE_ASM_TIMEOUT_NS 250000000ull
#define WIRE_PACKED 1u

static inline void wire_put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static inline unsigned wire_get16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }

// out: the packed bytes; returns their count, or -1 when they would not fit cap
static int wire_rle_encode(const uint8_t *in, int n, uint8_t *out, int cap) {
    int o = 0, i = 0;
    while (i < n) {
        int z = 0;
        while (i + z < n && in[i + z] == 0) z++;
        if (z >= 3) {  // (a run of 3 already saves a byte; shorter ones stay inside the literal bytes)
            while (z > 0) {
                int k = z > 128 ? 128 : z;
                if (o >= cap) return -1;
                out[o++] = (uint8_t)(0x80 | (k - 1));
                z -= k, i += k;
            }
            continue;
        }
        int s = i;  // literal: up to 128 bytes, ending before the next run of 3 zeros
        while (i < n && i - s < 128) {
            if (in[i] == 0 && i + 2 < n && in[i + 1] == 0 && in[i + 2] == 0) break;
            i++;
        }
        if (o + 1 + (i - s) > cap) return -1;
        out[o++] = (uint8_t)(i - s - 1);
        memcpy(out + o, in + s, (size_t)(i - s));
        o += i - s;
    }
    return o;
}
// Exactly `expect` bytes come out or it fails (-1): truncated, overlong, a literal run that runs past the input.
static int wire_rle_decode(const uint8_t *in, int n, uint8_t *out, int expect) {
    int i = 0, o = 0;
    while (i < n) {
        uint8_t c = in[i++];
        int k = (c & 0x7f) + 1;
        if (o + k > expect) return -1;
        if (c & 0x80) memset(out + o, 0, (size_t)k);
        else {
            if (i + k > n) return -1;
            memcpy(out + o, in + i, (size_t)k);
            i += k;
        }
        o += k;
    }
    return o == expect ? o : -1;
}

typedef struct {
    int n;                          // frames
    int len[WIRE_FRAGS_MAX];
    uint8_t buf[WIRE_FRAGS_MAX][WIRE_FRAME_MAX];
} WireOut;
// A datagram of n bytes as 1..WIRE_FRAGS_MAX frames (each at most WIRE_FRAME_MAX bytes, tag not counted). false: n is
// outside 1..WIRE_ORIG_MAX (or it would need more than WIRE_FRAGS_MAX frames).
static int wire_frag_max = WIRE_FRAG_MAX;  // SAVAGEWIND_COOP_WIRE_FRAG=<bytes>: smaller frames (tests of the fragmenting only)
static bool wire_encode(const uint8_t *in, int n, uint16_t id, WireOut *o) {
    if (n < 1 || n > WIRE_ORIG_MAX) return false;
    uint8_t enc[WIRE_ENC_MAX];
    int e = wire_rle_encode(in, n, enc, (int)sizeof enc);
    unsigned flags = WIRE_PACKED;
    const uint8_t *body = enc;
    if (e < 0 || e >= n) body = in, e = n, flags = 0;
    int count = (e + wire_frag_max - 1) / wire_frag_max;
    if (count > WIRE_FRAGS_MAX) return false;
    int per = (e + count - 1) / count;
    o->n = count;
    for (int i = 0; i < count; i++) {
        int off = i * per, len = i < count - 1 ? per : e - off;
        uint8_t *f = o->buf[i];
        f[0] = 'S', f[1] = 'W', f[2] = 'C', f[3] = 'Z';
        f[4] = (uint8_t)flags, f[5] = (uint8_t)i, f[6] = (uint8_t)count, f[7] = 0;
        wire_put16(f + 8, id), wire_put16(f + 10, (unsigned)e), wire_put16(f + 12, (unsigned)n);
        memcpy(f + WIRE_HDR, body + off, (size_t)len);
        o->len[i] = WIRE_HDR + len;
    }
    return true;
}
static inline bool wire_is_frame(const uint8_t *w, int n) {
    return n >= WIRE_HDR && w[0] == 'S' && w[1] == 'W' && w[2] == 'C' && w[3] == 'Z';
}

// ---- reassembly: a small fixed table (net thread only)
typedef struct {
    bool used;
    uint32_t ip;
    uint16_t port;      // the sender (network order, the same pair the connections use)
    uint16_t id, enc_len, orig_len;
    uint8_t flags, count, got;  // got: bit per index
    uint64_t first_ns;
    uint8_t buf[WIRE_ENC_MAX];
} WireAsm;
static WireAsm wire_asm[WIRE_ASM_SLOTS];
static uint32_t wire_rx_dropped;  // frames refused or timed out (tests, stats)

static int wire_finish(unsigned flags, const uint8_t *enc, int enc_len, int orig, uint8_t *out) {
    if (flags & WIRE_PACKED) return wire_rle_decode(enc, enc_len, out, orig);
    memcpy(out, enc, (size_t)orig);
    return orig;
}
// One received frame (tag already checked, without the tag): the datagram it completes, copied to out (cap bytes),
// returns its length; 0: kept, waiting for the rest; -1: refused.
static int wire_rx(const uint8_t *in, int n, uint32_t ip, uint16_t port, uint64_t now, uint8_t *out, int cap) {
    if (!wire_is_frame(in, n)) return -1;
    unsigned flags = in[4], idx = in[5], cnt = in[6], id = wire_get16(in + 8), enc = wire_get16(in + 10), orig = wire_get16(in + 12);
    if ((flags & ~WIRE_PACKED) || in[7] || cnt < 1 || cnt > WIRE_FRAGS_MAX || idx >= cnt || orig < 1 || orig > WIRE_ORIG_MAX ||
        (int)orig > cap || enc < 1 || enc > WIRE_ENC_MAX || ((flags & WIRE_PACKED) ? enc >= orig : enc != orig))
        return wire_rx_dropped++, -1;
    unsigned per = (enc + cnt - 1) / cnt;
    int last = (int)enc - (int)((cnt - 1) * per);
    if (per > WIRE_FRAG_MAX || last <= 0) return wire_rx_dropped++, -1;
    unsigned want = idx < cnt - 1 ? per : (unsigned)last;
    if ((unsigned)(n - WIRE_HDR) != want) return wire_rx_dropped++, -1;
    int r;
    if (cnt == 1) {
        r = wire_finish(flags, in + WIRE_HDR, (int)enc, (int)orig, out);
        if (r < 0) wire_rx_dropped++;
        return r;
    }
    WireAsm *slot = NULL, *oldest_mine = NULL, *oldest = NULL, *free_slot = NULL;
    int mine = 0;
    for (int i = 0; i < WIRE_ASM_SLOTS; i++) {
        WireAsm *s = &wire_asm[i];
        if (s->used && now - s->first_ns > WIRE_ASM_TIMEOUT_NS) {  // (a lost fragment loses its datagram)
            s->used = false;
            wire_rx_dropped++;
        }
        if (!s->used) { if (!free_slot) free_slot = s; continue; }
        if (!oldest || s->first_ns < oldest->first_ns) oldest = s;
        if (s->ip == ip && s->port == port) {
            mine++;
            if (s->id == id) slot = s;
            if (!oldest_mine || s->first_ns < oldest_mine->first_ns) oldest_mine = s;
        }
    }
    if (slot && (slot->flags != flags || slot->count != cnt || slot->enc_len != enc || slot->orig_len != orig))
        wire_rx_dropped++, slot->used = false, slot = NULL;  // (the same id again, after a wrap: the old, stale message goes)
    if (!slot) {  // a sender never holds more than WIRE_ASM_PER_SENDER messages at once
        slot = mine >= WIRE_ASM_PER_SENDER ? oldest_mine : free_slot ? free_slot : oldest;
        if (slot->used) wire_rx_dropped++;
        slot->used = true, slot->ip = ip, slot->port = port, slot->id = (uint16_t)id, slot->flags = (uint8_t)flags;
        slot->count = (uint8_t)cnt, slot->got = 0, slot->enc_len = (uint16_t)enc, slot->orig_len = (uint16_t)orig;
        slot->first_ns = now;
    }
    if (slot->got & (1u << idx)) return 0;  // (a duplicate)
    memcpy(slot->buf + idx * per, in + WIRE_HDR, want);
    slot->got |= (uint8_t)(1u << idx);
    if (slot->got != (1u << cnt) - 1) return 0;
    slot->used = false;
    r = wire_finish(slot->flags, slot->buf, slot->enc_len, slot->orig_len, out);
    if (r < 0) wire_rx_dropped++;
    return r;
}

// ---- which form does each peer speak? (net thread only)
#define WIRE_FORMS 32
#define WIRE_GUESS_NS 4000000000ull   // a peer never heard from is tried packed this long...
#define WIRE_SLICE_NS 1500000000ull   // ...then plain and packed in turn (an unpacked host only answers plain)
typedef struct {
    bool used, rx_any, rx_packed;
    uint32_t ip;
    uint16_t port;
    uint64_t first_tx_ns, use_ns;
} WireForm;
static WireForm wire_form[WIRE_FORMS];
static bool wire_plain_env;  // SAVAGEWIND_COOP_PLAIN=1
static WireForm *wire_form_get(uint32_t ip, uint16_t port, uint64_t now) {
    WireForm *old = &wire_form[0];
    for (int i = 0; i < WIRE_FORMS; i++) {
        WireForm *f = &wire_form[i];
        if (f->used && f->ip == ip && f->port == port) { f->use_ns = now; return f; }
        if (!f->used || (old->used && f->use_ns < old->use_ns)) old = f;
    }
    memset(old, 0, sizeof *old);
    old->used = true, old->ip = ip, old->port = port, old->first_tx_ns = old->use_ns = now;
    return old;
}
// A datagram whose tag was right came from this address, packed or not.
static void wire_form_seen(uint32_t ip, uint16_t port, bool packed, uint64_t now) {
    WireForm *f = wire_form_get(ip, port, now);
    f->rx_any = true, f->rx_packed = packed;
}
// Send to this address in the old plain form?
static bool wire_send_plain(uint32_t ip, uint16_t port, uint64_t now) {
    if (wire_plain_env) return true;
    WireForm *f = wire_form_get(ip, port, now);
    if (f->rx_any) return !f->rx_packed;
    uint64_t t = now - f->first_tx_ns;
    return t >= WIRE_GUESS_NS && ((t - WIRE_GUESS_NS) / WIRE_SLICE_NS) % 2 == 0;
}
// The wire size of a datagram of n bytes sent in the form chosen (what an answer to a request may not exceed).
static int wire_size_one(int n, bool plain) { return plain ? n + COOP_TAG : WIRE_HDR + n + COOP_TAG; }
#endif
