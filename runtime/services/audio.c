// audren:u (audio renderer) and audout:u.
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <stdatomic.h>

#include <SDL3/SDL.h>

#include "../hle.h"
#include "../settings.h"
#include "../ipc.h"
#ifdef __ANDROID__
#include <sys/prctl.h>
static inline void audio_set_thread_name(const char *n) { prctl(PR_SET_NAME, n, 0, 0, 0); }
#else
static inline void audio_set_thread_name(const char *n) { (void)n; }
#endif
#include "audio_51.h"
#include "audio_recovery.h"
#ifdef __ANDROID__
#include <dlfcn.h>
#include <aaudio/AAudio.h>
#endif

// ------------------------------------------------------------------ audren: a CPU mixer modelled on
// Ryujinx's AudioRenderer (VoiceState / DataSourceHelper / StateUpdater, copies in notes/ryujinx_audio).
// Voices decode PCM16 / ADPCM wave buffers, resample to 48 kHz, and mix into their destination mix's
// buffers; sub mixes route into their destination; the final mix feeds the device sink, which we
// downmix to stereo and push to an SDL audio stream. Voices and sub mixes can go through a splitter instead (to
// several mixes, each with its own volumes). Effects other than reverb, the limiter, the 3D reverb and the auxiliary
// buffer are not implemented.
#define WB_COUNT 4
#define MIXBUF_MAX 24
#define HIST 4

typedef struct {
    uint64_t addr, size, ctx;
    uint32_t start, end, loop_start, loop_end;
    int32_t loop_count;
    uint8_t loop, eos, sent;  // sent = IsSendToAudioProcessor
} WaveBuf;

typedef struct {  // per channel resource, "VoiceUpdateState"
    uint8_t valid[WB_COUNT];
    uint32_t wb_index, consumed;
    uint64_t played;
    int32_t offset, loop_count;
    float fraction;
    int16_t hist[HIST];
    int16_t pred_scale, h0, h1;
    float bq[2][2];  // biquad filter state per voice filter
} ChanState;

typedef struct {
    float mix[MIXBUF_MAX], prev[MIXBUF_MAX];
    uint8_t used;
} ChanRes;

typedef struct {
    uint8_t in_use, is_new, play_state;  // play_state: 0 started, 1 stopped, 2 stopping, 3 paused
    uint8_t fmt, chans, drop;
    uint32_t rate, wb_count, flush;
    float pitch, volume, prev_volume;
    int32_t mix_id;
    uint32_t splitter_id;
    uint32_t chan_ids[6];
    uint64_t ds_addr;
    uint16_t behaviour;
    uint8_t bq_on[2], bq_reset[2];
    float bq[2][5];  // a0 a1 a2 b1 b2
    WaveBuf wb[WB_COUNT];
} Voice;

typedef struct {
    uint8_t used;
    float volume;
    uint32_t bufs;
    int32_t dest;
    uint32_t dest_splitter;
    float vol[MIXBUF_MAX * MIXBUF_MAX];
    float *buf;  // bufs * sample_count
} Mix;

typedef struct Effect Effect;

typedef struct {  // a splitter: its destinations' ids, in order
    uint32_t n;
    uint32_t *ids;
} Splitter;

typedef struct {  // a splitter destination: a mix, and the volume into each of its buffers
    int32_t mix;
    uint8_t used;
    float vol[MIXBUF_MAX], prev[MIXBUF_MAX];
} SplitDest;

typedef struct {
    uint32_t sample_rate, sample_count, mix_buffers, submixes, voices, sinks, effects, perf_frames;
    uint32_t splitters, dests, revision;
    Splitter *spl;
    SplitDest *dest;
    uint64_t elapsed_frames;
    uint32_t event_r, event_w;
    KEvent *event;
    uint32_t state;  // 0 started, 1 stopped
    pthread_mutex_t lock;
    Voice *voice;
    ChanRes *chres;
    ChanState *chst;
    Mix *mix;
    uint32_t nmix;
    uint8_t sink_used, sink_inputs, sink_input[6];
    Effect *fx;
    SDL_AudioStream *stream;
    FILE *wav;
    uint32_t wav_bytes;
    uint32_t clip_frames, clipped;  // (the output's samples past full scale: render_frame)
    float peak;
    void *aa51;  // optional Android AAudio 5.1 output state (runtime/services/audio_51.h)
    pthread_t thread;
    volatile bool quit;  // reboot (audio_reset)
} Renderer;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
// The output's last stage: unchanged up to 0.9 of full scale, then a knee that reaches 1 only in the limit. The game's
// limiter holds each of its 6 channels at 0.708, but the downmix to stereo adds up to 1.89 of that (TOTK: peaks of
// 1.1 a few times a minute, 2026-10-26), which the clamp cut hard.
static float soft_clip(float x) { return audio_51_soft_clip(x); }

// One sample of DSP ADPCM at absolute sample index s (frames of 8 bytes: header + 14 nibbles).
static int16_t adpcm_next(const uint8_t *data, uint64_t size, uint32_t s, const int16_t *coefs, ChanState *cs) {
    uint32_t frame = s / 14, n = s % 14;
    uint64_t hdr = (uint64_t)frame * 8;
    if (hdr + 1 + n / 2 >= size) return 0;
    uint8_t ps = data[hdr];
    int scale = ps & 15, ci = (ps >> 4) & 7;
    uint8_t b = data[hdr + 1 + n / 2];
    int nib = (n & 1) ? (int8_t)(b << 4) >> 4 : (int8_t)b >> 4;
    int pred = coefs ? coefs[ci * 2] * cs->h0 + coefs[ci * 2 + 1] * cs->h1 : 0;  // (coefficients outside guest memory)
    int v = ((nib * (2048 << scale)) + pred + 1024) >> 11;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    cs->h1 = cs->h0;
    cs->h0 = (int16_t)v;
    return (int16_t)v;
}

static void mark_end(ChanState *cs, WaveBuf *wb, uint32_t *idx) {
    cs->valid[*idx] = 0;
    *idx = (*idx + 1) % WB_COUNT;
    cs->loop_count = 0;
    cs->consumed++;
    if (wb->eos) cs->played = 0;
}

static bool in_guest(uint64_t addr, uint64_t size) { return addr >= GUEST_LO && addr < GUEST_HI && size <= GUEST_HI - addr; }

// Decode up to `need` samples of channel `ch` into out; returns how many were produced.
static int decode_voice(Voice *v, int ch, ChanState *cs, int16_t *out, int need) {
    int y = 0;
    uint32_t idx = cs->wb_index;
    const int16_t *coefs = in_guest(v->ds_addr, 32) ? (const int16_t *)(uintptr_t)v->ds_addr : NULL;
    while (y < need) {
        if (!cs->valid[idx]) break;  // starving
        WaveBuf *wb = &v->wb[idx];
        // A buffer outside guest memory: play nothing rather than read it (BOTW 1.8.2's SDK 20 sends some the
        // mixer misreads - a crash in adpcm_next; SavageWindRecomp, MIT)
        if ((wb->addr && !in_guest(wb->addr, wb->size)) || (wb->ctx && !in_guest(wb->ctx, 6))) {
            static int logged;
            if (logged++ < 8)
                LOG("[audren] wave buffer %llx+%llx (context %llx, fmt %u) is outside guest memory: skipped\n",
                    (unsigned long long)wb->addr, (unsigned long long)wb->size, (unsigned long long)wb->ctx, v->fmt);
            mark_end(cs, wb, &idx);
            continue;
        }
        if (cs->offset == 0 && v->fmt == 6 && wb->ctx) {
            const int16_t *c = (const int16_t *)(uintptr_t)wb->ctx;
            cs->pred_scale = c[0]; cs->h0 = c[1]; cs->h1 = c[2];
        }
        uint32_t start = wb->start, end = wb->end;
        if (cs->loop_count > 0 && wb->loop_start && wb->loop_end && wb->loop_start <= wb->loop_end) {
            start = wb->loop_start;
            end = wb->loop_end;
        }
        int total = (int)end - (int)start, n = 0;
        int avail = total - cs->offset;
        if (avail < 0) avail = 0;
        int want = need - y < avail ? need - y : avail;
        const uint8_t *data = (const uint8_t *)(uintptr_t)wb->addr;
        if (data && wb->size) {
            if (v->fmt == 2) {  // PCM16 interleaved
                const int16_t *pcm = (const int16_t *)data;
                uint64_t nsamp = wb->size / 2 / v->chans;
                for (; n < want; n++) {
                    uint64_t s = (uint64_t)start + cs->offset + n;
                    if (s >= nsamp) break;
                    out[y + n] = pcm[s * v->chans + ch];
                }
            } else if (v->fmt == 6 && coefs) {
                for (; n < want; n++) out[y + n] = adpcm_next(data, wb->size, start + cs->offset + n, coefs, cs);
            } else if (v->fmt == 3) {  // PCM float
                const float *pcm = (const float *)data;
                uint64_t nsamp = wb->size / 4 / v->chans;
                for (; n < want; n++) {
                    uint64_t s = (uint64_t)start + cs->offset + n;
                    if (s >= nsamp) break;
                    out[y + n] = (int16_t)clampf(pcm[s * v->chans + ch] * 32767.f, -32768.f, 32767.f);
                }
            }
        }
        y += n;
        cs->offset += n;
        cs->played += n;
        if (cs->offset >= total || n == 0) {
            cs->offset = 0;
            if (wb->loop) {
                cs->loop_count++;
                if (wb->loop_count >= 0 && (n == 0 || cs->loop_count > wb->loop_count)) mark_end(cs, wb, &idx);
                if (n == 0) break;
                if (v->behaviour & 1) cs->played = 0;  // PlayedSampleCountResetWhenLooping
            } else {
                mark_end(cs, wb, &idx);
            }
        }
    }
    cs->wb_index = idx;
    return y;
}

// UpdateParametersForCommandGeneration: returns whether the voice should be played this frame.
static int voice_prepare(Renderer *r, Voice *v) {
    int nch = v->chans > 6 ? 6 : v->chans;
    if (v->is_new) {
        for (int c = 0; c < nch; c++) memset(&r->chst[v->chan_ids[c] % r->voices], 0, sizeof(ChanState));
        v->prev_volume = v->volume;
        v->is_new = 0;
    }
    if (v->flush) {
        uint32_t wi = 0;
        for (uint32_t i = 0; i < v->flush; i++) {
            for (int c = 0; c < nch; c++) {
                ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
                if (i == 0) wi = cs->wb_index;
                cs->valid[(wi + i) % WB_COUNT] = 0;
                cs->wb_index = (cs->wb_index + 1) % WB_COUNT;
                cs->consumed++;
            }
            v->wb[(wi + i) % WB_COUNT].sent = 1;
        }
        v->flush = 0;
    }
    if (v->play_state == 0) {
        for (int i = 0; i < WB_COUNT; i++) {
            if (v->wb[i].sent) continue;
            for (int c = 0; c < nch; c++) r->chst[v->chan_ids[c] % r->voices].valid[i] = 1;
            v->wb[i].sent = 1;
        }
        ChanState *p = &r->chst[v->chan_ids[0] % r->voices];
        for (int i = 0; i < WB_COUNT; i++) if (p->valid[i]) return 1;
        return 0;
    }
    if (v->play_state == 2) {  // stopping: drop everything queued
        for (int i = 0; i < WB_COUNT; i++) {
            v->wb[i].sent = 1;
            for (int c = 0; c < nch; c++) {
                ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
                if (cs->valid[i]) { cs->wb_index = (cs->wb_index + 1) % WB_COUNT; cs->consumed++; }
                cs->valid[i] = 0;
            }
        }
        for (int c = 0; c < nch; c++) {
            ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
            cs->offset = 0; cs->played = 0; cs->fraction = 0; cs->loop_count = 0;
            memset(cs->hist, 0, sizeof cs->hist);
            cs->pred_scale = cs->h0 = cs->h1 = 0;
        }
        v->play_state = 1;
    }
    return 0;
}

static Mix *find_mix(Renderer *r, int32_t id) { return id >= 0 && (uint32_t)id < r->nmix && r->mix[id].used ? &r->mix[id] : NULL; }

// Splitter s's k-th destination (NULL past its last), and the mix it feeds (NULL if unused)
static SplitDest *split_dest(Renderer *r, uint32_t s, uint32_t k) {
    if (s >= r->splitters || k >= r->spl[s].n) return NULL;
    uint32_t id = r->spl[s].ids[k];
    return id < r->dests ? &r->dest[id] : NULL;
}
static Mix *split_mix(Renderer *r, const SplitDest *d) { return d->used ? find_mix(r, d->mix) : NULL; }

// A sub mix's splitter: only without a destination mix (the mix id is unused then)
static uint32_t mix_splitter(Renderer *r, const Mix *x) {
    return !find_mix(r, x->dest) && x->dest_splitter < r->splitters ? x->dest_splitter : 0xFFFFFFFF;
}

// How many sub mixes down from x the final mix is, along the longest way (sub mixes are mixed deepest first)
static int mix_depth(Renderer *r, const Mix *x, int lim) {
    if (x == &r->mix[0] || lim <= 0) return 0;
    int d = 0;
    Mix *t = find_mix(r, x->dest);
    if (t && t != x) d = mix_depth(r, t, lim - 1);
    uint32_t s = mix_splitter(r, x);
    for (uint32_t k = 0; s != 0xFFFFFFFF; k++) {
        SplitDest *sd = split_dest(r, s, k);
        if (!sd) break;
        if ((t = split_mix(r, sd)) && t != x) {
            int e = mix_depth(r, t, lim - 1);
            if (e > d) d = e;
        }
    }
    return d + 1;
}

// N samples into each of dst's buffers, the gain going from g0 * prev[b] to g1 * cur[b] over the frame
static void mix_into(Mix *dst, const float *smp, uint32_t N, float g0, const float *prev, float g1, const float *cur) {
    for (uint32_t b = 0; b < dst->bufs && b < MIXBUF_MAX; b++) {
        float a = g0 * prev[b], z = g1 * cur[b];
        if (a == 0 && z == 0) continue;
        float *o = dst->buf + b * N, dg = (z - a) / N;
        for (uint32_t i = 0; i < N; i++) o[i] += smp[i] * (a + dg * i);
    }
}

