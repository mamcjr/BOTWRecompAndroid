package com.botwrecompandroid;

import android.media.AudioAttributes;
import android.media.AudioManager;
import android.media.AudioRecordingConfiguration;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.media.audiofx.NoiseSuppressor;
import android.util.Log;
import android.os.SystemClock;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.TreeMap;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.atomic.AtomicInteger;

final class CoopVoiceAudio {
    static final int RATE = 48000, FRAME = 960, MAX_ENCODED = 240, HEADER = 11;
    private static final long FRAME_MS = 20, MAX_AGE_MS = 200;
    private final CoopVoiceRoom room;
    private final ArrayBlockingQueue<Incoming> incoming = new ArrayBlockingQueue<>(32);
    private final AtomicInteger captureEpoch = new AtomicInteger();
    private final AtomicInteger listenEpoch = new AtomicInteger();
    private final AtomicInteger muted = new AtomicInteger();
    private final AtomicInteger discardSpeakers = new AtomicInteger();
    private final AtomicInteger stream = new AtomicInteger();
    private volatile Thread recorder, playback;
    private volatile boolean talking;
    private volatile float volume = 0.8f;

    CoopVoiceAudio(CoopVoiceRoom room) { this.room = room; }

    boolean talking() { return talking; }
    void volume(int percent) { volume = Math.max(0, Math.min(100, percent)) / 100f; }
    void mute(int source) { muted.getAndUpdate(mask -> mask ^ (1 << source)); }
    void resetMute() { muted.set(0); }
    void clearMutes(int mask) { muted.getAndUpdate(old -> old & ~mask); }
    void dropSpeaker(int source) {
        discardSpeakers.getAndUpdate(mask -> mask | 1 << source);
        incoming.removeIf(item -> item.frame[2] == source);
    }
    boolean muted(int source) { return (muted.get() & (1 << source)) != 0; }

    void enqueue(byte[] frame) {
        if (muted(frame[2]) || playback == null) return;
        Incoming item = new Incoming(frame, SystemClock.elapsedRealtime());
        if (!incoming.offer(item)) {
            incoming.poll();
            incoming.offer(item);
        }
    }

    synchronized void startCapture(boolean continuous) {
        if (recorder != null || !room.canTalk()) return;
        int epoch = captureEpoch.incrementAndGet();
        recorder = new Thread(() -> record(epoch, continuous), "CoopVoiceOpusCapture");
        recorder.start();
    }

    void stopCapture() {
        captureEpoch.incrementAndGet();
        talking = false;
    }

    void stopPlayback() {
        listenEpoch.incrementAndGet();
        incoming.clear();
    }

    synchronized void listen() {
        if (playback != null || !room.canListen()) return;
        int epoch = listenEpoch.incrementAndGet();
        playback = new Thread(() -> mix(epoch), "CoopVoiceOpusMixer");
        playback.start();
    }

    private AudioFormat format(int channels) {
        return new AudioFormat.Builder().setSampleRate(RATE).setChannelMask(channels)
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build();
    }

    static NoiseSuppressor enableNoiseSuppression(AudioRecord input) {
        NoiseSuppressor suppressor = null;
        try {
            if (NoiseSuppressor.isAvailable()) suppressor = NoiseSuppressor.create(input.getAudioSessionId());
            boolean enabled = suppressor != null && suppressor.getEnabled();
            if (!enabled && suppressor != null && suppressor.hasControl()) {
                suppressor.setEnabled(true);
                enabled = suppressor.getEnabled();
            }
            Log.i("BOTWCoopVoice", enabled ? "Android microphone noise suppression enabled"
                    : "Android microphone noise suppression unavailable");
            return suppressor;
        } catch (RuntimeException failure) {
            releaseNoiseSuppression(suppressor);
            Log.w("BOTWCoopVoice", "Android microphone noise suppression unavailable", failure);
            return null;
        }
    }

    static void releaseNoiseSuppression(NoiseSuppressor suppressor) {
        if (suppressor != null) {
            try { suppressor.release(); } catch (RuntimeException ignored) {}
        }
    }

