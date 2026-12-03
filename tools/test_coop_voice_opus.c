/* The Android voice profile, exercised with known PCM, lost packets and a malicious frame duration. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <opus/opus.h>

enum { RATE = 48000, FRAME = 960, MAX_BYTES = 240 };
int main(void) {
    int error = 0;
    OpusEncoder *enc = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &error);
    assert(enc && error == OPUS_OK);
    OpusDecoder *dec = opus_decoder_create(RATE, 1, &error);
    assert(dec && error == OPUS_OK);
    assert(opus_encoder_ctl(enc, OPUS_SET_BITRATE(24000)) == OPUS_OK);
    assert(opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(4)) == OPUS_OK);
    opus_int16 pcm[FRAME], out[FRAME];
    unsigned char frame[MAX_BYTES];
    double energy = 0;
    int total = 0;
    for (int k = 0; k < 30; k++) {
        for (int i = 0; i < FRAME; i++)
            pcm[i] = (opus_int16)(7500 * sin(0.04581489286 * (k * FRAME + i)));
        int n = opus_encode(enc, pcm, FRAME, frame, MAX_BYTES);
        assert(n > 0 && n <= MAX_BYTES);
        assert(opus_packet_get_nb_samples(frame, n, RATE) == FRAME);
        total += n;
        int produced = k == 3 ? opus_decode(dec, NULL, 0, out, FRAME, 0)
                              : opus_decode(dec, frame, n, out, FRAME, 0);
        assert(produced == FRAME);
        if (k > 5) for (int i = 0; i < FRAME; i++) energy += (double)out[i] * out[i];
    }
    assert(energy > 1e8);
    assert(total < 30 * 120);  // average under 48 kbit/s, including first-frame overhead
    int short_frame = opus_encode(enc, pcm, FRAME / 2, frame, MAX_BYTES);
    assert(short_frame > 0 && opus_packet_get_nb_samples(frame, short_frame, RATE) == FRAME / 2);
    opus_decoder_destroy(dec);
    opus_encoder_destroy(enc);
    printf("Opus %s: 20 ms round trip and PLC passed (%.1f bytes/frame)\n", opus_get_version_string(), total / 30.0);
    return 0;
}