// The splitter section (between the effects and the mixes): a header 'SNDH' {splitters, destinations} of 0x20
// bytes, then the splitters that changed - 'SNDI' {id, sample rate, n} and n destination ids (TOTK's REV15: and 12
// more bytes) - and the destinations that changed - 'SNDD' {id, f32 volume per buffer of the destination mix [24],
// mix id, ...}, 0x70 bytes with is_used at 0x6C; later revisions put two biquad filters before is_used and pad it to
// 12 bytes (0x90; REV15's float biquads: 0xA8, is_used at 0x9C - TOTK's dumps). Sizes are taken from where the next
// one starts.
static void update_splitters(Renderer *r, const uint8_t *p, const uint8_t *end) {
    uint32_t ns, nd;
    memcpy(&ns, p + 4, 4);
    memcpy(&nd, p + 8, 4);
    p += 0x20;
    static int logged;
    for (uint32_t i = 0; i < ns && p + 0x10 <= end && *(const uint32_t *)p == 0x49444E53; i++) {
        uint32_t id, n;
        memcpy(&id, p + 4, 4);
        memcpy(&n, p + 12, 4);
        if (n > 0x10000 || p + 0x10 + 4ull * n > end) break;
        if (id < r->splitters) {
            Splitter *s = &r->spl[id];
            s->ids = realloc(s->ids, (n ? n : 1) * 4ull);
            memcpy(s->ids, p + 0x10, 4ull * n);
            s->n = n;
            if (n && logged < 64 && ++logged)
                LOG("[audren] splitter %u: %u destinations (first %u)\n", id, n, s->ids[0]);
        }
        p += 0x10 + 4ull * n;
        // REV15's entries end with 12 more bytes the game leaves as they were: once they held an old 'SNDD' header
        // and the name "Main", and the destinations were read from there, 12 bytes off - a volume of 1.8e28 from the
        // text (TOTK, the output went to 1e27 x full scale, 2026-10-26). A magic 12 bytes on wins over one right here.
        const uint32_t *w12 = p + 16 <= end ? (const uint32_t *)(p + 12) : NULL;
        if (w12 && (*w12 == 0x49444E53 || *w12 == 0x44444E53)) p += 12;
        else
            for (int k = 0; k < 16 && p + 4 <= end && *(const uint32_t *)p != 0x49444E53 && *(const uint32_t *)p != 0x44444E53; k++)
                p += 4;
    }
    static uint32_t stride;  // (kept: an update with one destination doesn't show it; only the known sizes)
    static const uint32_t sizes[] = {0x70, 0x90, 0xA8};
    for (int k = 0; nd > 1 && k < 3; k++)
        if (p + sizes[k] + 4 <= end && *(const uint32_t *)(p + sizes[k]) == 0x44444E53) { stride = sizes[k]; break; }
    if (nd == 1 && !stride)
        for (int k = 0; k < 3; k++) if ((uint32_t)(end - p) == sizes[k]) stride = sizes[k];
    if (!stride) return;
    uint32_t used_at = stride == 0x70 ? 0x6C : stride - 12;
    for (uint32_t i = 0; i < nd && p + stride <= end && *(const uint32_t *)p == 0x44444E53; i++, p += stride) {
        uint32_t id;
        memcpy(&id, p + 4, 4);
        if (id >= r->dests) continue;
        SplitDest *d = &r->dest[id];
        float vol[MIXBUF_MAX];
        memcpy(vol, p + 8, sizeof vol);
        bool odd = false;  // (a volume no mix would use: not a destination after all - kept as it was, the first 4 logged)
        for (int b = 0; b < MIXBUF_MAX; b++) odd |= !(fabsf(vol[b]) < 64);
        if (odd) {
            static int nodd;
            if (nodd++ < 4) {
                LOG("[audren] f%llu splitter destination %u (stride %#x, %u in this update) skipped:",
                    (unsigned long long)r->elapsed_frames, id, stride, nd);
                for (uint32_t k = 0; k < 0x10; k += 4) LOG(" %08x", *(const uint32_t *)(p + k));
                LOG("\n");
            }
            continue;
        }
        memcpy(d->vol, vol, sizeof d->vol);
        memcpy(&d->mix, p + 0x68, 4);
        if (p[used_at] && !d->used) memcpy(d->prev, d->vol, sizeof d->prev);
        d->used = p[used_at];
        if (d->used && logged < 64 && ++logged)
            LOG("[audren] splitter destination %u (%#x bytes): mix %d vol %.3f %.3f %.3f %.3f %.3f %.3f\n", id, stride,
                d->mix, d->vol[0], d->vol[1], d->vol[2], d->vol[3], d->vol[4], d->vol[5]);
    }
}

// ------------------------------------------------------------------ reverb (port of Ryujinx ReverbState/Command)
typedef struct { float *buf; uint32_t sr, cur, last, count, max; } DelayLine;

static void dl_set(DelayLine *d, float ms) {
    uint32_t n = (uint32_t)roundf(d->sr * ms);
    d->count = n < d->max ? n : d->max;
    d->cur = 0;
    d->last = d->count ? d->count - 1 : 0;
}
static void dl_init(DelayLine *d, uint32_t sr, float ms_max) {
    d->sr = sr;
    d->max = (uint32_t)roundf(sr * ms_max);
    free(d->buf);
    d->buf = calloc(d->max + 1, sizeof(float));
    dl_set(d, ms_max);
}
static float dl_read(DelayLine *d) { return d->buf[d->cur]; }
static float dl_update(DelayLine *d, float v) {
    float o = d->buf[d->cur];
    d->buf[d->cur++] = v;
    if (d->cur >= d->last) d->cur = 0;
    return o;
}
static float dl_tap_unsafe(DelayLine *d, uint32_t idx, int off) {
    int t = (int)d->cur - ((int)idx + off);
    if (t < 0) t += (int)d->count;
    if (t < 0 || (uint32_t)t > d->max) return 0;
    return d->buf[t];
}
static float dl_tap(DelayLine *d, uint32_t idx) {
    if (idx >= d->count) idx = d->count ? d->count - 1 : 0;
    return dl_tap_unsafe(d, idx, -1);
}

typedef struct { DelayLine dl; float rate; } DecayDelay;
static float dd_update(DecayDelay *d, float v) {
    float p = v - d->rate * dl_read(&d->dl);
    return dl_update(&d->dl, p) + p * d->rate;
}

typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    int32_t sample_rate, early_mode, early_gain, pre_delay, late_mode, late_gain, decay_time, hf_decay_ratio,
        coloration, reverb_gain, out_gain, dry_gain;
} ReverbParam;

typedef struct {
    int ready;
    uint8_t raw[0x44];  // last parameter bytes seen
    ReverbParam p;
    DelayLine fdn[4], pre, fc;
    DecayDelay decay[4];
    uint32_t early_time[10], pre_time;
    float early_gain[10], hf_direct[4], hf_prev[4], prev_fb[4];
} Reverb;

static const float rv_fdn_times[20] = {53.953247f, 79.192566f, 116.238770f, 130.615295f, 53.953247f, 79.192566f,
    116.238770f, 170.615295f, 5, 10, 5, 10, 47.03f, 71, 103, 170, 53.953247f, 79.192566f, 116.238770f, 170.615295f};
