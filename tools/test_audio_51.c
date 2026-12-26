#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../runtime/services/audio_51.h"

int main(void) {
    // 1. Channel map parser validation and permutation safety.
    uint8_t map[AUDIO_51_CHANNELS];
    assert(audio_51_parse_map("0,1,2,3,4,5", map));
    for (int i = 0; i < 6; i++) assert(map[i] == (uint8_t)i);

    assert(audio_51_parse_map(" 1, 0, 2, 3, 5, 4 ", map));
    assert(map[0] == 1 && map[1] == 0 && map[4] == 5 && map[5] == 4);

    assert(!audio_51_parse_map("0,1,2,3,4,4", map));  // duplicate
    for (int i = 0; i < 6; i++) assert(map[i] == (uint8_t)i);

    assert(!audio_51_parse_map("0,1,2,3,4,6", map));  // out of range
    assert(!audio_51_parse_map("0,1,2", map));        // short
    assert(!audio_51_parse_map("0,1,2,3,4,5x", map)); // trailing junk
    assert(!audio_51_parse_map(NULL, map));

    // 2. Lock-free SPSC ring: write, read with gain, wraparound across AUDIO_51_RING_FRAMES, underflow & overflow.
    Audio51Ring *q = calloc(1, sizeof(*q));
    assert(q != NULL);
    audio_51_ring_init(q);
    assert(audio_51_ring_avail(q) == 0);
    assert(audio_51_ring_space(q) == AUDIO_51_RING_FRAMES);

    float in_blk[240 * AUDIO_51_CHANNELS];
    float out_blk[240 * AUDIO_51_CHANNELS];
    for (uint32_t iter = 0; iter < 150; iter++) {
        for (uint32_t f = 0; f < 240; f++) {
            for (int c = 0; c < AUDIO_51_CHANNELS; c++)
                in_blk[f * 6 + c] = (float)(iter * 1000u + f) + (float)c * 0.1f;
        }
        uint32_t w = audio_51_ring_write(q, in_blk, 240);
        assert(w == 240);
        assert(audio_51_ring_avail(q) == 240);
        uint32_t r = audio_51_ring_read_scaled(q, out_blk, 240, 0.5f);
        assert(r == 240);
        assert(audio_51_ring_avail(q) == 0);
        for (uint32_t f = 0; f < 240; f++) {
            for (int c = 0; c < AUDIO_51_CHANNELS; c++) {
                float want = in_blk[f * 6 + c] * 0.5f;
                assert(fabsf(out_blk[f * 6 + c] - want) < 1e-4f);
            }
        }
    }
    assert(atomic_load(&q->underflow_frames) == 0);
    assert(atomic_load(&q->overflow_frames) == 0);

    // Partial read + underflow zero-fill.
    for (uint32_t f = 0; f < 100; f++)
        for (int c = 0; c < 6; c++) in_blk[f * 6 + c] = 1.0f;
    assert(audio_51_ring_write(q, in_blk, 100) == 100);
    uint32_t rd = audio_51_ring_read_scaled(q, out_blk, 240, 0.25f);
    assert(rd == 100);
    assert(atomic_load(&q->underflow_frames) == 140);
    for (uint32_t f = 0; f < 100; f++) assert(fabsf(out_blk[f * 6 + 0] - 0.25f) < 1e-6f);
    for (uint32_t f = 100; f < 240; f++)
        for (int c = 0; c < 6; c++) assert(out_blk[f * 6 + c] == 0.0f);

    // Overflow tracking when full.
    float *big = calloc((AUDIO_51_RING_FRAMES + 64) * AUDIO_51_CHANNELS, sizeof(float));
    assert(big != NULL);
    assert(audio_51_ring_write(q, big, AUDIO_51_RING_FRAMES + 64) == AUDIO_51_RING_FRAMES);
    assert(atomic_load(&q->overflow_frames) == 64);
    free(big);
    free(q);

    // 3. Soft clip & permutation mix + RMS dBFS computation.
    uint8_t swap_fc_lfe[6] = {0, 1, 3, 2, 4, 5};
    float raw[6] = {16384.0f, 0.0f, 32768.0f * 2.0f, -16384.0f, NAN, 8192.0f};
    float mixed[6] = {0};
    audio_51_mix_sample(raw, swap_fc_lfe, mixed);
    assert(fabsf(mixed[0] - 0.5f) < 1e-5f);
    assert(fabsf(mixed[1]) < 1e-6f);
    assert(fabsf(mixed[2] - (-0.5f)) < 1e-5f);  // raw[3] mapped to ch[2]
    assert(mixed[3] > 0.9f && mixed[3] <= 1.0f); // soft clipped raw[2]
    assert(mixed[4] == 0.0f);                    // NaN -> silence
    assert(fabsf(mixed[5] - 0.25f) < 1e-5f);

    Audio51Diag diag;
    audio_51_diag_reset(&diag);
    float tone[1000 * 6];
    for (int i = 0; i < 1000; i++) {
        for (int c = 0; c < 6; c++) tone[i * 6 + c] = 0.0f;
        tone[i * 6 + 2] = 0.5f;  // DC/square RMS = 0.5 -> -6.02 dBFS on FC
    }
    audio_51_diag_accum(&diag, tone, 1000);
    assert(fabs(audio_51_diag_dbfs(&diag, 2) - (-6.0206)) < 0.05);
    assert(audio_51_diag_dbfs(&diag, 0) < -119.0);

    printf("test_audio_51: PASS\n");
    return 0;
}
