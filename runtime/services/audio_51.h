#ifndef BOTW_AUDIO_51_H
#define BOTW_AUDIO_51_H

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    AUDIO_51_CHANNELS = 6,
    AUDIO_51_RING_FRAMES = 16384,  // 341 ms @ 48 kHz (power of two)
};

typedef struct {
    float data[AUDIO_51_RING_FRAMES * AUDIO_51_CHANNELS];
    _Atomic uint32_t rpos;
    _Atomic uint32_t wpos;
    _Atomic uint64_t underflow_frames;
    _Atomic uint64_t overflow_frames;
} Audio51Ring;

typedef struct {
    double sum_sq[AUDIO_51_CHANNELS];
    float peak[AUDIO_51_CHANNELS];
    uint64_t frames;
} Audio51Diag;

static inline float audio_51_soft_clip(float x) {
    float a = fabsf(x);
    if (!(a > 0.9f)) return a == a ? x : 0.0f;  // (NaN: silence)
    return copysignf(0.9f + 0.1f * tanhf((a - 0.9f) * 10.0f), x);
}

static inline void audio_51_default_map(uint8_t out[AUDIO_51_CHANNELS]) {
    for (uint8_t i = 0; i < AUDIO_51_CHANNELS; i++) out[i] = i;
}

// Parse comma-separated 6-element permutation "0,1,2,3,4,5" (FL,FR,FC,LFE,BL,BR); falls back to identity if invalid.
static inline bool audio_51_parse_map(const char *spec, uint8_t out[AUDIO_51_CHANNELS]) {
    audio_51_default_map(out);
    if (!spec || !*spec) return false;
    uint8_t cand[AUDIO_51_CHANNELS];
    uint32_t seen = 0;
    const char *p = spec;
    for (int i = 0; i < AUDIO_51_CHANNELS; i++) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p < '0' || *p > '5') return false;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v >= AUDIO_51_CHANNELS) return false;
        if (seen & (1u << (uint32_t)v)) return false;
        seen |= 1u << (uint32_t)v;
        cand[i] = (uint8_t)v;
        p = end;
        if (i < AUDIO_51_CHANNELS - 1) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p != ',') return false;
            p++;
        }
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '\0' || seen != 0x3Fu) return false;
    memcpy(out, cand, AUDIO_51_CHANNELS);
    return true;
}

static inline void audio_51_ring_init(Audio51Ring *q) {
    memset(q->data, 0, sizeof(q->data));
    atomic_store_explicit(&q->rpos, 0, memory_order_relaxed);
    atomic_store_explicit(&q->wpos, 0, memory_order_relaxed);
    atomic_store_explicit(&q->underflow_frames, 0, memory_order_relaxed);
    atomic_store_explicit(&q->overflow_frames, 0, memory_order_relaxed);
}

static inline uint32_t audio_51_ring_avail(const Audio51Ring *q) {
    uint32_t w = atomic_load_explicit(&q->wpos, memory_order_acquire);
    uint32_t r = atomic_load_explicit(&q->rpos, memory_order_acquire);
    uint32_t d = w - r;
    return d <= AUDIO_51_RING_FRAMES ? d : 0;
}

static inline uint32_t audio_51_ring_space(const Audio51Ring *q) {
    uint32_t avail = audio_51_ring_avail(q);
    return AUDIO_51_RING_FRAMES - avail;
}