static const float rv_decay_times[20] = {7, 9, 13, 17, 7, 9, 13, 17, 1, 1, 1, 1, 7, 7, 13, 9, 7, 9, 13, 17};
static const float rv_early_times[50] = {0.0f, 3.5f, 2.8f, 3.9f, 2.7f, 13.4f, 7.9f, 8.4f, 9.9f, 12.0f,
    0.0f, 11.8f, 5.5f, 11.2f, 10.4f, 38.1f, 22.2f, 29.6f, 21.2f, 24.8f,
    0.0f, 41.5f, 20.5f, 41.3f, 0.0f, 29.5f, 33.8f, 45.2f, 46.8f, 0.0f,
    33.1f, 43.3f, 22.8f, 37.9f, 14.9f, 35.3f, 17.9f, 34.2f, 0.0f, 43.3f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const float rv_early_gain[50] = {0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.68f, 0.68f,
    0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.68f, 0.68f, 0.68f, 0.68f,
    0.50f, 0.70f, 0.70f, 0.68f, 0.50f, 0.68f, 0.68f, 0.70f, 0.68f, 0.00f,
    0.93f, 0.92f, 0.87f, 0.86f, 0.94f, 0.81f, 0.80f, 0.77f, 0.76f, 0.65f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const float rv_pre_times[5] = {12.5f, 40.0f, 50.0f, 50.0f, 0.0f};

static float q14(int32_t v) { return v / 16384.0f; }
static uint32_t rv_rate(const ReverbParam *p) {
    uint32_t sr = (uint32_t)q14(p->sample_rate);  // samples per millisecond
    return sr && sr <= 192 ? sr : 48;
}

static void reverb_update(Reverb *rv) {
    ReverbParam *p = &rv->p;
    uint32_t sr = rv_rate(p);
    float pre_ms = q14(p->pre_delay), early_gain = q14(p->early_gain), coloration = q14(p->coloration);
    float decay_time = q14(p->decay_time);
    int em = p->early_mode >= 0 && p->early_mode < 5 ? p->early_mode : 4;
    int lm = p->late_mode >= 0 && p->late_mode < 5 ? p->late_mode : 0;
    for (int i = 0; i < 10; i++) {
        uint32_t t = (uint32_t)roundf(sr * (rv_early_times[i] + pre_ms));
        rv->early_time[i] = (t < rv->pre.max ? t : rv->pre.max) + 1;
        rv->early_gain[i] = rv_early_gain[i] * early_gain;
    }
    if (p->ch == 2) { rv->early_gain[4] *= 0.5f; rv->early_gain[5] *= 0.5f; }
    uint32_t pt = (uint32_t)roundf(sr * (rv_pre_times[em] + pre_ms));
    rv->pre_time = pt < rv->pre.max ? pt : rv->pre.max;
    float hf_ratio = q14(p->hf_decay_ratio), hf_cos = cosf(1280.0f / sr);
    for (int i = 0; i < 4; i++) {
        dl_set(&rv->fdn[i], rv_fdn_times[lm * 4 + i]);
        dl_set(&rv->decay[i].dl, rv_decay_times[lm * 4 + i]);
        float a = -3.0f * (rv->decay[i].dl.count + rv->fdn[i].count);
        float b = decay_time > 0 ? a / (decay_time * sr) : -1000.0f;
        float c, d;
        if (hf_ratio < 0.995f && hf_ratio > 0) {
            float e = powf(10.0f, (((1.0f / hf_ratio) - 1.0f) * 2) / 100 * (b / 10));
            float f = 1.0f - e, g = 2.0f - (e * 2 * hf_cos);
            float h = sqrtf(fmaxf(0, g * g - f * f * 4));
            c = f != 0 ? (g - h) / (f * 2) : 0;
            d = 1.0f - c;
        } else {
            c = 0;
            d = 1;
        }
        rv->hf_direct[i] = powf(10.0f, b / 1000) * d * 0.7071f;
        rv->hf_prev[i] = c;
        rv->prev_fb[i] = 0;
        rv->decay[i].rate = 0.6f * (1.0f - coloration);
    }
}

static void reverb_init(Reverb *rv) {
    uint32_t sr = rv_rate(&rv->p);
    for (int i = 0; i < 4; i++) {
        dl_init(&rv->fdn[i], sr, rv_fdn_times[16 + i]);
        dl_init(&rv->decay[i].dl, sr, rv_decay_times[16 + i]);
    }
    dl_init(&rv->pre, sr, 150.0f);  // long pre-delay needs REV3+... 350 ms
    dl_init(&rv->fc, sr, 5.0f);
    reverb_update(rv);
    rv->ready = 1;
}

static void reverb_process(Reverb *rv, float *const *in, float *const *out, uint32_t n) {
    static const int8_t oe1[10] = {0}, te[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    static const int8_t o1[4] = {0}, tf1[4] = {0, 1, 2, 3};
    static const int8_t oe2[10] = {0, 0, 1, 1, 0, 1, 0, 0, 1, 1}, o2[4] = {0, 0, 1, 1}, tf2[4] = {2, 0, 3, 1};
    static const int8_t oe4[10] = {0, 0, 1, 1, 0, 1, 2, 2, 3, 3}, o4[4] = {0, 1, 2, 3}, tf4[4] = {0, 1, 2, 3};
    static const int8_t oe6[20] = {0, 5, 0, 5, 1, 5, 1, 5, 4, 5, 4, 5, 2, 5, 2, 5, 3, 5, 3, 5};
    static const int8_t te6[20] = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9};
    static const int8_t o6[6] = {0, 1, 2, 3, 4, 5}, tf6[6] = {0, 1, 2, 3, -1, 3};
    int ch = rv->p.ch;
    const int8_t *oe, *tel, *o, *tf;
    int ne, nf;
    switch (ch) {
    case 1: oe = oe1; tel = te; o = o1; tf = tf1; ne = 10; nf = 4; break;
    case 2: oe = oe2; tel = te; o = o2; tf = tf2; ne = 10; nf = 4; break;
    case 4: oe = oe4; tel = te; o = o4; tf = tf4; ne = 10; nf = 4; break;
    case 6: oe = oe6; tel = te6; o = o6; tf = tf6; ne = 20; nf = 6; break;
    default: return;
    }
    float reverb_gain = q14(rv->p.reverb_gain), late_gain = q14(rv->p.late_gain);
    float out_gain = q14(rv->p.out_gain), dry_gain = q14(rv->p.dry_gain);
    for (uint32_t s = 0; s < n; s++) {
        float ov[6] = {0}, fb[4], fo[4], cin[6];
        for (int i = 0; i < ne; i++) ov[oe[i]] += dl_tap_unsafe(&rv->pre, rv->early_time[tel[i]], 0) * rv->early_gain[tel[i]];
        if (ch == 6) ov[5] *= 0.2f;
        float pre = 0;
        for (int c = 0; c < ch; c++) { cin[c] = in[c][s] * 64; pre += cin[c] * reverb_gain; }
        dl_update(&rv->pre, pre);
        float late = dl_tap(&rv->pre, rv->pre_time) * late_gain;
        for (int i = 0; i < 4; i++) {
            fo[i] = dl_read(&rv->fdn[i]) * rv->hf_direct[i] + rv->prev_fb[i] * rv->hf_prev[i];
            rv->prev_fb[i] = fo[i];
        }
        fb[0] = fo[2] + fo[1];
        fb[1] = -fo[0] - fo[3];
        fb[2] = fo[0] - fo[3];
        fb[3] = fo[1] - fo[2];
        for (int i = 0; i < 4; i++) {
            fo[i] = dd_update(&rv->decay[i], fb[i] + late);
            dl_update(&rv->fdn[i], fo[i]);
        }
        for (int i = 0; i < nf; i++) if (tf[i] >= 0) ov[o[i]] += fo[tf[i]];
        if (ch == 6) ov[4] += dl_update(&rv->fc, (fo[2] - fo[3]) * 0.5f);
        for (int c = 0; c < ch; c++) out[c][s] = (ov[c] * out_gain + cin[c] * dry_gain) / 64;
    }
}

// ------------------------------------------------------------------ limiter (port of Ryujinx LimiterCommandVersion1)
// TOTK puts one on its final mix (6 channels at 0.708 of full scale, instant attack, 2 ms release), with sends above 1
// into its sub mixes (splitter volumes up to 1.8): without it the loud moments went past full scale and were clipped.
typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    int32_t sample_rate, look_ahead_max, attack_time, release_time, look_ahead;  // (times in microseconds)
    float attack_coef, release_coef, threshold, input_gain, output_gain;
    int32_t delay_min, delay_max;  // the look-ahead delay: wraps at min, max per channel
} LimiterParam;

typedef struct {
    int ready;
    LimiterParam p;
    float detector[6], gain[6];  // the moving averages of the level and of the gain
    float *delay;                // ch x delay_max
    int32_t pos[6];
} Limiter;

static void limiter_update(Limiter *lm, const uint8_t *d, bool is_new) {
    LimiterParam p;
    memcpy(&p, d, sizeof p);
    if ((p.ch != 1 && p.ch != 2 && p.ch != 4 && p.ch != 6) || p.ch > p.ch_max || p.delay_min <= 0 ||
        p.delay_max < p.delay_min || p.delay_max > 48000) {
        lm->ready = 0;
        return;
    }
    if (is_new || !lm->ready || p.ch != lm->p.ch || p.delay_max != lm->p.delay_max) {
        free(lm->delay);
        lm->delay = calloc((size_t)p.ch * p.delay_max, sizeof(float));
        for (int c = 0; c < 6; c++) lm->detector[c] = 0, lm->gain[c] = 1, lm->pos[c] = 0;
        lm->ready = lm->delay != NULL;
        static int logged;
        if (logged++ < 4)
            LOG("[audren] limiter: ch %u rate %d attack %d us release %d us look-ahead %d us (%d..%d samples) coefficients "
                "%.4f/%.4f threshold %.3f gains %.3f/%.3f\n", p.ch, p.sample_rate, p.attack_time, p.release_time,
                p.look_ahead, p.delay_min, p.delay_max, p.attack_coef, p.release_coef, p.threshold, p.input_gain,
                p.output_gain);
    }
    lm->p = p;
    for (int c = 0; c < p.ch; c++) if (lm->pos[c] >= p.delay_min) lm->pos[c] = 0;
}

static void limiter_process(Limiter *lm, float *const *in, float *const *out, uint32_t n) {
    const LimiterParam *p = &lm->p;
    for (int c = 0; c < p->ch; c++) {
        float *dl = lm->delay + (size_t)c * p->delay_max, det = lm->detector[c], g = lm->gain[c];
        int32_t pos = lm->pos[c];
        for (uint32_t s = 0; s < n; s++) {
            float x = in[c][s] / 32767.0f * p->input_gain, ax = fabsf(x);
            det += (ax > det ? p->attack_coef : p->release_coef) * (ax - det);
            float att = det > p->threshold ? p->threshold / det : 1.0f;
            g += (g > att ? p->attack_coef : p->release_coef) * (att - g);
            float y = dl[pos] * g * p->output_gain;
            dl[pos] = x;
            if (++pos >= p->delay_min) pos = 0;
            out[c][s] = y * 32767.0f;
        }
        lm->detector[c] = det, lm->gain[c] = g, lm->pos[c] = pos;
    }
}

#include "../platform.h"
#include "audio_reverb3d.inc"

struct Effect {
    uint8_t type, enabled;
    int32_t mix_id;
    uint32_t order;
    Reverb rv;
    Limiter lm;
    Reverb3d *r3;  // type 5 (made on its first use)
    Reverb3dParam r3p;
    uint8_t r3pending;
    AuxParam aux;  // type 2
};

// Effect slot update from EffectInParameterVersion1 (0xC0 bytes: type, is_new, enabled, mix, buffers, order, data).
static void effect_update(Effect *fx, const uint8_t *e) {
    if (fx->type != e[0]) memset(&fx->rv.p, 0, sizeof fx->rv.p), fx->rv.ready = 0, fx->lm.ready = 0;
    if (fx->r3 && (e[0] != 5 || e[1])) r3_free(fx->r3), fx->r3 = NULL, memset(&fx->r3p, 0, sizeof fx->r3p);
    fx->type = e[0];
    fx->enabled = e[2];
    memcpy(&fx->mix_id, e + 4, 4);
    memcpy(&fx->order, e + 0x18, 4);
    if (fx->type == 7) { limiter_update(&fx->lm, e + 0x20, e[1]); return; }
    if (fx->type == 2) { memcpy(&fx->aux, e + 0x20, sizeof fx->aux); return; }
    if (fx->type == 5) {
        Reverb3dParam p;
        memcpy(&p, e + 0x20, sizeof p);
        if (fx->r3 && p.sample_rate != fx->r3p.sample_rate) r3_free(fx->r3), fx->r3 = NULL;
        if (memcmp(&p, &fx->r3p, 72)) fx->r3pending = 1;  // (the status byte at 72 left out)
        if (getenv("LARECOMP_AUDIO_LOG") && fx->r3pending)
            LOG("[audren] reverb3d: ch %u rate %u room %.0f/%.0f hf ref %.0f decay %.2f s (hf %.2f) reflections %.0f "
                "reverb %.0f diffusion %.0f delays %.3f/%.3f density %.0f dry %.2f\n", p.channels, p.sample_rate,
                p.room_gain, p.room_hf, p.hf_reference, p.decay_time, p.hf_decay_ratio, p.reflections_gain,
                p.reverb_gain, p.diffusion, p.reflection_delay, p.reverb_delay, p.density, p.dry_gain);
        fx->r3p = p;
        return;
    }
    if (fx->type != 4) return;
    const uint8_t *d = e + 0x20;
    uint16_t ch_max, ch;
    memcpy(&ch_max, d + 12, 2);
    memcpy(&ch, d + 14, 2);
    if (ch_max != 1 && ch_max != 2 && ch_max != 4 && ch_max != 6) return;
    if (ch != 1 && ch != 2 && ch != 4 && ch != 6) return;
    if (e[1] || !fx->rv.ready) {
        memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
        memcpy(&fx->rv.p, d, sizeof fx->rv.p);
        if (getenv("LARECOMP_AUDIO_LOG"))
            LOG("[audren] reverb init: ch %u rate %d early %d/%d pre %d late %d/%d decay %d hf %d col %d gains %d/%d/%d\n",
                ch, fx->rv.p.sample_rate, fx->rv.p.early_mode, fx->rv.p.early_gain, fx->rv.p.pre_delay,
                fx->rv.p.late_mode, fx->rv.p.late_gain, fx->rv.p.decay_time, fx->rv.p.hf_decay_ratio,
                fx->rv.p.coloration, fx->rv.p.reverb_gain, fx->rv.p.out_gain, fx->rv.p.dry_gain);
        reverb_init(&fx->rv);
    } else if (memcmp(fx->rv.raw, d, 0x40)) {  // parameters changed (status byte at 0x40 ignored)
        memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
        memcpy(&fx->rv.p, d, sizeof fx->rv.p);
        reverb_update(&fx->rv);
    }
}

// The 3D reverb and the auxiliary buffer (audio_reverb3d.inc); LARECOMP_NO_REVERB3D=1 / LARECOMP_NO_AUX=1 pass their
// mixes through as before (the reverb also with the menu's reverb option off).
static void apply_effect_r3_aux(Renderer *r, Effect *fx, Mix *m, uint32_t N) {
    float *in[24], *out[24];
    if (fx->type == 2) {
        static int no_aux = -1;
        if (no_aux < 0) no_aux = getenv("LARECOMP_NO_AUX") && atoi(getenv("LARECOMP_NO_AUX"));
        uint32_t ch = fx->aux.channels;
        if (no_aux || !ch || ch > 24) return;
        for (uint32_t c = 0; c < ch; c++) {
            if (fx->aux.input[c] >= m->bufs || fx->aux.output[c] >= m->bufs) return;
            in[c] = m->buf + (fx->aux.input[c] % MIXBUF_MAX) * N;
            out[c] = m->buf + (fx->aux.output[c] % MIXBUF_MAX) * N;
        }
        aux_process(&fx->aux, fx->enabled, in, out, N);
        static int logged;
        if (fx->enabled && !logged++)
            LOG("[audren] auxiliary buffer: %u channels, ring of %u samples, send %llx return %llx\n", ch,
                fx->aux.capacity, (unsigned long long)fx->aux.send_info, (unsigned long long)fx->aux.return_info);
        return;
    }
    const Reverb3dParam *p = &fx->r3p;
    int ch = p->channels;
    if (ch != 1 && ch != 2 && ch != 4 && ch != 6) return;
    for (int c = 0; c < ch; c++) {
        // (REV11 on, 6 channels come as L, R, C, LFE, BL, BR; the network uses the legacy order)
        static const int map[6] = {0, 1, 4, 5, 2, 3};
        int idx = ch == 6 && (int)((r->revision >> 24) - '0') >= 11 ? map[c] : c;
        if (p->input[idx] >= m->bufs || p->output[idx] >= m->bufs) return;
        in[c] = m->buf + (p->input[idx] % MIXBUF_MAX) * N;
        out[c] = m->buf + (p->output[idx] % MIXBUF_MAX) * N;
    }
    static int no_r3 = -1;
    if (no_r3 < 0) no_r3 = getenv("LARECOMP_NO_REVERB3D") && atoi(getenv("LARECOMP_NO_REVERB3D"));
    if (fx->enabled && !no_r3 && g_settings.reverb) {
        if (!fx->r3) {
            fx->r3 = r3_create(p);
            fx->r3pending = 0;
            static int logged;
            if (!logged++) LOG("[audren] reverb3d: %s (%d channels, %u Hz)\n", fx->r3 ? "on" : "parameters refused", ch, p->sample_rate);
        } else if (fx->r3pending) {
            fx->r3pending = 0;
            if (!r3_update(fx->r3, p)) r3_free(fx->r3), fx->r3 = NULL;
        }
        if (fx->r3) {
            r3_process(fx->r3, in, out, (int)N);
            return;
        }
    }
    for (int c = 0; c < ch; c++) if (in[c] != out[c]) memmove(out[c], in[c], N * sizeof(float));
}

static void apply_effects(Renderer *r, int32_t mix_id, Mix *m) {
    uint32_t N = r->sample_count;
    for (uint32_t order = 0; order < r->effects; order++) {
        for (uint32_t i = 0; i < r->effects; i++) {
            Effect *fx = &r->fx[i];
            if (fx->mix_id != mix_id || fx->order != order) continue;
            if (fx->type == 2 || fx->type == 5) {
                apply_effect_r3_aux(r, fx, m, N);
                continue;
            }
            bool lim = fx->type == 7;
            if (lim ? !fx->lm.ready : fx->type != 4 || !fx->rv.ready) continue;
            int ch = lim ? fx->lm.p.ch : fx->rv.p.ch;
            const uint8_t *ins = lim ? fx->lm.p.input : fx->rv.p.input, *outs = lim ? fx->lm.p.output : fx->rv.p.output;
            float *in[6], *out[6];
            int ok = 1;
            for (int c = 0; c < ch; c++) {
                if (ins[c] >= m->bufs || outs[c] >= m->bufs) ok = 0;
                in[c] = m->buf + (ins[c] % MIXBUF_MAX) * N;
                out[c] = m->buf + (outs[c] % MIXBUF_MAX) * N;
            }
            if (!ok) continue;
            if (lim) {  // (LARECOMP_NO_LIMITER=1: passed through, as before)
                static int no_limiter = -1;
                if (no_limiter < 0) no_limiter = getenv("LARECOMP_NO_LIMITER") && atoi(getenv("LARECOMP_NO_LIMITER"));
                if (fx->enabled && !no_limiter) limiter_process(&fx->lm, in, out, N);
                else
                    for (int c = 0; c < ch; c++) if (in[c] != out[c]) memcpy(out[c], in[c], N * sizeof(float));
                continue;
            }
            static int no_reverb = -1;
            if (no_reverb < 0) no_reverb = getenv("LARECOMP_NO_REVERB") ? 1 : 0;
            static int toggle = -1;
            if (toggle < 0) toggle = getenv("LARECOMP_REVERB_TOGGLE") ? atoi(getenv("LARECOMP_REVERB_TOGGLE")) : 0;
            int off = no_reverb || !g_settings.reverb || (toggle && (r->elapsed_frames / toggle) % 2);
            if (fx->enabled && !off) reverb_process(&fx->rv, in, out, N);
            else
                for (int c = 0; c < ch; c++) if (in[c] != out[c]) memcpy(out[c], in[c], N * sizeof(float));
        }
    }
}

static int hf_log = -1;
static double hf[1024];

static void render_frame(Renderer *r, float *stereo, float *out6, const uint8_t *map6) {
    if (hf_log < 0) hf_log = getenv("LARECOMP_AUDIO_HF") ? 1 : 0;
    uint32_t N = r->sample_count;
    for (uint32_t m = 0; m < r->nmix; m++)
        if (r->mix[m].buf) memset(r->mix[m].buf, 0, sizeof(float) * MIXBUF_MAX * N);
    int16_t tmp[HIST + 4096];
    float smp[4096];
    for (uint32_t vi = 0; vi < r->voices; vi++) {
        Voice *v = &r->voice[vi];
        if (!v->in_use) continue;
        int play = voice_prepare(r, v);
        if (!play || v->wb_count == 0 || v->drop) continue;
        Mix *dst = find_mix(r, v->mix_id);
        float ratio = (float)v->rate / r->sample_rate * v->pitch;
        if (!(ratio > 0) || ratio > 8) ratio = 1;
        int nch = v->chans > 6 ? 6 : v->chans;
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c] % r->voices;
            ChanState *cs = &r->chst[rid];
            ChanRes *cr = &r->chres[rid];
            int need = (int)(cs->fraction + ratio * N);
            if (need > 4096) need = 4096;
            memcpy(tmp, cs->hist, sizeof cs->hist);
            int got = decode_voice(v, c, cs, tmp + HIST, need);
            if (got < need) memset(tmp + HIST + got, 0, (need - got) * 2);
            float pos = cs->fraction;
            for (uint32_t i = 0; i < N; i++, pos += ratio) {
                int k = (int)pos;
                float f = pos - k;
                if (k + 3 > need + HIST - 1) k = need + HIST - 4;
                float y0 = tmp[k], y1 = tmp[k + 1], y2 = tmp[k + 2], y3 = tmp[k + 3];
                if (ratio == 1.0f && f == 0) { smp[i] = y1; continue; }
                // 4-point Hermite between y1 and y2
                float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3;
                float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                smp[i] = ((c3 * f + c2) * f + c1) * f + y1;
            }
            for (int fi = 0; fi < 2; fi++) {
                if (!v->bq_on[fi]) continue;
                float *st = cs->bq[fi], *k = v->bq[fi];
                if (v->bq_reset[fi]) st[0] = st[1] = 0;
                for (uint32_t i = 0; i < N; i++) {
                    float in = smp[i], o = in * k[0] + st[0];
                    st[0] = in * k[1] + o * k[3] + st[1];
                    st[1] = in * k[2] + o * k[4];
                    smp[i] = o;
                }
                if (!(fabsf(st[0]) < 1e7f && fabsf(st[1]) < 1e7f)) {  // (a filter that ran away: reset, silence)
                    static int nlog;
                    if (nlog++ < 16)
                        LOG("[audren] v%u biquad%d ran away (fmt %u, %u Hz): %.5f %.5f %.5f / %.5f %.5f\n", vi, fi, v->fmt,
                            v->rate, k[0], k[1], k[2], k[3], k[4]);
                    st[0] = st[1] = 0;
                    memset(smp, 0, N * sizeof(float));
                }
            }
            cs->fraction = cs->fraction + ratio * N - need;
            if (cs->fraction < 0 || cs->fraction >= 1) cs->fraction = 0;
            memcpy(cs->hist, tmp + need, sizeof cs->hist);
            if (hf_log) {
                // Goertzel power around 19.6 kHz (scaled by volume)
                double w = 2 * M_PI * 19582.0 / r->sample_rate, cw = 2 * cos(w), q1 = 0, q2 = 0;
                for (uint32_t i = 0; i < N; i++) { double q0 = cw * q1 - q2 + smp[i]; q2 = q1; q1 = q0; }
                double e = (q1 * q1 + q2 * q2 - q1 * q2 * cw) * v->volume * v->volume / N;
                hf[vi] += e;
            }
            static int solo = -2;
            if (solo == -2) solo = getenv("LARECOMP_AUDIO_SOLO") ? atoi(getenv("LARECOMP_AUDIO_SOLO")) : -1;
            if (solo >= 0 && (int)vi != solo) continue;
            if (!dst && v->splitter_id < r->splitters) {  // through a splitter: destinations c, c + channels, ...
                for (uint32_t k = (uint32_t)c;; k += (uint32_t)nch) {
                    SplitDest *sd = split_dest(r, v->splitter_id, k);
                    if (!sd) break;
                    Mix *m = split_mix(r, sd);
                    if (m) mix_into(m, smp, N, v->prev_volume, sd->prev, v->volume, sd->vol);
                }
                continue;
            }
            if (dst) mix_into(dst, smp, N, v->prev_volume, cr->prev, v->volume, cr->mix);
        }
        for (int c = 0; c < nch; c++) {
            ChanRes *cr = &r->chres[v->chan_ids[c] % r->voices];
            memcpy(cr->prev, cr->mix, sizeof cr->prev);
        }
        v->bq_reset[0] = v->bq_reset[1] = 0;
        v->prev_volume = v->volume;
    }
    for (uint32_t k = 0; k < r->dests; k++) memcpy(r->dest[k].prev, r->dest[k].vol, sizeof r->dest[k].prev);
    if (hf_log && r->elapsed_frames % 200 == 0) {
        LOG("[audren] hf f%llu:", (unsigned long long)r->elapsed_frames);
        for (uint32_t k = 0; k < r->voices; k++)
            if (hf[k] > 1e6)
                LOG(" v%u=%.0f(%llx bq %d%d %.3f/%.3f fmt %u rate %u pitch %.3f)", k, hf[k] / 1e6,
                    (unsigned long long)r->voice[k].wb[0].addr, r->voice[k].bq_on[0], r->voice[k].bq_on[1],
                    r->voice[k].bq[1][0], r->voice[k].bq[1][3], r->voice[k].fmt, r->voice[k].rate, r->voice[k].pitch);
        LOG("\n");
        memset(hf, 0, sizeof hf);
    }
    // sub mixes, deepest first
    int depth[64] = {0};
    int maxd = 0;
    for (uint32_t m = 1; m < r->nmix && m < 64; m++) {
        if (!r->mix[m].used) continue;
        int d = mix_depth(r, &r->mix[m], 16);
        depth[m] = d;
        if (d > maxd) maxd = d;
    }
    for (int d = maxd; d >= 1; d--) {
        for (uint32_t m = 1; m < r->nmix && m < 64; m++) {
            Mix *s = &r->mix[m];
            if (!s->used || depth[m] != d) continue;
            apply_effects(r, (int32_t)m, s);
            uint32_t sp = mix_splitter(r, s);
            for (uint32_t k = 0; sp != 0xFFFFFFFF; k++) {  // through a splitter: destination k takes buffer k % bufs
                SplitDest *sd = split_dest(r, sp, k);
                if (!sd || !s->bufs) break;
                Mix *t = split_mix(r, sd);
                if (!t || t == s) continue;
                const float *src = s->buf + (k % s->bufs) * N;
                for (uint32_t j = 0; j < t->bufs; j++) {
                    float g = s->volume * sd->vol[j], *o = t->buf + j * N;
                    if (g != 0)
                        for (uint32_t i = 0; i < N; i++) o[i] += src[i] * g;
                }
            }
            Mix *t = find_mix(r, s->dest);
            if (!t || t == s) continue;
            for (uint32_t i = 0; i < s->bufs; i++)
                for (uint32_t j = 0; j < t->bufs; j++) {
                    float g = s->volume * s->vol[i * MIXBUF_MAX + j];
                    if (g == 0) continue;
                    float *src = s->buf + i * N, *o = t->buf + j * N;
                    for (uint32_t k = 0; k < N; k++) o[k] += src[k] * g;
                }
        }
    }
    // final mix -> device sink (FL FR FC LFE BL BR) -> discrete 5.1 (out6) and/or downmixed stereo
    Mix *f = find_mix(r, 0);
    if (f) apply_effects(r, 0, f);
    uint8_t default_map[6];
    if (out6 && !map6) { audio_51_default_map(default_map); map6 = default_map; }
    for (uint32_t i = 0; i < N; i++) {
        float ch[6] = {0};
        if (f && r->sink_used)
            for (int c = 0; c < r->sink_inputs && c < 6; c++)
                if (r->sink_input[c] < f->bufs) ch[c] = f->buf[r->sink_input[c] * N + i] * f->volume;
        if (out6) audio_51_mix_sample(ch, map6, out6 + (size_t)i * AUDIO_51_CHANNELS);
        if (stereo) {
            float L = ch[0], R = ch[1];
            if (r->sink_inputs >= 6) {
                L += 0.707f * ch[2] + 0.251f * ch[3] + 0.707f * ch[4];
                R += 0.707f * ch[2] + 0.251f * ch[3] + 0.707f * ch[5];
            }
            stereo[i * 2] = soft_clip(L / 32768.f);
            stereo[i * 2 + 1] = soft_clip(R / 32768.f);
            float a = fabsf(L) > fabsf(R) ? fabsf(L) : fabsf(R);
            if (a > 32768.f) r->clipped++;
            if (a > r->peak) r->peak = a;
        } else {
            float a = 0.0f;
            for (int c = 0; c < 6; c++) { float ac = fabsf(ch[c]); if (ac > a) a = ac; }
            if (a > 32768.f) r->clipped++;
            if (a > r->peak) r->peak = a;
        }
    }
    // (the samples past full scale, clipped above: a line for each second that had some, the first 30)
    if (++r->clip_frames * N >= r->sample_rate) {
        static int lines;
        if (r->clipped && lines++ < 30)
            LOG("[audren] %u samples clipped in the last second (peak %.2f x full scale)\n", r->clipped, r->peak / 32768.f);
        r->clip_frames = r->clipped = 0;
        r->peak = 0;
    }
}

