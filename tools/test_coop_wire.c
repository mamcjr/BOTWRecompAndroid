// Unit + fuzz test of runtime/coop_wire.inc (packing, fragmenting, reassembly, hostile input). Build with sanitizers:
//   gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra
//       -Wno-unused-function -o /tmp/test_coop_wire tools/test_coop_wire.c && /tmp/test_coop_wire
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/coop_wire.inc"

static uint64_t rng = 0x1234567887654321ull;
static uint32_t rnd(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return (uint32_t)((rng * 0x2545f4914f6cdd1dull) >> 32);
}
static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// a datagram like the game's: names zero padded, a few floats
static int make_dgram(uint8_t *b, int n, int density) {
    memset(b, 0, (size_t)n);
    for (int i = 0; i < n; i++)
        if ((int)(rnd() % 100) < density) b[i] = (uint8_t)(1 + rnd() % 255);
    return n;
}

static void test_rle(void) {
    uint8_t in[WIRE_ORIG_MAX], enc[WIRE_ENC_MAX], back[WIRE_ORIG_MAX];
    for (int iter = 0; iter < 20000; iter++) {
        int n = 1 + (int)(rnd() % WIRE_ORIG_MAX), dens = (int)(rnd() % 101);
        if (iter % 7 == 0) dens = 100;
        if (iter % 11 == 0) dens = 0;
        make_dgram(in, n, dens);
        int e = wire_rle_encode(in, n, enc, sizeof enc);
        CHECK(e > 0);
        CHECK(e <= n + (n + 127) / 128);  // the hard bound on expansion
        CHECK(wire_rle_decode(enc, e, back, n) == n && !memcmp(in, back, (size_t)n));
        CHECK(wire_rle_decode(enc, e, back, n + 1) == -1);   // wrong expected length
        if (n > 1) CHECK(wire_rle_decode(enc, e, back, n - 1) == -1);
    }
    // worst cases for expansion: no zeros; zeros in pairs; zero runs of exactly 3 around single bytes
    for (int pat = 0; pat < 4; pat++) {
        for (int i = 0; i < WIRE_ORIG_MAX; i++)
            in[i] = pat == 0 ? 1 : pat == 1 ? (i % 3 ? 1 : 0) : pat == 2 ? ((i % 4) ? 0 : 7) : (i % 3 == 2 ? 5 : 0);
        int e = wire_rle_encode(in, WIRE_ORIG_MAX, enc, sizeof enc);
        CHECK(e > 0 && e <= WIRE_ORIG_MAX + WIRE_ORIG_MAX / 128);
        CHECK(wire_rle_decode(enc, e, back, WIRE_ORIG_MAX) == WIRE_ORIG_MAX && !memcmp(in, back, WIRE_ORIG_MAX));
    }
    CHECK(wire_rle_encode(in, 100, enc, 3) == -1);
}

static int send_all(const uint8_t *d, int n, uint16_t id, uint64_t now, uint8_t *out, int *frames, int drop_mask, int reorder) {
    WireOut o;
    CHECK(wire_encode(d, n, id, &o));
    *frames = o.n;
    int got = 0, order[WIRE_FRAGS_MAX];
    for (int i = 0; i < WIRE_FRAGS_MAX; i++) order[i] = i;
    if (reorder) for (int i = o.n - 1; i > 0; i--) { int j = (int)(rnd() % (unsigned)(i + 1)), t = order[i]; order[i] = order[j], order[j] = t; }
    for (int k = 0; k < o.n; k++) {
        int i = order[k];
        CHECK(o.len[i] + COOP_TAG <= WIRE_LIMIT);  // nothing above the limit
        if (drop_mask & (1 << i)) continue;
        int r = wire_rx(o.buf[i], o.len[i], 0x0100007f, 47000, now, out, WIRE_ORIG_MAX);
        if (r > 0) got = r;
        CHECK(r >= 0);
    }
    return got;
}

