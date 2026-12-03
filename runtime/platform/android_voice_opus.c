#include <jni.h>
#include <stdint.h>
#include <opus/opus.h>

#define VOICE_SAMPLES 960
#define VOICE_ENCODED 240

JNIEXPORT jlong JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeCodec(
        JNIEnv *env, jclass cls, jboolean encoder) {
    (void)env; (void)cls;
    int error;
    if (!encoder) return (jlong)(intptr_t)opus_decoder_create(48000, 1, &error);
    OpusEncoder *e = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &error);
    if (e && (opus_encoder_ctl(e, OPUS_SET_BITRATE(24000)) != OPUS_OK ||
              opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(4)) != OPUS_OK)) {
        opus_encoder_destroy(e);
        return 0;
    }
    return (jlong)(intptr_t)e;
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeFreeCodec(
        JNIEnv *env, jclass cls, jlong ptr, jboolean encoder) {
    (void)env; (void)cls;
    if (!ptr) return;
    if (encoder) opus_encoder_destroy((OpusEncoder *)(intptr_t)ptr);
    else opus_decoder_destroy((OpusDecoder *)(intptr_t)ptr);
}

JNIEXPORT jint JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeOpus(
        JNIEnv *env, jclass cls, jlong ptr, jshortArray pcm, jbyteArray encoded, jint len, jboolean encoder) {
    (void)cls;
    if (!ptr || !pcm || (*env)->GetArrayLength(env, pcm) < VOICE_SAMPLES ||
        len < 0 || len > VOICE_ENCODED || (len && !encoded) ||
        (encoded && (*env)->GetArrayLength(env, encoded) < len)) return -1;
    opus_int16 samples[VOICE_SAMPLES];
    unsigned char bytes[VOICE_ENCODED];
    if (encoder) {
        if (!encoded || len < 1) return -1;
        (*env)->GetShortArrayRegion(env, pcm, 0, VOICE_SAMPLES, samples);
        int n = opus_encode((OpusEncoder *)(intptr_t)ptr, samples, VOICE_SAMPLES, bytes, len);
        if (n > 0) (*env)->SetByteArrayRegion(env, encoded, 0, n, (const jbyte *)bytes);
        return n;
    }
    if (len) {
        (*env)->GetByteArrayRegion(env, encoded, 0, len, (jbyte *)bytes);
        if (opus_packet_get_nb_samples(bytes, len, 48000) != VOICE_SAMPLES) return -1;
    }
    int n = opus_decode((OpusDecoder *)(intptr_t)ptr, len ? bytes : NULL, len, samples, VOICE_SAMPLES, 0);
    if (n > 0) (*env)->SetShortArrayRegion(env, pcm, 0, n, samples);
    return n;
}