// Waiting for the device's stream to drain below its target. A device that stopped taking samples (an AAudio stream
// that errored, a route that went away) held those waits forever: the game's audio events stopped, and the game with
// them, until the app went to the background and back (SDL restarts the device there; TOTK, 2026-10-25). After 250 ms
// with nothing taken the queue is dropped and the samples go by the clock (period_ns each wait), until the device takes
// some again. added: the bytes put into the stream since the last wait.
typedef struct { bool stalled; int last; uint64_t next; unsigned n; } Drain;

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void drain_wait(Drain *d, SDL_AudioStream *st, int target, uint64_t period_ns, int added, const volatile bool *quit,
                       const char *who) {
    int q = SDL_GetAudioStreamQueued(st);
    if (d->stalled) {
        if (q < d->last + added) {
            d->stalled = false;
            LOG("[%s] the audio device takes samples again\n", who);
        } else {
            if (q >= target) SDL_ClearAudioStream(st);
            uint64_t now = mono_ns();
            if (!d->next || d->next + 100000000ull < now) d->next = now;
            if (d->next > now) { struct timespec ts = {0, (long)(d->next - now)}; nanosleep(&ts, NULL); }
            d->next += period_ns;
            d->last = SDL_GetAudioStreamQueued(st);
            return;
        }
    }
    int q0 = q, ms = 0;
    while (q >= target && !*quit) {
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
        q = SDL_GetAudioStreamQueued(st);
        if (q < q0) { q0 = q; ms = 0; continue; }
        if (++ms < 250) continue;
        d->stalled = true;
        d->next = 0;
        if (++d->n <= 10 || d->n % 100 == 0)
            LOG("[%s] the audio device took nothing for 250 ms (%u): its queue dropped, the samples go by the clock\n", who, d->n);
        SDL_ClearAudioStream(st);
        d->last = 0;
        return;
    }
}

// Output gain: menu volume times LARECOMP_AUDIO_GAIN (applied live).
static bool audio_disabled(void) {
    const char *e = getenv("LARECOMP_NO_AUDIO");
    return e && strcmp(e, "0") != 0;
}

static float audio_effective_gain(void) {
    static double env = -1;
    if (env < 0) env = getenv("LARECOMP_AUDIO_GAIN") ? atof(getenv("LARECOMP_AUDIO_GAIN")) : 1.0;
    float g = (float)(env * g_settings.volume);
    return g < 0.0f ? 0.0f : g;
}

static void apply_gain(SDL_AudioStream *st) {
    float g = audio_effective_gain();
    if (st && SDL_GetAudioStreamGain(st) != g) SDL_SetAudioStreamGain(st, g);
}

#ifdef __ANDROID__
static AudioRecoverySignals g_audio_sig;
static pthread_mutex_t g_audio_sdl_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_audio_rec_off = -1;

static bool audio_recovery_off(void) {
    int v = atomic_load_explicit(&g_audio_rec_off, memory_order_relaxed);
    if (v < 0) {
        v = audio_recovery_env_disabled(getenv("LARECOMP_NO_AUDIO"), getenv("LARECOMP_AUDIO_RECOVERY")) ? 1 : 0;
        atomic_store_explicit(&g_audio_rec_off, v, memory_order_relaxed);
    }
    return v != 0;
}

void audio_on_background(bool on) {
    audio_recovery_signal_background(&g_audio_sig, on);
}

void audio_on_resume(void) {
    audio_recovery_signal_background(&g_audio_sig, false);
}

void audio_on_device_removed(void) {
    audio_recovery_signal_device_removed(&g_audio_sig);
}

static int audio_stream_target_bytes(SDL_AudioStream *st, int chans, uint32_t rate, uint32_t sample_count,
                                     bool is_audren, int frame_bytes) {
    if (!st) return is_audren ? 4 * frame_bytes : 0;
    SDL_AudioSpec dev;
    int dev_frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(st), &dev, &dev_frames) || dev_frames <= 0) {
        if (!is_audren) dev_frames = 1024;
        else return 4 * frame_bytes;
    }
    if (is_audren) {
        int t = (2 * dev_frames * (int)rate / (dev.freq ? dev.freq : 48000) + (int)sample_count) * 2 * (int)sizeof(float);
        return t > 4 * frame_bytes ? t : 4 * frame_bytes;
    }
    return 2 * dev_frames * 2 * chans;
}

static bool audio_reopen_stream(SDL_AudioStream **pst, SDL_AudioFormat fmt, int chans, uint32_t rate,
                                uint32_t sample_count, bool is_audren, int *target_out, int frame_bytes,
                                const char *who, const char *reason) {
    if (audio_recovery_off()) return false;
    pthread_mutex_lock(&g_audio_sdl_lock);
    if (*pst) {
        SDL_DestroyAudioStream(*pst);
        *pst = NULL;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        pthread_mutex_unlock(&g_audio_sdl_lock);
        LOG("[%s] audio reopen failed on SDL init (%s): %s\n", who, reason, SDL_GetError());
        return false;
    }
    uint32_t r = rate ? rate : 48000;
    SDL_AudioSpec spec = {fmt, chans, (int)r};
    SDL_AudioStream *st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!st) {
        pthread_mutex_unlock(&g_audio_sdl_lock);
        LOG("[%s] audio reopen failed (%s): %s\n", who, reason, SDL_GetError());
        return false;
    }
    apply_gain(st);
    SDL_ResumeAudioStreamDevice(st);
    *pst = st;
    int tb = audio_stream_target_bytes(st, chans, r, sample_count, is_audren, frame_bytes);
    pthread_mutex_unlock(&g_audio_sdl_lock);
    if (target_out) *target_out = tb;
    LOG("[%s] reopened audio stream (%s)\n", who, reason);
    return true;
}

static void audio_recovery_step(AudioRecovery *ar, Drain *d, SDL_AudioStream **pst, SDL_AudioFormat fmt, int chans,
                                uint32_t rate, uint32_t sample_count, bool is_audren, int *target_out,
                                int frame_bytes, const char *who) {
    if (!ar->want_stream || audio_recovery_off()) return;
    AudioRecoveryInput in;
    in.has_stream = *pst != NULL;
    in.stalled = d->stalled;
    in.disabled = false;
    audio_recovery_load_signals(&g_audio_sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = mono_ns();
    AudioRecoveryDecision dec = audio_recovery_eval(ar, &in);
    if (dec.kick_on_resume && *pst) {
        pthread_mutex_lock(&g_audio_sdl_lock);
        SDL_ResumeAudioStreamDevice(*pst);
        pthread_mutex_unlock(&g_audio_sdl_lock);
    }
    if (dec.action == AUDIO_RECOVERY_RESUME_KICK && *pst) {
        pthread_mutex_lock(&g_audio_sdl_lock);
        SDL_ResumeAudioStreamDevice(*pst);
        pthread_mutex_unlock(&g_audio_sdl_lock);
    } else if (dec.action == AUDIO_RECOVERY_REOPEN) {
        ar->reopen_pending = !audio_reopen_stream(pst, fmt, chans, rate, sample_count, is_audren, target_out,
                                                  frame_bytes, who, dec.reason);
    }
    if (dec.reset_drain) {
        d->stalled = false;
        d->next = 0;
        d->last = 0;
    }
}
#endif

static void renderer_open_sdl_stereo(Renderer *r) {
    if (audio_disabled()) return;
#ifdef __ANDROID__
    pthread_mutex_lock(&g_audio_sdl_lock);
#endif
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
#ifdef __ANDROID__
        pthread_mutex_unlock(&g_audio_sdl_lock);
#endif
        LOG("[audren] SDL audio init failed: %s\n", SDL_GetError());
        return;
    }
    SDL_AudioSpec spec = {SDL_AUDIO_F32, 2, (int)r->sample_rate};
    r->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!r->stream) {
#ifdef __ANDROID__
        pthread_mutex_unlock(&g_audio_sdl_lock);
#endif
        LOG("[audren] SDL audio open failed: %s\n", SDL_GetError());
        return;
    }
    apply_gain(r->stream);
    SDL_ResumeAudioStreamDevice(r->stream);
#ifdef __ANDROID__
    pthread_mutex_unlock(&g_audio_sdl_lock);
#endif
}

#ifdef __ANDROID__
typedef struct {
    void *lib;
    bool ready;
    aaudio_result_t (*createStreamBuilder)(AAudioStreamBuilder **);
    void (*setDirection)(AAudioStreamBuilder *, aaudio_direction_t);
    void (*setSharingMode)(AAudioStreamBuilder *, aaudio_sharing_mode_t);
    void (*setPerformanceMode)(AAudioStreamBuilder *, aaudio_performance_mode_t);
    void (*setFormat)(AAudioStreamBuilder *, aaudio_format_t);
    void (*setChannelCount)(AAudioStreamBuilder *, int32_t);
    void (*setChannelMask)(AAudioStreamBuilder *, aaudio_channel_mask_t);
    void (*setSampleRate)(AAudioStreamBuilder *, int32_t);
    void (*setUsage)(AAudioStreamBuilder *, aaudio_usage_t);
    void (*setDataCallback)(AAudioStreamBuilder *, AAudioStream_dataCallback, void *);
    void (*setErrorCallback)(AAudioStreamBuilder *, AAudioStream_errorCallback, void *);
    aaudio_result_t (*openStream)(AAudioStreamBuilder *, AAudioStream **);
    aaudio_result_t (*deleteBuilder)(AAudioStreamBuilder *);
    aaudio_result_t (*requestStart)(AAudioStream *);
    aaudio_result_t (*requestStop)(AAudioStream *);
    aaudio_result_t (*close)(AAudioStream *);
    int32_t (*getFramesPerBurst)(AAudioStream *);
    aaudio_result_t (*setBufferSizeInFrames)(AAudioStream *, int32_t);
    int32_t (*getChannelCount)(AAudioStream *);
    aaudio_channel_mask_t (*getChannelMask)(AAudioStream *);
    aaudio_performance_mode_t (*getPerformanceMode)(AAudioStream *);
    int32_t (*getXRunCount)(AAudioStream *);
} AA51Api;