static void test_roundtrip(void) {
    uint8_t d[WIRE_ORIG_MAX], out[WIRE_ORIG_MAX];
    uint64_t now = 1000000000ull;
    int max_frames = 0;
    for (int iter = 0; iter < 20000; iter++) {
        int n = 1 + (int)(rnd() % WIRE_ORIG_MAX);
        if (iter % 5 == 0) n = 1464;
        make_dgram(d, n, iter % 3 == 0 ? 100 : (int)(rnd() % 60));
        int frames = 0;
        int r = send_all(d, n, (uint16_t)iter, now, out, &frames, 0, iter & 1);
        CHECK(r == n && !memcmp(d, out, (size_t)n));
        if (frames > max_frames) max_frames = frames;
        now += 1000000;
    }
    CHECK(max_frames == 2);
    // small frames (SAVAGEWIND_COOP_WIRE_FRAG): many fragments, out of order, still whole
    wire_frag_max = 40;
    for (int iter = 0; iter < 5000; iter++) {
        int n = 1 + (int)(rnd() % 250), frames = 0;
        make_dgram(d, n, (int)(rnd() % 100));
        int r = send_all(d, n, (uint16_t)iter, now, out, &frames, 0, 1);
        CHECK(r == n && !memcmp(d, out, (size_t)n));
        CHECK(frames >= 1 && frames <= WIRE_FRAGS_MAX);
        if (frames > 1 && n > 100) CHECK(send_all(d, n, (uint16_t)(iter + 7), now, out, &frames, 1 << (rnd() % frames), 1) == 0);  // (one frame lost: nothing)
        now += 1000000;
    }
    { WireOut big; make_dgram(d, 1464, 100); CHECK(!wire_encode(d, 1464, 1, &big)); }  // (more than WIRE_FRAGS_MAX frames: refused)
    wire_frag_max = WIRE_FRAG_MAX;
    // a lost fragment loses the datagram, and the table recovers
    make_dgram(d, 1464, 100);
    int fr;
    CHECK(send_all(d, 1464, 1, now, out, &fr, 1, 0) == 0 && fr == 2);
    CHECK(send_all(d, 1464, 2, now, out, &fr, 2, 0) == 0);
    CHECK(send_all(d, 1464, 3, now + 2 * WIRE_ASM_TIMEOUT_NS, out, &fr, 0, 0) == 1464);
    // the slots of lost messages time out
    int used = 0;
    send_all(d, 1464, 4, now + 10 * WIRE_ASM_TIMEOUT_NS, out, &fr, 1, 0);
    for (int i = 0; i < WIRE_ASM_SLOTS; i++) used += wire_asm[i].used;
    CHECK(used == 1);
    // incomplete messages of one sender cannot take more than WIRE_ASM_PER_SENDER slots
    memset(wire_asm, 0, sizeof wire_asm);
    for (int id = 100; id < 120; id++) send_all(d, 1464, (uint16_t)id, now, out, &fr, 1, 0);
    used = 0;
    for (int i = 0; i < WIRE_ASM_SLOTS; i++) used += wire_asm[i].used;
    CHECK(used == WIRE_ASM_PER_SENDER);
    // a sender cannot push out other senders' complete work: another sender still gets a slot
    WireOut o;
    CHECK(wire_encode(d, 1464, 7, &o));
    CHECK(wire_rx(o.buf[0], o.len[0], 0x0200007f, 5000, now, out, sizeof out) == 0);
    CHECK(wire_rx(o.buf[1], o.len[1], 0x0200007f, 5000, now, out, sizeof out) == 1464);
}

// the frame sizes the game really has (state 1464, enemies 1280, events 1024, objects 800, tree 288, fauna ~690, name
// 272, pose 232, challenge 24, refusal 32), plain to raw and nothing above the limit
static void test_sizes(void) {
    static const int sizes[] = {1464, 1280, 1024, 800, 288, 692, 272, 232, 24, 32};
    uint8_t d[1500];
    for (unsigned k = 0; k < sizeof sizes / sizeof *sizes; k++)
        for (int dens = 0; dens <= 100; dens += 25) {
            make_dgram(d, sizes[k], dens);
            WireOut o;
            CHECK(wire_encode(d, sizes[k], 1, &o));
            int tot = 0;
            for (int i = 0; i < o.n; i++) { tot += o.len[i] + COOP_TAG; CHECK(o.len[i] + COOP_TAG <= WIRE_LIMIT); }
            CHECK(tot <= sizes[k] + (sizes[k] + 127) / 128 + o.n * (WIRE_HDR + COOP_TAG));  // worst case: raw + headers
        }
    CHECK(!wire_encode(d, 0, 1, &(WireOut){0}));
    CHECK(!wire_encode(d, WIRE_ORIG_MAX + 1, 1, &(WireOut){0}));
    CHECK(wire_size_one(24, false) == 24 + WIRE_HDR + COOP_TAG && wire_size_one(24, true) == 32);
}

