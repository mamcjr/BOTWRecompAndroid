// SPIR-V words <-> a byte stream a general compressor does well on (shader_pack.c: zlib after it, ~5x on translated
// shaders against ~3x without). Ids are written as the distance to the last result id, everything as varints. No table
// of operand kinds: an operand that isn't an id only costs a byte more. Lossless for any stream of whole instructions.
#ifndef VK_SPV_CODEC_H
#define VK_SPV_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline size_t spv_codec_bound(size_t nwords) { return 20u + nwords * 10u; }

// How an instruction's operands are written: 0 as they are, 1 type + result id + ids, 2 ids, 3 a result id
static inline int spv_codec_class(uint32_t op, uint32_t wc) {
    switch (op) {
    case 62: case 246: case 247: case 249: case 250: return 2;  // OpStore, merges, branches
    case 248: return wc == 2 ? 3 : 0;                             // OpLabel
    case 71: case 72: case 99: case 224: case 225: case 253: case 254: return 0;  // decorations, OpImageWrite, barriers, returns
    default: return op >= 54 && wc >= 3 ? 1 : 0;
    }
}

static inline uint32_t spv_codec_zig(uint32_t d) { return (d << 1) ^ (uint32_t)-(int32_t)(d >> 31); }
static inline uint32_t spv_codec_zag(uint32_t v) { return (v >> 1) ^ (uint32_t)-(int32_t)(v & 1u); }
static inline uint8_t *spv_codec_put(uint8_t *o, uint32_t v) {
    while (v >= 0x80u) { *o++ = (uint8_t)(v | 0x80u); v >>= 7; }
    *o++ = (uint8_t)v;
    return o;
}
static inline bool spv_codec_get(const uint8_t **in, const uint8_t *end, uint32_t *out) {
    uint32_t v = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        if (*in >= end) return false;
        uint8_t b = *(*in)++;
        v |= (uint32_t)(b & 0x7Fu) << shift;
        if (!(b & 0x80u)) { *out = v; return true; }
    }
    return false;
}

// Bytes written to out (spv_codec_bound(n) of room), 0: not a stream of whole instructions
static inline size_t spv_codec_encode(const uint32_t *w, size_t n, uint8_t *out) {
    if (!w || n <= 5) return 0;
    uint8_t *o = out;
    memcpy(o, w, 20);
    o += 20;
    uint32_t last = 0;
    for (size_t i = 5; i < n;) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xFFFFu;
        if (!wc || wc > n - i) return 0;
        o = spv_codec_put(o, op);
        o = spv_codec_put(o, wc);
        const uint32_t *a = w + i + 1;
        uint32_t na = wc - 1, k = 0;
        int c = spv_codec_class(op, wc);
        if (c == 1) o = spv_codec_put(o, a[k++]);
        if (c == 1 || c == 3) { o = spv_codec_put(o, spv_codec_zig(a[k] - last)); last = a[k++]; }
        for (; k < na; k++) o = spv_codec_put(o, c ? spv_codec_zig(last - a[k]) : a[k]);
        i += wc;
    }
    return (size_t)(o - out);
}

// false: not exactly n words of whole instructions
static inline bool spv_codec_decode(const uint8_t *in, size_t len, uint32_t *w, size_t n) {
    if (!in || !w || len < 20 || n <= 5) return false;
    const uint8_t *end = in + len;
    memcpy(w, in, 20);
    in += 20;
    uint32_t last = 0, v = 0;
    for (size_t i = 5; i < n;) {
        uint32_t op, wc;
        if (!spv_codec_get(&in, end, &op) || !spv_codec_get(&in, end, &wc)) return false;
        if (op > 0xFFFFu || !wc || wc > 0xFFFFu || wc > n - i) return false;
        w[i] = wc << 16 | op;
        uint32_t *a = w + i + 1;
        uint32_t na = wc - 1, k = 0;
        int c = spv_codec_class(op, wc);
        if (c == 1 && !spv_codec_get(&in, end, &a[k++])) return false;
        if (c == 1 || c == 3) {
            if (!spv_codec_get(&in, end, &v)) return false;
            last += spv_codec_zag(v);
            a[k++] = last;
        }
        for (; k < na; k++) {
            if (!spv_codec_get(&in, end, &v)) return false;
            a[k] = c ? last - spv_codec_zag(v) : v;
        }
        i += wc;
    }
    return in == end;
}

#endif