static AA51Api g_aa51_api;
static pthread_once_t g_aa51_once = PTHREAD_ONCE_INIT;
static _Atomic bool g_aa51_fallback_2ch;

static void aa51_load_once(void) {
    void *lib = dlopen("libaaudio.so", RTLD_NOW);
    if (!lib) {
        LOG("[audren-51] dlopen(libaaudio.so) failed: %s\n", dlerror());
        return;
    }
    g_aa51_api.lib = lib;
    g_aa51_api.createStreamBuilder = dlsym(lib, "AAudio_createStreamBuilder");
    g_aa51_api.setDirection = dlsym(lib, "AAudioStreamBuilder_setDirection");
    g_aa51_api.setSharingMode = dlsym(lib, "AAudioStreamBuilder_setSharingMode");
    g_aa51_api.setPerformanceMode = dlsym(lib, "AAudioStreamBuilder_setPerformanceMode");
    g_aa51_api.setFormat = dlsym(lib, "AAudioStreamBuilder_setFormat");
    g_aa51_api.setChannelCount = dlsym(lib, "AAudioStreamBuilder_setChannelCount");
    g_aa51_api.setChannelMask = dlsym(lib, "AAudioStreamBuilder_setChannelMask");
    g_aa51_api.setSampleRate = dlsym(lib, "AAudioStreamBuilder_setSampleRate");
    g_aa51_api.setUsage = dlsym(lib, "AAudioStreamBuilder_setUsage");
    g_aa51_api.setDataCallback = dlsym(lib, "AAudioStreamBuilder_setDataCallback");
    g_aa51_api.setErrorCallback = dlsym(lib, "AAudioStreamBuilder_setErrorCallback");
    g_aa51_api.openStream = dlsym(lib, "AAudioStreamBuilder_openStream");
    g_aa51_api.deleteBuilder = dlsym(lib, "AAudioStreamBuilder_delete");
    g_aa51_api.requestStart = dlsym(lib, "AAudioStream_requestStart");
    g_aa51_api.requestStop = dlsym(lib, "AAudioStream_requestStop");
    g_aa51_api.close = dlsym(lib, "AAudioStream_close");
    g_aa51_api.getFramesPerBurst = dlsym(lib, "AAudioStream_getFramesPerBurst");
    g_aa51_api.setBufferSizeInFrames = dlsym(lib, "AAudioStream_setBufferSizeInFrames");
    g_aa51_api.getChannelCount = dlsym(lib, "AAudioStream_getChannelCount");
    g_aa51_api.getChannelMask = dlsym(lib, "AAudioStream_getChannelMask");
    g_aa51_api.getPerformanceMode = dlsym(lib, "AAudioStream_getPerformanceMode");
    g_aa51_api.getXRunCount = dlsym(lib, "AAudioStream_getXRunCount");
    g_aa51_api.ready = g_aa51_api.createStreamBuilder && g_aa51_api.setDirection && g_aa51_api.setSharingMode &&
                       g_aa51_api.setPerformanceMode && g_aa51_api.setFormat && g_aa51_api.setChannelCount &&
                       g_aa51_api.setSampleRate && g_aa51_api.setDataCallback && g_aa51_api.setErrorCallback &&
                       g_aa51_api.openStream && g_aa51_api.deleteBuilder && g_aa51_api.requestStart &&
                       g_aa51_api.requestStop && g_aa51_api.close && g_aa51_api.getFramesPerBurst &&
                       g_aa51_api.setBufferSizeInFrames && g_aa51_api.getChannelCount;
}

typedef struct {
    Audio51Ring ring;
    Audio51Diag diag;
    uint8_t map[AUDIO_51_CHANNELS];
    AAudioStream *stream;
    _Atomic float gain;
    _Atomic int err_flag;
    _Atomic int err_code;
    uint32_t burst;
    uint32_t target_frames;
    uint32_t seen_resume_gen;
    uint32_t seen_removed_gen;
    int32_t last_xrun;
    bool active;
    bool paused_bg;
    bool fallback_locked;
    bool stalled;
    uint64_t stall_since_ns;
    uint64_t next_clock_ns;
    uint64_t last_diag_ns;
} AA51State;

static aaudio_data_callback_result_t aa51_data_cb(AAudioStream *s, void *ud, void *audio_data, int32_t num_frames) {
    (void)s;
    AA51State *aa = (AA51State *)ud;
    float gain = atomic_load_explicit(&aa->gain, memory_order_relaxed);
    audio_51_ring_read_scaled(&aa->ring, (float *)audio_data, num_frames > 0 ? (uint32_t)num_frames : 0u, gain);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void aa51_error_cb(AAudioStream *s, void *ud, aaudio_result_t err) {
    (void)s;
    AA51State *aa = (AA51State *)ud;
    atomic_store_explicit(&aa->err_code, (int)err, memory_order_relaxed);
    atomic_store_explicit(&aa->err_flag, 1, memory_order_release);
}

static void aa51_close_stream(AA51State *aa) {
    if (!aa || !aa->stream) { if (aa) aa->active = false; return; }
    g_aa51_api.requestStop(aa->stream);
    g_aa51_api.close(aa->stream);
    aa->stream = NULL;
    aa->active = false;
    aa->paused_bg = false;
    aa->stalled = false;
    aa->stall_since_ns = 0;
}

static aaudio_performance_mode_t aa51_want_perf_mode(void) {
    const char *e = getenv("LARECOMP_AUDIO_51_PERF");
    if (e && !strcmp(e, "none")) return AAUDIO_PERFORMANCE_MODE_NONE;
    if (e && !strcmp(e, "power")) return AAUDIO_PERFORMANCE_MODE_POWER_SAVING;
    return AAUDIO_PERFORMANCE_MODE_LOW_LATENCY;
}

static bool aa51_open_stream(Renderer *r, AA51State *aa) {
    pthread_once(&g_aa51_once, aa51_load_once);
    if (!g_aa51_api.ready || audio_disabled()) return false;
    aa51_close_stream(aa);
    audio_51_ring_init(&aa->ring);
    atomic_store_explicit(&aa->err_flag, 0, memory_order_relaxed);
    atomic_store_explicit(&aa->err_code, 0, memory_order_relaxed);
    atomic_store_explicit(&aa->gain, audio_effective_gain(), memory_order_relaxed);

    AAudioStreamBuilder *b = NULL;
    if (g_aa51_api.createStreamBuilder(&b) != AAUDIO_OK || !b) return false;
    g_aa51_api.setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    g_aa51_api.setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    g_aa51_api.setPerformanceMode(b, aa51_want_perf_mode());
    g_aa51_api.setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    g_aa51_api.setSampleRate(b, (int32_t)(r->sample_rate ? r->sample_rate : 48000));
    if (g_aa51_api.setUsage) g_aa51_api.setUsage(b, AAUDIO_USAGE_GAME);
    if (g_aa51_api.setChannelMask) g_aa51_api.setChannelMask(b, AAUDIO_CHANNEL_5POINT1);
    else g_aa51_api.setChannelCount(b, AUDIO_51_CHANNELS);
    g_aa51_api.setDataCallback(b, aa51_data_cb, aa);
    g_aa51_api.setErrorCallback(b, aa51_error_cb, aa);

    AAudioStream *s = NULL;
    aaudio_result_t rc = g_aa51_api.openStream(b, &s);
    g_aa51_api.deleteBuilder(b);
    if (rc != AAUDIO_OK || !s) {
        LOG("[audren-51] AAudio 5.1 open failed (%d); using 2ch SDL3 fallback\n", (int)rc);
        return false;
    }
    int32_t ch = g_aa51_api.getChannelCount(s);
    if (ch != AUDIO_51_CHANNELS) {
        LOG("[audren-51] AAudio returned %d channels (need 6); closing and falling back to 2ch\n", ch);
        g_aa51_api.close(s);
        return false;
    }
    int32_t burst = g_aa51_api.getFramesPerBurst(s);
    if (burst <= 0) burst = 192;
    int32_t want_buf = burst * 4;
    if (want_buf < 1920) want_buf = 1920;
    g_aa51_api.setBufferSizeInFrames(s, want_buf);
    rc = g_aa51_api.requestStart(s);
    if (rc != AAUDIO_OK) {
        LOG("[audren-51] AAudio requestStart failed (%d); falling back to 2ch\n", (int)rc);
        g_aa51_api.close(s);
        return false;
    }
    uint32_t N = r->sample_count > 4096 ? 4096 : (r->sample_count ? r->sample_count : 240);
    uint32_t t = (uint32_t)burst * 2u;
    if (t < N * 4u) t = N * 4u;
    if (t > AUDIO_51_RING_FRAMES - N) t = AUDIO_51_RING_FRAMES - N;
    aa->stream = s;
    aa->burst = (uint32_t)burst;
    aa->target_frames = t;
    aa->last_xrun = g_aa51_api.getXRunCount ? g_aa51_api.getXRunCount(s) : 0;
    aa->active = true;
    aa->paused_bg = false;
    aa->stalled = false;
    aa->stall_since_ns = 0;
    aa->last_diag_ns = mono_ns();
    audio_51_diag_reset(&aa->diag);
    atomic_store_explicit(&g_aa51_fallback_2ch, false, memory_order_release);
    aaudio_channel_mask_t got_mask = g_aa51_api.getChannelMask ? g_aa51_api.getChannelMask(s) : AAUDIO_CHANNEL_5POINT1;
    aaudio_performance_mode_t got_perf = g_aa51_api.getPerformanceMode ? g_aa51_api.getPerformanceMode(s) : AAUDIO_PERFORMANCE_MODE_NONE;
    LOG("[audren-51] AAudio 5.1 opened: rate=%u ch=%d mask=%#x perf=%d burst=%u target=%u map=%u,%u,%u,%u,%u,%u\n",
        r->sample_rate, ch, (unsigned)got_mask, (int)got_perf, aa->burst, aa->target_frames,
        aa->map[0], aa->map[1], aa->map[2], aa->map[3], aa->map[4], aa->map[5]);
    return true;
}

static bool aa51_wait_space(AA51State *aa, uint32_t need_frames, uint32_t target_frames, uint64_t period_ns,
                            const volatile bool *quit, bool in_bg) {
    uint32_t avail = audio_51_ring_avail(&aa->ring);
    if (aa->stalled) {
        if (!in_bg && avail + need_frames <= target_frames) {
            aa->stalled = false;
            aa->stall_since_ns = 0;
            LOG("[audren-51] AAudio 5.1 consumer resumed\n");
        } else {
            /* Never mutate ring rpos/data while the AAudio callback stream is still live (SPSC contract). */
            uint64_t now = mono_ns();
            if (!aa->next_clock_ns || aa->next_clock_ns + 100000000ull < now) aa->next_clock_ns = now;
            if (aa->next_clock_ns > now) {
                struct timespec ts = {0, (long)(aa->next_clock_ns - now)};
                nanosleep(&ts, NULL);
            }
            aa->next_clock_ns += period_ns;
            return true;
        }
    }
    uint32_t ms = 0;
    while (!*quit && (audio_51_ring_avail(&aa->ring) + need_frames > target_frames ||
                      audio_51_ring_space(&aa->ring) < need_frames)) {
        bool in_bg_now = false;
        audio_recovery_load_signals(&g_audio_sig, &in_bg_now, NULL, NULL);
        if (atomic_load_explicit(&aa->err_flag, memory_order_acquire) || in_bg_now)
            return false;
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
        if (++ms >= 250) {
            aa->stalled = true;
            aa->stall_since_ns = mono_ns();
            aa->next_clock_ns = 0;
            LOG("[audren-51] AAudio queue stalled 250 ms: pacing by clock\n");
            return true;
        }
    }
    return false;
}
#endif

static uint32_t audio_51_reported_channels(void) {
#ifdef __ANDROID__
    pthread_once(&g_aa51_once, aa51_load_once);
    if (settings_eff_audio_51() && g_aa51_api.ready &&
        !atomic_load_explicit(&g_aa51_fallback_2ch, memory_order_acquire))
        return AUDIO_51_CHANNELS;
#endif
    return 2u;
}

static void wav_header(FILE *f, uint32_t bytes) {
    uint32_t h[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 0x00020003, 48000, 48000 * 8,
                      0x00200008, 0x61746164, bytes};
    fseek(f, 0, SEEK_SET);
    fwrite(h, 4, 11, f);
    fseek(f, 0, SEEK_END);
}

static void *renderer_tick(void *arg) {
    audio_set_thread_name("audren");
#ifdef __ANDROID__
    plat_thread_unpin();  // (not the presenting thread's fast cores: platform.h)
#endif
    Renderer *r = arg;
    float out[2 * 4096];
#ifdef __ANDROID__
    float out6[AUDIO_51_CHANNELS * 4096];
#endif
    uint32_t N = r->sample_count > 4096 ? 4096 : r->sample_count;
    int frame_bytes = (int)(N * 2 * sizeof(float));
    uint64_t next = 0;
    struct timespec now;
    int target = 4 * frame_bytes;  // queued audio to keep ahead of the device: >= 2 device periods
    if (r->stream) {
        SDL_AudioSpec dev;
        int dev_frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(r->stream), &dev, &dev_frames) && dev_frames > 0) {
            int t = (2 * dev_frames * (int)r->sample_rate / (dev.freq ? dev.freq : 48000) + (int)N) * 2 * (int)sizeof(float);
            if (t > target) target = t;
            LOG("[audren] device %d Hz, %d frames/period; queue target %d samples\n", dev.freq, dev_frames,
                target / (2 * (int)sizeof(float)));
        }
    }
    Drain drain = {0};
#ifdef __ANDROID__
    AudioRecovery rec;
    audio_recovery_state_init(&rec, &g_audio_sig, r->stream != NULL && !audio_recovery_off());
    static int diag_on = -1;
    if (diag_on < 0) {
        const char *de = getenv("LARECOMP_AUDIO_51_DIAG");
        diag_on = de && atoi(de) != 0;
    }
    bool last_ch_51 = settings_eff_audio_51();