// hostile input: nothing may crash, read or write out of bounds, or deliver more than cap
static void test_fuzz(void) {
    uint8_t d[WIRE_ORIG_MAX], out[WIRE_ORIG_MAX], f[WIRE_FRAME_MAX + 64];
    uint64_t now = 5000000000ull;
    long delivered = 0;
    for (int iter = 0; iter < 400000; iter++) {
        int n = 1 + (int)(rnd() % 1500), mode = (int)(rnd() % 6);
        make_dgram(d, n, (int)(rnd() % 80));
        WireOut o;
        wire_encode(d, n, (uint16_t)rnd(), &o);
        int i = (int)(rnd() % (unsigned)o.n), len = o.len[i];
        memcpy(f, o.buf[i], (size_t)len);
        switch (mode) {
        case 0: len = (int)(rnd() % (unsigned)(len + 1)); break;                       // truncated
        case 1: for (int b = (int)(rnd() % 4); b >= 0; b--) f[rnd() % (unsigned)len] ^= (uint8_t)(1u << (rnd() % 8)); break;  // bit flips
        case 2: for (int b = 4 + (int)(rnd() % 10); b < len; b++) f[b] = (uint8_t)rnd(); break;  // garbage body, good header
        case 3: for (int b = 4; b < WIRE_HDR; b++) f[b] = (uint8_t)rnd(); break;       // garbage header
        case 4: memcpy(f, "SWCZ", 4); for (int b = 4; b < len; b++) f[b] = (uint8_t)(rnd() % 4 ? rnd() : 0x80); break;
        default: len = (int)(rnd() % (WIRE_FRAME_MAX + 64)); for (int b = 0; b < len; b++) f[b] = (uint8_t)rnd(); memcpy(f, "SWCZ", 4); break;
        }
        if (len > (int)sizeof f) len = (int)sizeof f;
        int cap = mode == 5 ? 1464 : WIRE_ORIG_MAX;
        int r = wire_rx(f, len, (uint32_t)(rnd() % 3), (uint16_t)(rnd() % 2), now, out, cap);
        CHECK(r <= cap);
        if (r > 0) delivered++;
        now += (uint64_t)(rnd() % 3000000);
    }
    printf("fuzz: %ld frames of garbage completed a datagram (bit flips that stayed valid)\n", delivered);
    // random bytes into the decoder directly
    for (int iter = 0; iter < 200000; iter++) {
        int n = (int)(rnd() % 300), expect = (int)(rnd() % 2048);
        for (int b = 0; b < n; b++) f[b] = (uint8_t)rnd();
        int r = wire_rle_decode(f, n, out, expect);
        CHECK(r == -1 || r == expect);
    }
}

static void test_forms(void) {
    uint64_t t = 1000000000ull;
    wire_plain_env = false;
    memset(wire_form, 0, sizeof wire_form);
    CHECK(!wire_send_plain(1, 2, t));                                     // unknown peer: packed first
    CHECK(!wire_send_plain(1, 2, t + WIRE_GUESS_NS - 1));
    CHECK(wire_send_plain(1, 2, t + WIRE_GUESS_NS + 1));                  // never answered: plain in turn
    CHECK(!wire_send_plain(1, 2, t + WIRE_GUESS_NS + WIRE_SLICE_NS + 1)); // ...and packed again
    wire_form_seen(1, 2, true, t + 5);
    CHECK(!wire_send_plain(1, 2, t + 100 * WIRE_GUESS_NS));               // it spoke packed: packed
    wire_form_seen(1, 2, false, t + 6);
    CHECK(wire_send_plain(1, 2, t + 100 * WIRE_GUESS_NS));                // it spoke plain: plain
    CHECK(!wire_send_plain(9, 9, t));                                     // another address: its own entry
    for (uint32_t a = 0; a < 200; a++) wire_form_seen(a, 7, a & 1, t + a);  // the table is bounded and keeps the newest
    CHECK(wire_send_plain(199 - 1, 7, t + 300) == (((199 - 1) & 1) == 0));
    wire_plain_env = true;
    CHECK(wire_send_plain(5, 5, t));
    wire_plain_env = false;
}

int main(void) {
    test_rle();
    test_roundtrip();
    test_sizes();
    test_fuzz();
    test_forms();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