static inline uint32_t audio_51_ring_write(Audio51Ring *q, const float *src, uint32_t nframes) {
    if (!q || !src || !nframes) return 0;
    uint32_t w = atomic_load_explicit(&q->wpos, memory_order_relaxed);
    uint32_t r = atomic_load_explicit(&q->rpos, memory_order_acquire);
    uint32_t used = w - r;
    uint32_t space = used <= AUDIO_51_RING_FRAMES ? (AUDIO_51_RING_FRAMES - used) : 0;
    uint32_t n = nframes <= space ? nframes : space;
    if (n < nframes)
        atomic_fetch_add_explicit(&q->overflow_frames, (uint64_t)(nframes - n), memory_order_relaxed);
    if (!n) return 0;
    uint32_t idx = w & (AUDIO_51_RING_FRAMES - 1u);
    uint32_t first = AUDIO_51_RING_FRAMES - idx;
    if (first > n) first = n;
    memcpy(q->data + (size_t)idx * AUDIO_51_CHANNELS, src, (size_t)first * AUDIO_51_CHANNELS * sizeof(float));
    if (n > first) {
        memcpy(q->data, src + (size_t)first * AUDIO_51_CHANNELS,
               (size_t)(n - first) * AUDIO_51_CHANNELS * sizeof(float));
    }
    atomic_store_explicit(&q->wpos, w + n, memory_order_release);
    return n;
}

static inline uint32_t audio_51_ring_read_scaled(Audio51Ring *q, float *dst, uint32_t nframes, float gain) {
    if (!q || !dst || !nframes) return 0;
    uint32_t r = atomic_load_explicit(&q->rpos, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&q->wpos, memory_order_acquire);
    uint32_t avail = w - r;
    if (avail > AUDIO_51_RING_FRAMES) avail = AUDIO_51_RING_FRAMES;
    uint32_t n = nframes <= avail ? nframes : avail;
    if (n) {
        uint32_t idx = r & (AUDIO_51_RING_FRAMES - 1u);
        uint32_t first = AUDIO_51_RING_FRAMES - idx;
        if (first > n) first = n;
        const float *p0 = q->data + (size_t)idx * AUDIO_51_CHANNELS;
        for (size_t i = 0, cnt = (size_t)first * AUDIO_51_CHANNELS; i < cnt; i++) dst[i] = p0[i] * gain;
        if (n > first) {
            float *d1 = dst + (size_t)first * AUDIO_51_CHANNELS;
            for (size_t i = 0, cnt = (size_t)(n - first) * AUDIO_51_CHANNELS; i < cnt; i++) d1[i] = q->data[i] * gain;
        }
        atomic_store_explicit(&q->rpos, r + n, memory_order_release);
    }
    if (n < nframes) {
        memset(dst + (size_t)n * AUDIO_51_CHANNELS, 0,
               (size_t)(nframes - n) * AUDIO_51_CHANNELS * sizeof(float));
        atomic_fetch_add_explicit(&q->underflow_frames, (uint64_t)(nframes - n), memory_order_relaxed);
    }
    return n;
}

static inline void audio_51_mix_sample(const float in_raw[AUDIO_51_CHANNELS], const uint8_t map[AUDIO_51_CHANNELS],
                                       float out6[AUDIO_51_CHANNELS]) {
    for (int c = 0; c < AUDIO_51_CHANNELS; c++) {
        uint8_t src_idx = map[c] < AUDIO_51_CHANNELS ? map[c] : (uint8_t)c;
        out6[c] = audio_51_soft_clip(in_raw[src_idx] / 32768.0f);
    }
}

static inline void audio_51_diag_accum(Audio51Diag *d, const float *buf6, uint32_t nframes) {
    if (!d || !buf6 || !nframes) return;
    for (uint32_t i = 0; i < nframes; i++) {
        const float *f = buf6 + (size_t)i * AUDIO_51_CHANNELS;
        for (int c = 0; c < AUDIO_51_CHANNELS; c++) {
            float s = f[c];
            float a = fabsf(s);
            d->sum_sq[c] += (double)s * (double)s;
            if (a > d->peak[c]) d->peak[c] = a;
        }
    }
    d->frames += nframes;
}

static inline double audio_51_diag_dbfs(const Audio51Diag *d, int ch) {
    if (!d || !d->frames || ch < 0 || ch >= AUDIO_51_CHANNELS) return -120.0;
    double mean_sq = d->sum_sq[ch] / (double)d->frames;
    return 10.0 * log10(mean_sq + 1e-12);
}

static inline void audio_51_diag_reset(Audio51Diag *d) {
    memset(d, 0, sizeof(*d));
}

#endif