#endif
    while (!r->quit) {
#ifdef __ANDROID__
        AA51State *aa = (AA51State *)r->aa51;
        bool ch_51 = settings_eff_audio_51();
        if (ch_51 != last_ch_51) {
            last_ch_51 = ch_51;
            if (aa) aa->fallback_locked = false;
            atomic_store_explicit(&g_aa51_fallback_2ch, false, memory_order_release);
        }
        bool want_51 = !audio_disabled() && ch_51 && g_aa51_api.ready;
        bool in_bg = false;
        uint32_t rgen = 0, dgen = 0;
        audio_recovery_load_signals(&g_audio_sig, &in_bg, &rgen, &dgen);
        if (aa) {
            atomic_store_explicit(&aa->gain, audio_effective_gain(), memory_order_relaxed);
            if (!want_51 && aa->active) {
                aa51_close_stream(aa);
                LOG("[audren-51] switched to 2ch stereo by setting\n");
                if (!r->stream) {
                    renderer_open_sdl_stereo(r);
                    target = audio_stream_target_bytes(r->stream, 2, r->sample_rate, N, true, frame_bytes);
                    audio_recovery_state_init(&rec, &g_audio_sig, r->stream != NULL && !audio_recovery_off());
                }
            }
            if (want_51 && aa->active) {
                if (in_bg && !aa->paused_bg) {
                    g_aa51_api.requestStop(aa->stream);
                    aa->paused_bg = true;
                } else if (!in_bg && aa->paused_bg) {
                    g_aa51_api.requestStart(aa->stream);
                    aa->paused_bg = false;
                }
                int had_err = atomic_exchange_explicit(&aa->err_flag, 0, memory_order_acq_rel);
                bool stall_reopen = aa->stalled && !in_bg && (mono_ns() - aa->stall_since_ns >= 750000000ull);
                if (had_err || dgen != aa->seen_removed_gen || stall_reopen) {
                    aa->seen_removed_gen = dgen;
                    aa->seen_resume_gen = rgen;
                    int ec = atomic_load_explicit(&aa->err_code, memory_order_relaxed);
                    LOG("[audren-51] AAudio stream %s (err=%d); rebuilding\n",
                        had_err ? "disconnected/error" : stall_reopen ? "stalled" : "route changed", ec);
                    aa51_close_stream(aa);
                    if (in_bg || !aa51_open_stream(r, aa)) {
                        aa->fallback_locked = !in_bg;
                        if (aa->fallback_locked)
                            atomic_store_explicit(&g_aa51_fallback_2ch, true, memory_order_release);
                        renderer_open_sdl_stereo(r);
                        target = audio_stream_target_bytes(r->stream, 2, r->sample_rate, N, true, frame_bytes);
                        audio_recovery_state_init(&rec, &g_audio_sig, !audio_recovery_off());
                    }
                }
                aa->seen_resume_gen = rgen;
            } else if (want_51 && !aa->active && !aa->fallback_locked && !in_bg) {
                if (aa51_open_stream(r, aa)) {
                    pthread_mutex_lock(&g_audio_sdl_lock);
                    if (r->stream) {
                        SDL_DestroyAudioStream(r->stream);
                        r->stream = NULL;
                    }
                    pthread_mutex_unlock(&g_audio_sdl_lock);
                    drain = (Drain){0};
                } else {
                    aa->fallback_locked = true;
                    atomic_store_explicit(&g_aa51_fallback_2ch, true, memory_order_release);
                    if (!r->stream) {
                        renderer_open_sdl_stereo(r);
                        target = audio_stream_target_bytes(r->stream, 2, r->sample_rate, N, true, frame_bytes);
                        audio_recovery_state_init(&rec, &g_audio_sig, r->stream != NULL && !audio_recovery_off());
                    }
                }
            } else if (!aa->active && dgen != aa->seen_removed_gen) {
                aa->seen_removed_gen = dgen;
                if (want_51) aa->fallback_locked = false;
            }
        }
        if (aa && aa->active) {
            aa51_wait_space(aa, N, aa->target_frames, (uint64_t)N * 1000000000ull / r->sample_rate, &r->quit, in_bg);
            pthread_mutex_lock(&r->lock);
            if (r->state == 0) {
                render_frame(r, r->wav ? out : NULL, out6, aa->map);
                r->elapsed_frames++;
            } else {
                memset(out6, 0, sizeof(float) * AUDIO_51_CHANNELS * N);
                if (r->wav) memset(out, 0, frame_bytes);
            }
            pthread_mutex_unlock(&r->lock);
            if (!aa->stalled && !in_bg)
                audio_51_ring_write(&aa->ring, out6, N);
            if (diag_on) {
                if (r->state == 0) audio_51_diag_accum(&aa->diag, out6, N);
                uint64_t now_ns = mono_ns();
                if (now_ns - aa->last_diag_ns >= 2000000000ull) {
                    int32_t xr = (aa->stream && g_aa51_api.getXRunCount) ? g_aa51_api.getXRunCount(aa->stream) : 0;
                    uint64_t uf = atomic_load_explicit(&aa->ring.underflow_frames, memory_order_relaxed);
                    uint64_t of = atomic_load_explicit(&aa->ring.overflow_frames, memory_order_relaxed);
                    LOG("[audren-51] rms dBFS FL=%.1f FR=%.1f FC=%.1f LFE=%.1f BL=%.1f BR=%.1f | xruns=%d (+%d) uflow=%llu oflow=%llu\n",
                        audio_51_diag_dbfs(&aa->diag, 0), audio_51_diag_dbfs(&aa->diag, 1),
                        audio_51_diag_dbfs(&aa->diag, 2), audio_51_diag_dbfs(&aa->diag, 3),
                        audio_51_diag_dbfs(&aa->diag, 4), audio_51_diag_dbfs(&aa->diag, 5),
                        xr, xr - aa->last_xrun, (unsigned long long)uf, (unsigned long long)of);
                    aa->last_xrun = xr;
                    aa->last_diag_ns = now_ns;
                    audio_51_diag_reset(&aa->diag);
                }
            }
            if (r->wav && r->state == 0) {
                fwrite(out, 1, frame_bytes, r->wav);
                r->wav_bytes += frame_bytes;
                if ((r->elapsed_frames & 255) == 0) { wav_header(r->wav, r->wav_bytes); fflush(r->wav); }
            }
            pthread_mutex_lock(&g_klock);
            kernel_signal(r->event);
            pthread_mutex_unlock(&g_klock);
            continue;
        }
        audio_recovery_step(&rec, &drain, &r->stream, SDL_AUDIO_F32, 2, r->sample_rate, N, true, &target,
                            frame_bytes, "audren");
#endif
        if (r->stream) {
            drain_wait(&drain, r->stream, target, (uint64_t)N * 1000000000ull / r->sample_rate, frame_bytes, &r->quit, "audren");
        } else {
            clock_gettime(CLOCK_MONOTONIC, &now);
            uint64_t t = now.tv_sec * 1000000000ull + now.tv_nsec;
            if (!next) next = t;
            if (next > t) { struct timespec ts = {0, (long)(next - t)}; nanosleep(&ts, NULL); }
            next += (uint64_t)N * 1000000000ull / r->sample_rate;
        }
        pthread_mutex_lock(&r->lock);
        if (r->state == 0) {
            render_frame(r, out, NULL, NULL);
            r->elapsed_frames++;
        } else {
            memset(out, 0, frame_bytes);
        }
        pthread_mutex_unlock(&r->lock);
        if (r->stream) { apply_gain(r->stream); SDL_PutAudioStreamData(r->stream, out, frame_bytes); }
        if (r->wav && r->state == 0) {
            fwrite(out, 1, frame_bytes, r->wav);
            r->wav_bytes += frame_bytes;
            if ((r->elapsed_frames & 255) == 0) { wav_header(r->wav, r->wav_bytes); fflush(r->wav); }
        }
        pthread_mutex_lock(&g_klock);
        kernel_signal(r->event);
        pthread_mutex_unlock(&g_klock);
    }
    return NULL;
}

// A voice's parameters: 0x170 bytes, or 0x188 with float biquads (TOTK's REV15): two BiquadFilterParameter2 at 0x24
// (enable, 3 reserved, f32 numerator[3], denominator[2]: 0x18 each, not the 0xC of Q14 ones) and everything after
// them 0x18 further on - read at the old offsets, every voice after the first was garbage, wave buffers at
// 0x380000000000, and a new game crashed as its sounds started.
static void update_voice(Renderer *r, Voice *v, const uint8_t *p, uint8_t *out, bool float_bq) {
    const int s = float_bq ? 0x18 : 0;  // (the fields after the biquads)
    uint8_t is_new = p[8];
    if (is_new) {
        memset(v, 0, sizeof *v);
        v->play_state = 1;
        v->mix_id = -1;
        v->splitter_id = 0xFFFFFFFF;
        for (int i = 0; i < WB_COUNT; i++) v->wb[i].sent = 1;
        v->is_new = 1;
    }
    v->in_use = 1;
    uint8_t ps = p[10];
    if (ps == 0) v->play_state = 0;
    else if (ps == 1) { if (v->play_state != 1) v->play_state = 2; }
    else if (ps == 2) v->play_state = 3;
    v->fmt = p[11];
    memcpy(&v->rate, p + 12, 4);
    uint32_t ch;
    memcpy(&ch, p + 24, 4);
    v->chans = ch > 6 ? 6 : (uint8_t)ch;
    memcpy(&v->pitch, p + 28, 4);
    memcpy(&v->volume, p + 32, 4);
    memcpy(&v->wb_count, p + 60 + s, 4);
    memcpy(&v->ds_addr, p + 72 + s, 8);
    memcpy(&v->mix_id, p + 88 + s, 4);
    memcpy(&v->splitter_id, p + 92 + s, 4);
    static int split_logged;
    if (is_new && v->splitter_id < r->splitters && split_logged++ < 16)
        LOG("[audren] v%ld through splitter %u (mix %d, fmt %u, %u Hz, %u channels)\n", (long)(v - r->voice),
            v->splitter_id, v->mix_id, p[11], *(const uint32_t *)(p + 12), *(const uint32_t *)(p + 24));
    memcpy(v->chan_ids, p + 320 + s, 24);
    v->flush += p[345 + s];
    memcpy(&v->behaviour, p + 348 + s, 2);
    if (p[344 + s]) v->drop = 0;
    for (int f = 0; f < 2; f++) {  // BiquadFilterParameter: enable, reserved, s16 numerator[3], denominator[2] (Q14)
        const uint8_t *b = p + 36 + f * (float_bq ? 0x18 : 12);
        if (b[0] && !v->bq_on[f]) v->bq_reset[f] = 1;
        v->bq_on[f] = b[0];
        if (float_bq) {
            memcpy(v->bq[f], b + 4, 5 * sizeof(float));
        } else {
            int16_t c[5];
            memcpy(c, b + 2, 10);
            for (int k = 0; k < 5; k++) v->bq[f][k] = c[k] / 16384.0f;
        }
        if (float_bq && b[0] && v->bq_reset[f]) {  // (TOTK's are one-pole low-passes, a0 + b1 = 1: stable as read)
            float b1 = v->bq[f][3], b2 = v->bq[f][4];
            static int nlog;
            if (!(fabsf(b2) < 1 && fabsf(b1) < 1 - b2) && nlog++ < 8)
                LOG("[audren] v%ld float biquad%d unstable as read: %.5f %.5f %.5f / %.5f %.5f\n", (long)(v - r->voice), f,
                    v->bq[f][0], v->bq[f][1], v->bq[f][2], b1, b2);
        }
        if (b[0] && v->bq_reset[f] && getenv("LARECOMP_AUDIO_LOG"))
            LOG("[audren] v%ld biquad%d on: %.4f %.4f %.4f / %.4f %.4f\n", (long)(v - r->voice), f, v->bq[f][0], v->bq[f][1],
                v->bq[f][2], v->bq[f][3], v->bq[f][4]);
    }
    ChanState *cs0 = &r->chst[v->chan_ids[0] % r->voices];
    if (is_new)
        for (int c = 0; c < v->chans; c++) memset(r->chst[v->chan_ids[c] % r->voices].valid, 0, WB_COUNT);
    for (int i = 0; i < WB_COUNT; i++) {
        const uint8_t *w = p + 96 + s + i * 0x38;
        WaveBuf *wb = &v->wb[i];
        if (!cs0->valid[i] && wb->sent) wb->addr = 0;
        if (!w[26]) {  // !SentToServer: a new buffer for the DSP
            memcpy(&wb->addr, w, 8);
            memcpy(&wb->size, w + 8, 8);
            memcpy(&wb->start, w + 16, 4);
            memcpy(&wb->end, w + 20, 4);
            wb->loop = w[24];
            wb->eos = w[25];
            memcpy(&wb->loop_count, w + 28, 4);
            memcpy(&wb->ctx, w + 32, 8);
            memcpy(&wb->loop_start, w + 48, 4);
            memcpy(&wb->loop_end, w + 52, 4);
            if ((r->revision >> 24) - '0' < 8) {  // WaveBuffer version 1: loop forever over [start, end)
                wb->loop_count = -1;
                wb->loop_start = wb->loop_end = 0;
            }
            wb->sent = 0;
            static int dumped;
            if (getenv("LARECOMP_AUDIO_DUMPWB") && !dumped && wb->size > 0x100000 && v->fmt == 6 && v->ds_addr) {
                dumped = 1;
                FILE *f = fopen("build/wb_dump.bin", "wb");
                if (f) {
                    uint32_t hdr[4] = {(uint32_t)wb->size, wb->start, wb->end, (uint32_t)(wb->ctx != 0)};
                    fwrite(hdr, 4, 4, f);
                    fwrite((const void *)(uintptr_t)v->ds_addr, 1, 32, f);
                    int16_t ctx[3] = {0};
                    if (wb->ctx) memcpy(ctx, (const void *)(uintptr_t)wb->ctx, 6);
                    fwrite(ctx, 2, 3, f);
                    fwrite((const void *)(uintptr_t)wb->addr, 1, wb->size, f);
                    fclose(f);
                    LOG("[audren] dumped wave buffer %llx (%llx bytes) ds %llx ctx %d %d %d\n", (unsigned long long)wb->addr,
                        (unsigned long long)wb->size, (unsigned long long)v->ds_addr, ctx[0], ctx[1], ctx[2]);
                }
            }
            static int vlog = -1;
            if (vlog < 0) vlog = getenv("LARECOMP_AUDIO_LOG") ? 1 : 0;
            if (vlog)
                LOG("[audren] f%llu v%ld wb%d fmt %u rate %u ch %u pitch %.3f vol %.3f mix %d res %u addr %llx size %llx "
                    "[%u,%u) loop %u/%d eos %u ctx %llx ds %llx\n", (unsigned long long)r->elapsed_frames,
                    (long)(v - r->voice), i, v->fmt, v->rate, v->chans, v->pitch, v->volume, v->mix_id, v->chan_ids[0],
                    (unsigned long long)wb->addr, (unsigned long long)wb->size, wb->start, wb->end, wb->loop,
                    wb->loop_count, wb->eos, (unsigned long long)wb->ctx, (unsigned long long)v->ds_addr);
            if (vlog && v->ds_addr && in_guest(v->ds_addr, 38)) {  // (a garbage voice's address is no place to read)
                const int16_t *k = (const int16_t *)(uintptr_t)v->ds_addr;
                LOG("[audren]   coefs v%ld:", (long)(v - r->voice));
                for (int j = 0; j < 19; j++) LOG(" %d", k[j]);
                LOG("\n");
            }
        }
    }
    // VoiceOutStatus
    if (is_new || v->is_new) {
        memset(out, 0, 0x10);
    } else {
        memcpy(out, &cs0->played, 8);
        memcpy(out + 8, &cs0->consumed, 4);
        out[12] = v->drop;
    }
}