    private void record(int epoch, boolean continuous) {
        AudioRecord input = null;
        NoiseSuppressor suppressor = null;
        long codec = 0;
        short[] pcm = new short[FRAME];
        byte[] encoded = new byte[MAX_ENCODED];
        AudioManager.AudioRecordingCallback callback = new AudioManager.AudioRecordingCallback() {
            @Override public void onRecordingConfigChanged(List<AudioRecordingConfiguration> configs) {
                for (AudioRecordingConfiguration config : configs) {
                    if (config.isClientSilenced() && captureEpoch.compareAndSet(epoch, epoch + 1)) {
                        talking = false;
                        room.audioError(true);
                        break;
                    }
                }
            }
        };
        try {
            codec = CoopVoiceRoom.nativeCodec(true);
            int minimum = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
            if (codec == 0 || minimum <= 0) throw new IllegalStateException();
            input = new AudioRecord.Builder().setAudioSource(MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                    .setAudioFormat(format(AudioFormat.CHANNEL_IN_MONO))
                    .setBufferSizeInBytes(Math.max(minimum, FRAME * 4)).build();
            if (captureEpoch.get() != epoch || !room.canTalk()) return;
            suppressor = enableNoiseSuppression(input);
            input.registerAudioRecordingCallback(Runnable::run, callback);
            input.startRecording();
            if (input.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) throw new IllegalStateException();
            talking = captureEpoch.get() == epoch;
            int generation = stream.incrementAndGet();
            int seq = 0, used = 0;
            long until = continuous ? Long.MAX_VALUE : SystemClock.elapsedRealtime() + 60000;
            while (captureEpoch.get() == epoch && room.canTalk() && SystemClock.elapsedRealtime() < until) {
                int n = input.read(pcm, used, FRAME - used, AudioRecord.READ_NON_BLOCKING);
                if (n < 0) throw new IllegalStateException();
                if (n == 0) {
                    SystemClock.sleep(5);
                    continue;
                }
                used += n;
                if (used < FRAME) continue;
                used = 0;
                int bytes = CoopVoiceRoom.nativeOpus(codec, pcm, encoded, encoded.length, true);
                if (bytes > 0 && captureEpoch.get() == epoch && room.canTalk()) {
                    byte[] packet = new byte[HEADER + bytes];
                    ByteBuffer.wrap(packet).put((byte)1).put((byte)1).put((byte)room.myId())
                            .putInt(generation).putInt(seq++).put(encoded, 0, bytes);
                    room.sendLocal(packet);
                }
            }
        } catch (RuntimeException error) {
            if (captureEpoch.get() == epoch) room.audioError(true);
        } finally {
            talking = false;
            releaseNoiseSuppression(suppressor);
            if (input != null) {
                try { input.unregisterAudioRecordingCallback(callback); } catch (RuntimeException ignored) {}
                try { input.stop(); } catch (RuntimeException ignored) {}
                input.release();
            }
            CoopVoiceRoom.nativeFreeCodec(codec, true);
            Arrays.fill(pcm, (short)0);
            recorder = null;
        }
    }

    private static final class Incoming {
        final byte[] frame;
        final long at;
        Incoming(byte[] frame, long at) { this.frame = frame; this.at = at; }
    }

    private static final class Speaker {
        final TreeMap<Integer, byte[]> queued = new TreeMap<>();
        final short[] pcm = new short[FRAME];
        long codec, firstAt, lastAt;
        int generation, next = -1, losses;

        void reset(int gen, long now) {
            CoopVoiceRoom.nativeFreeCodec(codec, false);
            codec = 0;
            generation = gen;
            losses = 0;
            next = -1;
            firstAt = now;
            queued.clear();
        }

        void add(Incoming item) {
            ByteBuffer header = ByteBuffer.wrap(item.frame);
            int gen = header.getInt(3), seq = header.getInt(7);
            if (seq < 0 || (gen != generation && lastAt != 0 && gen < generation
                    && item.at - lastAt < MAX_AGE_MS)) return;
            if (lastAt == 0 || gen != generation || item.at - lastAt > MAX_AGE_MS)
                reset(gen, item.at);
            if (next >= 0 && seq < next) return;
            if (queued.size() >= 8) return;
            queued.putIfAbsent(seq, Arrays.copyOfRange(item.frame, HEADER, item.frame.length));
            lastAt = item.at;
        }

        int decode(long now) {
            if (lastAt == 0 || now - lastAt > MAX_AGE_MS) {
                if (lastAt != 0) reset(0, now);
                lastAt = 0;
                return 0;
            }
            if (now - firstAt < FRAME_MS * 3) return 0;
            if (next < 0 && !queued.isEmpty()) next = queued.firstKey();
            if (next < 0) return 0;
            byte[] frame = queued.remove(next);
            if (frame == null && queued.isEmpty()) return 0;
            if (frame == null && ++losses > 3) {
                next = queued.firstKey();
                return 0;
            }
            next++;
            if (frame != null) losses = 0;
            if (codec == 0) codec = CoopVoiceRoom.nativeCodec(false);
            return codec == 0 ? 0 : CoopVoiceRoom.nativeOpus(codec, pcm, frame, frame == null ? 0 : frame.length, false);
        }
    }

    private void mix(int epoch) {
        Speaker[] speakers = {new Speaker(), new Speaker(), new Speaker(), new Speaker()};
        short[] out = new short[FRAME];
        int[] sum = new int[FRAME];
        AudioTrack track = null;
        try {
            int minimum = AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT);
            if (minimum <= 0) throw new IllegalStateException();
            track = new AudioTrack.Builder().setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                            .setAllowedCapturePolicy(AudioAttributes.ALLOW_CAPTURE_BY_NONE).build())
                    .setAudioFormat(format(AudioFormat.CHANNEL_OUT_MONO))
                    .setTransferMode(AudioTrack.MODE_STREAM).setBufferSizeInBytes(Math.max(minimum, FRAME * 6)).build();
            if (listenEpoch.get() != epoch || !room.canListen()) return;
            track.play();
            long deadline = SystemClock.elapsedRealtime();
            while (listenEpoch.get() == epoch && room.canListen()) {
                long now = SystemClock.elapsedRealtime();
                int discard = discardSpeakers.getAndSet(0);
                for (int i = 0; i < speakers.length; i++) if ((discard & (1 << i)) != 0) {
                    speakers[i].reset(0, now);
                    speakers[i].lastAt = 0;
                }
                Incoming item;
                for (int i = 0; i < 32 && (item = incoming.poll()) != null; i++) {
                    int source = item.frame[2];
                    if (!muted(source) && now - item.at <= MAX_AGE_MS) speakers[source].add(item);
                }
                Arrays.fill(sum, 0);
                for (int source = 0; source < speakers.length; source++) {
                    Speaker speaker = speakers[source];
                    if (muted(source)) {
                        if (speaker.lastAt != 0) {
                            speaker.reset(0, now);
                            speaker.lastAt = 0;
                        }
                        continue;
                    }
                    if (speaker.decode(now) == FRAME)
                        for (int i = 0; i < FRAME; i++) sum[i] += speaker.pcm[i];
                }
                int peak = 1;
                for (int value : sum) peak = Math.max(peak, Math.abs(value));
                float gain = Math.min(volume, 32767f / peak);
                for (int i = 0; i < FRAME; i++) out[i] = (short)(sum[i] * gain);
                if (listenEpoch.get() != epoch) break;
                if (track.write(out, 0, FRAME, AudioTrack.WRITE_NON_BLOCKING) < 0) throw new IllegalStateException();
                deadline += FRAME_MS;
                long delay = deadline - SystemClock.elapsedRealtime();
                if (delay > 0) SystemClock.sleep(delay);
                else if (delay < -FRAME_MS) deadline = SystemClock.elapsedRealtime();
            }
        } catch (RuntimeException error) {
            if (listenEpoch.get() == epoch) room.audioError(false);
        } finally {
            if (track != null) {
                try { track.pause(); track.flush(); } catch (RuntimeException ignored) {}
                track.release();
            }
            Arrays.fill(out, (short)0);
            Arrays.fill(sum, 0);
            for (Speaker speaker : speakers) {
                speaker.reset(0, 0);
                Arrays.fill(speaker.pcm, (short)0);
            }
            incoming.clear();
            playback = null;
        }
    }
}
