package com.botwrecompandroid;

import android.Manifest;
import android.app.AlertDialog;
import android.content.pm.PackageManager;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioRecordingConfiguration;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.media.audiofx.NoiseSuppressor;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.util.Arrays;
import java.util.List;

// Local microphone diagnostics. UI owns the dialog and the recorded sample. Each worker owns its
// Android audio device and has a generation so a cancelled operation cannot publish stale results.
final class CoopVoiceTest {
    static final int MICROPHONE_REQUEST = 0x564f;
    private static final int RATE = 48000;
    private static final int FRAME = RATE / 50;
    private static final int LIMIT = RATE * 3;

    private final BOTWRecompAndroidActivity activity;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final AudioManager audio;
    private AlertDialog dialog;
    private Button hold, play;
    private TextView status;
    private ProgressBar level;
    private short[] sample;
    private int sampleLength;
    private volatile long generation;
    private volatile boolean held;
    private boolean busy, workerActive;
    private int pointer = -1;

    private final AudioDeviceCallback devices = new AudioDeviceCallback() {
        @Override public void onAudioDevicesAdded(AudioDeviceInfo[] added) {
            routeChanged();
        }

        @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) {
            routeChanged();
        }
    };

    private void routeChanged() {
        if (dialog != null && (busy || sample != null)) cancel(R.string.coop_voice_route_changed);
    }

    CoopVoiceTest(BOTWRecompAndroidActivity activity) {
        this.activity = activity;
        this.audio = activity.getSystemService(AudioManager.class);
    }

    void show() {
        if (dialog != null || activity.isFinishing() || activity.isDestroyed()) return;
        LinearLayout panel = new LinearLayout(activity) {
            @Override public void onWindowFocusChanged(boolean focused) {
                super.onWindowFocusChanged(focused);
                if (!focused) interrupt();
            }
        };
        panel.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(24 * activity.getResources().getDisplayMetrics().density);
        panel.setPadding(padding, 0, padding, padding);

        status = new TextView(activity);
        status.setText(R.string.coop_voice_test_description);
        panel.addView(status);
        level = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        level.setMax(100);
        panel.addView(level);
        hold = new Button(activity);
        hold.setText(R.string.coop_voice_hold);
        hold.setEnabled(!workerActive);
        hold.setOnClickListener(view -> {
            if (!hasPermission()) requestPermission();
            else status.setText(R.string.coop_voice_hold_hint);
        });
        hold.setOnTouchListener((view, event) -> onHold(event));
        panel.addView(hold);
        play = new Button(activity);
        play.setText(R.string.coop_voice_play);
        play.setEnabled(false);
        play.setOnClickListener(view -> playSample());
        panel.addView(play);

        AlertDialog opened = new AlertDialog.Builder(activity)
                .setTitle(R.string.coop_voice_test_title)
                .setView(panel)
                .setNegativeButton(android.R.string.cancel, null)
                .create();
        dialog = opened;
        opened.setOnDismissListener(ignored -> {
            if (dialog != opened) return;
            cancel(0);
            if (audio != null) audio.unregisterAudioDeviceCallback(devices);
            dialog = null;
        });
        opened.show();
        if (audio != null) audio.registerAudioDeviceCallback(devices, ui);
    }

    private boolean hasPermission() {
        return activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    private void requestPermission() {
        status.setText(R.string.coop_voice_permission_reason);
        activity.requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, MICROPHONE_REQUEST);
    }

    void permissionResult() {
        if (dialog != null)
            status.setText(hasPermission() ? R.string.coop_voice_hold_hint : R.string.coop_voice_permission_denied);
    }

    void interrupt() {
        if (dialog != null && busy) cancel(R.string.coop_voice_interrupted);
    }

    void close() {
        if (dialog != null) {
            cancel(0);
            dialog.dismiss();
        }
    }

    private boolean onHold(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN && !busy && !workerActive) {
            if (!hasPermission()) {
                hold.performClick();
                return true;
            }
            pointer = event.getPointerId(0);
            beginRecording();
        } else if ((action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP)
                && event.getPointerId(event.getActionIndex()) == pointer) {
            held = false;
            pointer = -1;
        } else if (action == MotionEvent.ACTION_CANCEL) {
            if (held) cancel(R.string.coop_voice_interrupted);
        } else if (action == MotionEvent.ACTION_MOVE && held) {
            int index = event.findPointerIndex(pointer);
            if (index < 0 || event.getX(index) < 0 || event.getY(index) < 0
                    || event.getX(index) >= hold.getWidth() || event.getY(index) >= hold.getHeight())
                cancel(R.string.coop_voice_interrupted);
        }
        return true;
    }

    private void clearSample() {
        if (sample != null) Arrays.fill(sample, (short) 0);
        sample = null;
        sampleLength = 0;
    }

    private void cancel(int message) {
        generation++;
        held = false;
        pointer = -1;
        busy = false;
        clearSample();
        if (dialog != null) {
            hold.setEnabled(!workerActive);
            play.setEnabled(false);
            level.setProgress(0);
            if (message != 0) status.setText(message);
        }
    }

    private void beginRecording() {
        clearSample();
        play.setEnabled(false);
        busy = workerActive = true;
        held = true;
        long token = ++generation;
        status.setText(R.string.coop_voice_opening_mic);
        new Thread(() -> record(token), "CoopVoiceMic").start();
    }

    private void record(long token) {
        short[] data = new short[LIMIT];
        int length = 0;
        int result = R.string.coop_voice_empty;
        AudioRecord input = null;
        NoiseSuppressor suppressor = null;
        AudioManager.AudioRecordingCallback callback = new AudioManager.AudioRecordingCallback() {
            @Override public void onRecordingConfigChanged(List<AudioRecordingConfiguration> configs) {
                for (AudioRecordingConfiguration config : configs)
                    if (generation == token && config.isClientSilenced()) {
                        cancel(R.string.coop_voice_mic_silenced);
                        break;
                    }
            }
        };
        try {
            if (generation != token || !held) return;
            int minimum = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
            if (minimum <= 0) throw new IllegalStateException();
            input = new AudioRecord.Builder()
                    .setAudioSource(MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                            .setChannelMask(AudioFormat.CHANNEL_IN_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                    .setBufferSizeInBytes(Math.max(minimum, FRAME * 4)).build();
            if (generation != token || !held) return;
            suppressor = CoopVoiceAudio.enableNoiseSuppression(input);
            input.registerAudioRecordingCallback(ui::post, callback);
            input.startRecording();
            if (input.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) throw new IllegalStateException();
            ui.post(() -> {
                if (dialog != null && generation == token && held) status.setText(R.string.coop_voice_recording);
            });
            long deadline = SystemClock.elapsedRealtime() + 3300;
            long nextMeter = 0;
            while (generation == token && held && length < LIMIT && SystemClock.elapsedRealtime() < deadline) {
                int count = input.read(data, length, Math.min(FRAME, LIMIT - length), AudioRecord.READ_NON_BLOCKING);
                if (count < 0) throw new IllegalStateException();
                if (count == 0) {
                    SystemClock.sleep(5);
                    continue;
                }
                long now = SystemClock.elapsedRealtime();
                if (now >= nextMeter) {
                    int peak = 0;
                    for (int i = length; i < length + count; i++) peak = Math.max(peak, Math.abs((int) data[i]));
                    int meter = peak * 100 / 32768;
                    nextMeter = now + 60;
                    ui.post(() -> {
                        if (dialog != null && generation == token && held) level.setProgress(meter);
                    });
                }
                length += count;
            }
            if (length >= FRAME) result = R.string.coop_voice_ready;
        } catch (RuntimeException failure) {
            result = R.string.coop_voice_capture_failed;
        } finally {
            CoopVoiceAudio.releaseNoiseSuppression(suppressor);
            if (input != null) {
                try { input.unregisterAudioRecordingCallback(callback); } catch (RuntimeException ignored) {}
                try {
                    if (input.getRecordingState() == AudioRecord.RECORDSTATE_RECORDING) input.stop();
                } catch (RuntimeException ignored) {
                    // A disconnected or revoked input still needs releasing.
                } finally {
                    input.release();
                }
            }
            int finalResult = result;
            int count = length;
            ui.post(() -> finishRecording(token, data, count, finalResult));
        }
    }

    private void finishRecording(long token, short[] data, int length, int result) {
        workerFinished();
        if (dialog == null || token != generation || result != R.string.coop_voice_ready)
            Arrays.fill(data, (short) 0);
        if (dialog == null || token != generation) return;
        busy = held = false;
        pointer = -1;
        level.setProgress(0);
        if (result == R.string.coop_voice_ready) {
            sample = data;
            sampleLength = length;
            play.setEnabled(true);
        }
        status.setText(result);
    }

    private void workerFinished() {
        workerActive = false;
        if (dialog != null) hold.setEnabled(true);
    }

    private void playSample() {
        if (sample == null || workerActive) return;
        short[] clip = Arrays.copyOf(sample, sampleLength);
        busy = workerActive = true;
        hold.setEnabled(false);
        play.setEnabled(false);
        status.setText(R.string.coop_voice_playing);
        long token = ++generation;
        new Thread(() -> play(token, clip), "CoopVoiceSpeaker").start();
    }

    private void play(long token, short[] clip) {
        AudioTrack output = null;
        int result = R.string.coop_voice_ready;
        try {
            if (token != generation) return;
            output = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                            .setAllowedCapturePolicy(AudioAttributes.ALLOW_CAPTURE_BY_NONE).build())
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                    .setTransferMode(AudioTrack.MODE_STATIC).setBufferSizeInBytes(clip.length * 2).build();
            if (output.write(clip, 0, clip.length) != clip.length) throw new IllegalStateException();
            if (token != generation) return;
            output.play();
            long end = SystemClock.elapsedRealtime() + 500 + (clip.length * 1000L / RATE);
            while (generation == token && output.getPlaybackHeadPosition() < clip.length
                    && SystemClock.elapsedRealtime() < end) SystemClock.sleep(10);
        } catch (RuntimeException failure) {
            result = R.string.coop_voice_playback_failed;
        } finally {
            try {
                if (output != null) output.release();
            } finally {
                Arrays.fill(clip, (short) 0);
            }
            int finalResult = result;
            ui.post(() -> {
                workerFinished();
                if (dialog == null || generation != token) return;
                busy = false;
                play.setEnabled(sample != null);
                status.setText(finalResult);
            });
        }
    }
}