static void update_mix(Renderer *r, const uint8_t *p, int id) {
    if (id < 0 || (uint32_t)id >= r->nmix) return;
    Mix *m = &r->mix[id];
    memcpy(&m->volume, p, 4);
    memcpy(&m->bufs, p + 8, 4);
    if (m->bufs > MIXBUF_MAX) m->bufs = MIXBUF_MAX;
    m->used = p[12];
    memcpy(&m->dest, p + 0x924, 4);
    memcpy(&m->dest_splitter, p + 0x928, 4);
    memcpy(m->vol, p + 0x24, sizeof m->vol);
    if (!m->buf) m->buf = calloc(MIXBUF_MAX * r->sample_count, sizeof(float));
    // (once per mix; LARECOMP_AUDIO_LOG: every update - before REV7 every update carries every mix)
    static uint64_t logged;
    if (id < 64 && (logged >> id & 1) && !ENV("LARECOMP_AUDIO_LOG")) return;
    if (id < 64) logged |= 1ull << id;
    LOG("[audren] mix %d used %u vol %.3f bufs %u dest %d splitter %d:", id, m->used, m->volume, m->bufs, m->dest,
        (int)m->dest_splitter);
    for (int i = 0; i < MIXBUF_MAX * MIXBUF_MAX; i++)
        if (m->vol[i] != 0) LOG(" %d>%d=%.3f", i / MIXBUF_MAX, i % MIXBUF_MAX, m->vol[i]);
    LOG("\n");
}

// RequestUpdate: input is an UpdateDataHeader + sections; write a matching output.
static void request_update(Renderer *r, IpcReq *req, IpcResp *resp) {
    IpcBuf *in = in_buf(req, 0), *out = out_buf(req, 0);
    if (!in || !out || !in->size || !out->size) return;
    const uint8_t *ip = (const uint8_t *)(uintptr_t)in->addr;
    uint8_t *op = (uint8_t *)(uintptr_t)out->addr;
    const uint32_t *h = (const uint32_t *)ip;
    uint32_t behavior_sz = h[1], pools_sz = h[2], voices_sz = h[3], chans_sz = h[4], effects_sz = h[5];
    uint32_t mixes_sz = h[6], sinks_sz = h[7], perf_sz = h[8];
    {
        static int dump_n = -1;
        static long count;
        if (dump_n < 0) dump_n = getenv("LARECOMP_AUDIO_DUMP") ? 1 : 0;
        count++;
        if (dump_n && (count == 300 || count == 2000 || count == 6000 || count == 12000)) {
            // (LARECOMP_AUDIO_DUMP=<folder>: there instead of build/ - Android: the app's internal files, which
            // run-as reads; its external folder is out of the shell's reach)
            const char *dir = getenv("LARECOMP_AUDIO_DUMP");
            char path[1100];
            snprintf(path, sizeof path, "%s/audren_in_%ld.bin", strcmp(dir, "1") ? dir : "build", count);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(ip, 1, in->size, f); fclose(f); }
            LOG("[audren] dumped %s (%llu bytes, rev %08x)\n", path, (unsigned long long)in->size, r->revision);
        }
    }
    uint32_t vsz = r->voices && voices_sz % r->voices == 0 ? voices_sz / r->voices : 0x170;
    if (vsz != 0x170 && vsz != 0x188) {
        static int warned;
        if (!warned++) LOG("[audren] voices of %#x bytes (%u for %u voices): read as 0x170\n", vsz, voices_sz, r->voices);
        vsz = 0x170;
    }
    uint32_t npools = pools_sz / 0x20, nvoices = voices_sz / vsz, neffects = effects_sz / 0xC0;
    uint32_t nchans = chans_sz / 0x70, nsinks = sinks_sz / 0x140;
    if (nvoices > r->voices) nvoices = r->voices;
    if (nchans > r->voices) nchans = r->voices;
    memset(op, 0, out->size);
    uint32_t *oh = (uint32_t *)op;
    oh[0] = h[0];
    uint32_t o = 0x40;
    pthread_mutex_lock(&r->lock);
    // memory pools: acknowledge attach/detach requests
    const uint8_t *pin = ip + 0x40 + behavior_sz;
    oh[2] = npools * 0x10;
    for (uint32_t i = 0; i < npools && o + 0x10 <= out->size; i++, o += 0x10) {
        uint32_t st = *(const uint32_t *)(pin + i * 0x20 + 0x10);
        *(uint32_t *)(op + o) = st == 4 ? 5 : st == 2 ? 3 : st;
    }
    // voice channel resources
    const uint8_t *cin = pin + pools_sz;
    for (uint32_t i = 0; i < nchans; i++) {
        const uint8_t *c = cin + i * 0x70;
        uint32_t id;
        memcpy(&id, c, 4);
        if (id >= r->voices) continue;
        r->chres[id].used = c[0x64];
        if (c[0x64]) memcpy(r->chres[id].mix, c + 4, sizeof r->chres[id].mix);
    }
    // voices: each the section's size over the renderer's voice count (0x170; 0x188 with float biquads: REV15)
    const uint8_t *vin = cin + chans_sz;
    oh[3] = r->voices * 0x10;
    for (uint32_t i = 0; i < r->voices; i++) r->voice[i].in_use = 0;
    uint32_t vout = o;
    for (uint32_t i = 0; i < nvoices && o + 0x10 <= out->size; i++, o += 0x10) {
        const uint8_t *v = vin + i * vsz;
        if (v[9]) update_voice(r, &r->voice[i], v, op + o, vsz == 0x188);
    }
    o = vout + oh[3];  // (the status of every voice, as the header says, whatever came in)
    // effects (not processed): report them as enabled/disabled per request
    const uint8_t *ein = vin + voices_sz;
    // (REV9 on, BOTW 1.8.2's SDK 20 is REV13: an effect's status is 0x90 bytes, its result state after the first 0x10)
    uint32_t rev = (r->revision >> 24) - '0', estat = rev >= 9 ? 0x90 : 0x10;
    oh[5] = neffects * estat;
    for (uint32_t i = 0; i < neffects && o + estat <= out->size; i++, o += estat) {
        const uint8_t *e = ein + i * 0xC0;
        op[o] = e[2] ? 3 : 4;  // EffectState Enabled / Disabled
        if (i < r->effects) effect_update(&r->fx[i], e);
        static uint32_t seen_types;
        if (e[0] && e[0] < 32 && !(seen_types & (1u << e[0]))) {
            seen_types |= 1u << e[0];
            LOG("[audren] effect type %u used%s: slot %u mix %d enabled %u\n", e[0], e[0] == 2 || e[0] == 4 || e[0] == 5 || e[0] == 7 ? "" : " (not implemented)", i,
                *(const int32_t *)(e + 4), e[2]);
        }
        if (e[0] && getenv("LARECOMP_AUDIO_LOG")) {
            static uint8_t last[16][0xC0];
            if (i < 16 && memcmp(last[i], e, 0xC0)) {
                memcpy(last[i], e, 0xC0);
                LOG("[audren] f%llu effect %u:", (unsigned long long)r->elapsed_frames, i);
                for (int k = 0; k < 0x70; k += 4) LOG(" %08x", *(const uint32_t *)(e + k));
                LOG("\n");
            }
        }
    }
    // mixes: the section ends right before the sinks; the splitters' between the effects and it
    const uint8_t *sin = ip + h[15] - perf_sz - sinks_sz;
    const uint8_t *min = sin - mixes_sz;
    const uint8_t *spl = ein + effects_sz;
    if (r->splitters && spl + 0x20 <= min && *(const uint32_t *)spl == 0x48444E53) {
        uint32_t ns = *(const uint32_t *)(spl + 4), nd = *(const uint32_t *)(spl + 8);
        static int dumped;
        const char *dir = getenv("LARECOMP_AUDIO_DUMP");
        if (dir && (ns || nd) && dumped < 4) {  // (the first updates that change splitters: their layout)
            char path[1100];
            snprintf(path, sizeof path, "%s/audren_split_%d.bin", strcmp(dir, "1") ? dir : "build", dumped++);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(ip, 1, in->size, f); fclose(f); }
            LOG("[audren] dumped %s: %u splitters, %u destinations in %#lx bytes at %#lx\n", path, ns, nd,
                (long)(min - spl), (long)(spl - ip));
        }
        update_splitters(r, spl, min);
    }
    if ((r->revision >> 24) - '0' >= 7 && *(const uint32_t *)min == 0xCAFEBABE) {
        uint32_t n = *(const uint32_t *)(min + 4);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *m = min + 0x20 + i * 0x930;
            int32_t id;
            memcpy(&id, m + 16, 4);
            update_mix(r, m, id);
        }
    } else {
        for (uint32_t i = 0; i < mixes_sz / 0x930; i++) update_mix(r, min + i * 0x930, i);
    }
    // sinks
    oh[7] = nsinks * 0x20;
    for (uint32_t i = 0; i < nsinks; i++, o += 0x20) {
        const uint8_t *s = sin + i * 0x140;
        if (s[0] == 1) {  // device sink
            r->sink_used = s[1];
            uint32_t n;
            memcpy(&n, s + 0x20 + 0x100, 4);
            r->sink_inputs = n > 6 ? 6 : n;
            memcpy(r->sink_input, s + 0x124, 6);
        }
    }
    uint64_t elapsed = r->elapsed_frames;
    pthread_mutex_unlock(&r->lock);
    oh[8] = perf_sz || rev >= 9 ? 0x10 : 0;  // (the REV9+ SDK always reads a 0x10-byte performance status)
    o += oh[8];
    oh[1] = 0xB0;  // behavior / error info
    o += 0xB0;
    if (rev >= 5) {  // render info: elapsed frame count (REV5 on; BOTW 1.0.0 is REV1)
        oh[10] = 0x10;
        if (o + 0x10 <= out->size) *(uint64_t *)(op + o) = elapsed;
        o += 0x10;
    }
    oh[15] = o;
    static int logged;
    if (!logged++) {  // (the first update: what this SDK's renderer revision sends, what we answer)
        LOG("[audren] revision %.4s, update in:", (const char *)&h[0]);
        for (int i = 0; i < 16; i++) LOG(" %x", h[i]);
        LOG("\n[audren] update out:");
        for (int i = 0; i < 16; i++) LOG(" %x", oh[i]);
        LOG(" (out buffer %llu bytes)\n", (unsigned long long)out->size);
    }
    (void)resp;
}

static void renderer_open_output(Renderer *r) {
    if (getenv("LARECOMP_AUDIO_WAV")) {
        r->wav = fopen(getenv("LARECOMP_AUDIO_WAV"), "wb");
        if (r->wav) wav_header(r->wav, 0);
    }
    if (audio_disabled()) return;
#ifdef __ANDROID__
    AA51State *aa = calloc(1, sizeof *aa);
    audio_51_parse_map(getenv("LARECOMP_AUDIO_51_MAP"), aa->map);
    audio_recovery_load_signals(&g_audio_sig, NULL, &aa->seen_resume_gen, &aa->seen_removed_gen);
    r->aa51 = aa;
    bool want_51 = settings_eff_audio_51();
    if (want_51 && aa51_open_stream(r, aa))
        return;
    if (want_51) {
        aa->fallback_locked = true;
        atomic_store_explicit(&g_aa51_fallback_2ch, true, memory_order_release);
    }
#endif
    renderer_open_sdl_stereo(r);
}

static void audio_renderer(Service *s, IpcReq *req, IpcResp *resp) {
    Renderer *r = s->state;
    switch (req->cmd) {
    case 0: OUT(uint32_t, 0) = r->sample_rate; resp_size(resp, 4); break;
    case 1: OUT(uint32_t, 0) = r->sample_count; resp_size(resp, 4); break;
    case 2: OUT(uint32_t, 0) = r->mix_buffers; resp_size(resp, 4); break;
    case 3: OUT(uint32_t, 0) = r->state; resp_size(resp, 4); break;
    case 4: case 10: request_update(r, req, resp); break;
    case 5: r->state = 0; break;
    case 6: r->state = 1; break;
    case 7: resp->copy_handles[resp->ncopy++] = r->event_r; break;
    case 8: break;
    case 9: OUT(uint32_t, 0) = 100; resp_size(resp, 4); break;
    default: LOG("[audren] IAudioRenderer cmd %u (ok)\n", req->cmd);
    }
}

static uint32_t new_event_handle(void) {
    uint32_t w, r;
    kernel_create_event_pair(&w, &r);
    return r;
}

static void audio_device(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 6: {  // ListAudioDeviceName(Auto)
        IpcBuf *b = out_buf(req, 0);
        if (b && b->size >= 0x100) strcpy((char *)(uintptr_t)b->addr, "AudioTvOutput");
        OUT(uint32_t, 0) = 1;
        resp_size(resp, 4);
        break;
    }
    case 3: case 10: {  // GetActiveAudioDeviceName(Auto)
        IpcBuf *b = out_buf(req, 0);
        if (b && b->size) strncpy((char *)(uintptr_t)b->addr, "AudioTvOutput", b->size);
        break;
    }
    case 4: case 11: case 12: resp->copy_handles[resp->ncopy++] = new_event_handle(); break;
    case 5: OUT(uint32_t, 0) = audio_51_reported_channels(); resp_size(resp, 4); break;  // GetActiveChannelCount
    case 8: OUT(float, 0) = 1.0f; resp_size(resp, 4); break;
    default: break;
    }
}

typedef struct AudioOut AudioOut;
static void audio_track(Renderer *r, AudioOut *a);

SERVICE("audren:u", audren_u) {
    (void)s;
    switch (req->cmd) {
    case 0: {  // OpenAudioRenderer(params, work size, aruid, pid, transfer mem, process)
        Renderer *r = calloc(1, sizeof *r);
        const uint32_t *p = (const uint32_t *)req->data;
        r->sample_rate = p[0]; r->sample_count = p[1]; r->mix_buffers = p[2]; r->submixes = p[3];
        r->voices = p[4]; r->sinks = p[5]; r->effects = p[6]; r->perf_frames = p[7];
        r->splitters = p[9];
        r->dests = p[10];
        r->revision = p[12];
        r->state = 1;
        if (r->voices > 1024) r->voices = 1024;
        r->nmix = r->submixes + 1;
        pthread_mutex_init(&r->lock, NULL);
        r->voice = calloc(r->voices, sizeof(Voice));
        r->chres = calloc(r->voices, sizeof(ChanRes));
        r->chst = calloc(r->voices, sizeof(ChanState));
        r->mix = calloc(r->nmix, sizeof(Mix));
        r->fx = calloc(r->effects ? r->effects : 1, sizeof(Effect));
        r->spl = calloc(r->splitters ? r->splitters : 1, sizeof(Splitter));
        r->dest = calloc(r->dests ? r->dests : 1, sizeof(SplitDest));
        renderer_open_output(r);
        r->event = kernel_create_event_pair(&r->event_w, &r->event_r);
        pthread_create(&r->thread, NULL, renderer_tick, r);
        audio_track(r, NULL);
        LOG("[audren] renderer %u Hz, %u samples/frame, %u voices, %u mixes, %u mix buffers, %u splitters (%u "
            "destinations), %u effects\n", r->sample_rate, r->sample_count, r->voices, r->nmix, r->mix_buffers,
            r->splitters, r->dests, r->effects);
        ipc_return_object(resp, service_new("IAudioRenderer", audio_renderer, r));
        break;
    }
    case 1: {  // GetWorkBufferSize(params)
        // The renderer here mixes in host memory and never touches the work buffer: only the game's heaps see this
        // size. It was 16 MB for any renderer, which LAS and BOTW had room for; TOTK sizes its sound heap from its
        // own data (System/HeapSize), and that ran out with 16 MB taken from it - an allocation came back null and
        // the game wrote through it. Now about what the console asks for these parameters (~1 MB for TOTK's 96
        // voices): mix buffers, voice, mix, effect, sink and memory pool states, splitters, performance frames and
        // the command buffer.
        const uint32_t *p = (const uint32_t *)req->data;
        uint64_t samples = p[1], mixbufs = p[2], mixes = p[3] + 1ull, voices = p[4], sinks = p[5], effects = p[6];
        uint64_t perf = p[7], splitters = p[9], dests = p[10];
#define A64(x) (((x) + 0x3F) & ~0x3Full)
        uint64_t n = A64(4 * samples * (mixbufs + 6) * 2) + A64(4 * mixbufs * 2) + A64(0x1000 * voices) +
                     A64(0x940 * mixes + 4 * mixes * mixes) + A64(0x2000 * effects) + A64(0x400 * sinks) +
                     A64(0x100 * (effects + voices * 4)) + A64(0x60 * splitters + 0xE0 * dests) +
                     A64(perf ? (perf + 1) * (0x20 + 0x14 * (voices + effects + sinks + mixes + 1)) : 0) +
                     A64(0x20000 + 0x80 * voices);
#undef A64
        OUT(uint64_t, 0) = (n + 0xFFF) & ~0xFFFull;
        LOG("[audren] GetWorkBufferSize -> %#llx\n", (unsigned long long)OUT(uint64_t, 0));
        resp_size(resp, 8);
        break;
    }
    case 2: case 4: ipc_return_object(resp, service_new("IAudioDevice", audio_device, NULL)); break;
    default: LOG("[audren] cmd %u (ok)\n", req->cmd);
    }
}

// ------------------------------------------------------------------ audout (buffers released in real time)
typedef struct AudioOut {
    uint32_t rate, channels, state;
    uint64_t tags[64], sizes[64], datas[64];
    SDL_AudioStream *stream;
    FILE *wav;
    uint32_t wav_bytes;
    int queued, released_n;
    uint64_t released[64];
    uint32_t ev_r, ev_w;
    KEvent *event;
    uint64_t played;
    pthread_mutex_t lock;
    pthread_t thread;
    volatile bool quit;  // reboot (audio_reset)
} AudioOut;

// Every renderer / audio out of this boot: a reboot stops their threads (they read guest memory and signal this
// boot's kernel events) and closes their output streams.
static Renderer *g_rens[8];
static AudioOut *g_outs[8];
static pthread_mutex_t g_track_lock = PTHREAD_MUTEX_INITIALIZER;
static void audio_track(Renderer *r, AudioOut *a) {
    pthread_mutex_lock(&g_track_lock);
    for (int i = 0; i < 8; i++) {
        if (r && !g_rens[i]) { g_rens[i] = r; r = NULL; }
        if (a && !g_outs[i]) { g_outs[i] = a; a = NULL; }
    }
    pthread_mutex_unlock(&g_track_lock);
}

static void audout_free(AudioOut *a) {
    a->quit = true;
    pthread_join(a->thread, NULL);
    if (a->stream) SDL_DestroyAudioStream(a->stream);
    if (a->wav) fclose(a->wav);
    free(a);
}

// The game closes its IAudioOut after every movie (the title's attract loop opens one per showing): stop the
// thread and the output stream then, or each showing leaves both running and fills g_outs.
static void audout_close(Service *s) {
    AudioOut *a = s->state;
    bool mine = false;
    pthread_mutex_lock(&g_track_lock);
    for (int i = 0; i < 8; i++) if (g_outs[i] == a) { g_outs[i] = NULL; mine = true; }
    pthread_mutex_unlock(&g_track_lock);
    if (!mine) return;  // (a reboot already closed it)
    s->state = NULL;
    audout_free(a);
    LOG("[audout] closed\n");
}

// Stops and frees every renderer / audio out of this boot. runtime/main.c teardown calls it before the renderer's
// reset: their threads read the voices' samples from guest memory, which on Adreno 8xx is GPU memory that reset frees
// (vulkan/exec.c vk_exec_reset) - Quit > Return to start crashed in adpcm_next (POCO F7 Ultra, 2026-10-25). The reset
// hook below finds nothing left then.
void audio_stop(void) {
    int n = 0;
    for (int i = 0; i < 8; i++) {
        Renderer *r = g_rens[i];
        if (r) {
            r->quit = true;
            pthread_join(r->thread, NULL);
#ifdef __ANDROID__
            if (r->aa51) {
                aa51_close_stream((AA51State *)r->aa51);
                free(r->aa51);
                r->aa51 = NULL;
            }
#endif
            if (r->stream) SDL_DestroyAudioStream(r->stream);
            if (r->wav) { wav_header(r->wav, r->wav_bytes); fclose(r->wav); }
            for (uint32_t m = 0; m < r->nmix; m++) free(r->mix[m].buf);
            for (uint32_t k = 0; k < r->splitters; k++) free(r->spl[k].ids);
            for (uint32_t k = 0; k < r->effects; k++) free(r->fx[k].lm.delay), r3_free(r->fx[k].r3);
            free(r->voice), free(r->chres), free(r->chst), free(r->mix), free(r->fx);  // (reverb delay lines leak)
            free(r->spl), free(r->dest);
            free(r);
            g_rens[i] = NULL;
            n++;
        }
        if (g_outs[i]) { audout_free(g_outs[i]); g_outs[i] = NULL; n++; }
    }
#ifdef __ANDROID__
    audio_recovery_signals_reset(&g_audio_sig);
#endif
    if (n) LOG("[audio] reboot: %d outputs closed\n", n);
}
RT_ON_RESET(audio_reset) { audio_stop(); }

// Buffers are copied into an SDL stream and released once the stream has drained below its target, so the
// stream plays the role of the hardware queue. Without a device, buffers are released in real time.
static void *audout_thread(void *arg) {
    audio_set_thread_name("aud-out");
#ifdef __ANDROID__
    plat_thread_unpin();  // (not the presenting thread's fast cores: platform.h)
#endif
    AudioOut *a = arg;
    uint32_t ch = a->channels ? a->channels : 2;
    int target = 0;
    if (a->stream) {
        SDL_AudioSpec dev;
        int dev_frames = 0;
        if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(a->stream), &dev, &dev_frames) || dev_frames <= 0)
            dev_frames = 1024;
        target = 2 * dev_frames * 2 * (int)ch;  // bytes of s16 at the source rate (close enough at 48 kHz)
    }
    Drain drain = {0};
#ifdef __ANDROID__
    AudioRecovery rec;
    audio_recovery_state_init(&rec, &g_audio_sig, a->stream != NULL && !audio_recovery_off());
#endif
    while (!a->quit) {
#ifdef __ANDROID__
        audio_recovery_step(&rec, &drain, &a->stream, SDL_AUDIO_S16, (int)ch, a->rate ? a->rate : 48000, 0, false,
                            &target, 0, "audout");
#endif
        pthread_mutex_lock(&a->lock);
        uint64_t size = 0, tag = 0, data = 0;
        if (a->state == 0 && a->queued) { size = a->sizes[0]; tag = a->tags[0]; data = a->datas[0]; }
        pthread_mutex_unlock(&a->lock);
        if (!size) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); continue; }
        uint64_t frames = size / (2 * ch);
        if (a->stream) {
            apply_gain(a->stream);
            if (data) SDL_PutAudioStreamData(a->stream, (const void *)(uintptr_t)data, (int)size);
            drain_wait(&drain, a->stream, target + 1, frames * 1000000000ull / (a->rate ? a->rate : 48000), data ? (int)size : 0,
                       &a->quit, "audout");
        } else {
            uint64_t ns = frames * 1000000000ull / (a->rate ? a->rate : 48000);
            struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
            nanosleep(&ts, NULL);
        }
        if (a->wav && data) { fwrite((const void *)(uintptr_t)data, 1, size, a->wav); a->wav_bytes += (uint32_t)size; }
        pthread_mutex_lock(&a->lock);
        if (a->queued && a->tags[0] == tag) {
            if (a->released_n < 64) a->released[a->released_n++] = a->tags[0];
            memmove(a->tags, a->tags + 1, (a->queued - 1) * 8);
            memmove(a->sizes, a->sizes + 1, (a->queued - 1) * 8);
            memmove(a->datas, a->datas + 1, (a->queued - 1) * 8);
            a->queued--;
            a->played += frames;
        }
        pthread_mutex_unlock(&a->lock);
        pthread_mutex_lock(&g_klock);
        kernel_signal(a->event);
        pthread_mutex_unlock(&g_klock);
    }
    return NULL;
}

static void audio_out(Service *s, IpcReq *req, IpcResp *resp) {
    AudioOut *a = s->state;
    if (getenv("LARECOMP_AUDIO_LOG") && req->cmd != 3 && req->cmd != 7) {
        IpcBuf *ob = out_buf(req, 0);
        LOG("[audout] cmd %u out %llx/%llx\n", req->cmd, ob ? (unsigned long long)ob->addr : 0ull,
            ob ? (unsigned long long)ob->size : 0ull);
    }
    switch (req->cmd) {
    case 0: OUT(uint32_t, 0) = a->state; resp_size(resp, 4); break;   // GetAudioOutState
    case 1: a->state = 0; break;                                      // Start
    case 2: a->state = 1; break;                                      // Stop
    case 3: case 7: {  // AppendAudioOutBuffer(tag) <- AudioOutBuffer {next, samples, capacity, size, offset}
        IpcBuf *b = in_buf(req, 0);
        uint64_t tag = IN(uint64_t, 0);
        uint64_t size = b && b->size >= 0x28 ? ((uint64_t *)(uintptr_t)b->addr)[3] : 0;
        if (getenv("LARECOMP_AUDIO_LOG") && b)
            LOG("[audout] append tag %llx buf %llx size %llx: %llx %llx %llx %llx %llx\n", (unsigned long long)tag,
                (unsigned long long)b->addr, (unsigned long long)b->size, ((unsigned long long *)(uintptr_t)b->addr)[0],
                ((unsigned long long *)(uintptr_t)b->addr)[1], ((unsigned long long *)(uintptr_t)b->addr)[2],
                ((unsigned long long *)(uintptr_t)b->addr)[3], ((unsigned long long *)(uintptr_t)b->addr)[4]);
        pthread_mutex_lock(&a->lock);
        // AudioOutBuffer {next, samples, capacity, size, offset}
        uint64_t data = b && b->size >= 0x28 ? ((uint64_t *)(uintptr_t)b->addr)[1] + ((uint64_t *)(uintptr_t)b->addr)[4] : 0;
        if (a->queued < 64) {
            a->tags[a->queued] = tag;
            a->sizes[a->queued] = size ? size : 4096;
            a->datas[a->queued] = size ? data : 0;
            a->queued++;
        }
        pthread_mutex_unlock(&a->lock);
        break;
    }
    case 4: resp->copy_handles[resp->ncopy++] = a->ev_r; break;  // RegisterBufferEvent
    case 5: case 8: {  // GetReleasedAudioOutBuffers -> tags
        IpcBuf *b = out_buf(req, 0);
        pthread_mutex_lock(&a->lock);
        int n = a->released_n;
        int max = b ? (int)(b->size / 8) : 0;
        if (n > max) n = max;
        if (b && b->size) memset((void *)(uintptr_t)b->addr, 0, b->size);  // SDK reads entry 0 even when n == 0
        for (int i = 0; i < n; i++) ((uint64_t *)(uintptr_t)b->addr)[i] = a->released[i];
        if (getenv("LARECOMP_AUDIO_LOG") && n) LOG("[audout] released %d (first %llx)\n", n, (unsigned long long)a->released[0]);
        memmove(a->released, a->released + n, (a->released_n - n) * 8);
        a->released_n -= n;
        pthread_mutex_unlock(&a->lock);
        OUT(uint32_t, 0) = (uint32_t)n;
        resp_size(resp, 4);
        break;
    }
    case 6: OUT(uint8_t, 0) = 0; resp_size(resp, 1); break;
    case 9: OUT(uint32_t, 0) = (uint32_t)a->queued; resp_size(resp, 4); break;
    case 10: OUT(uint64_t, 0) = a->played; resp_size(resp, 8); break;
    case 11: OUT(uint8_t, 0) = 1; resp_size(resp, 1); break;
    case 12: break;
    case 13: OUT(float, 0) = 1.0f; resp_size(resp, 4); break;
    default: LOG("[audout] IAudioOut cmd %u (ok)\n", req->cmd);
    }
}

SERVICE("audout:u", audout_u) {
    (void)s;
    switch (req->cmd) {
    case 0: case 2: {  // ListAudioOuts
        IpcBuf *b = out_buf(req, 0);
        if (b && b->size >= 0x100) strcpy((char *)(uintptr_t)b->addr, "DeviceOut");
        OUT(uint32_t, 0) = 1;
        resp_size(resp, 4);
        break;
    }
    case 1: case 3: {  // OpenAudioOut(rate, channels, aruid, name) -> rate, channels, format, state + IAudioOut
        AudioOut *a = calloc(1, sizeof *a);
        a->rate = IN(uint32_t, 0) ? IN(uint32_t, 0) : 48000;
        a->channels = IN(uint16_t, 4) ? IN(uint16_t, 4) : 2;
        if (a->channels != 1 && a->channels != 2 && a->channels != 6) a->channels = 2;
        a->state = 1;
        pthread_mutex_init(&a->lock, NULL);
        a->event = kernel_create_event_pair(&a->ev_w, &a->ev_r);
        if (getenv("LARECOMP_AUDOUT_WAV")) a->wav = fopen(getenv("LARECOMP_AUDOUT_WAV"), "wb");
        if (!(getenv("LARECOMP_NO_AUDIO") && strcmp(getenv("LARECOMP_NO_AUDIO"), "0"))) {
#ifdef __ANDROID__
            pthread_mutex_lock(&g_audio_sdl_lock);
#endif
            if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                SDL_AudioSpec spec = {SDL_AUDIO_S16, (int)a->channels, (int)a->rate};
                a->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
                if (a->stream) {
                    if (getenv("LARECOMP_AUDIO_GAIN")) SDL_SetAudioStreamGain(a->stream, (float)atof(getenv("LARECOMP_AUDIO_GAIN")));
                    SDL_ResumeAudioStreamDevice(a->stream);
                }
            }
#ifdef __ANDROID__
            pthread_mutex_unlock(&g_audio_sdl_lock);
#endif
        }
        pthread_create(&a->thread, NULL, audout_thread, a);
        audio_track(NULL, a);
        IpcBuf *b = out_buf(req, 0);
        if (b && b->size) strncpy((char *)(uintptr_t)b->addr, "DeviceOut", b->size);
        OUT(uint32_t, 0) = a->rate;
        OUT(uint32_t, 4) = a->channels;
        OUT(uint32_t, 8) = 2;  // PCM16
        OUT(uint32_t, 12) = 1; // stopped
        resp_size(resp, 16);
        Service *svc = service_new("IAudioOut", audio_out, a);
        svc->on_close = audout_close;
        ipc_return_object(resp, svc);
        LOG("[audout] opened %u Hz, %u ch\n", a->rate, a->channels);
        break;
    }
    default: LOG("[audout] cmd %u (ok)\n", req->cmd);
    }
}
