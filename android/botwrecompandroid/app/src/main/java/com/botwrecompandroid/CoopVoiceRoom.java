package com.botwrecompandroid;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.Toast;

import java.io.IOException;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLongArray;
import java.util.concurrent.atomic.AtomicReferenceArray;

import org.bouncycastle.tls.DTLSTransport;
import org.bouncycastle.tls.DatagramTransport;
import org.bouncycastle.tls.TlsFatalAlert;
import org.bouncycastle.tls.TlsFatalAlertReceived;

final class CoopVoiceRoom {
    static final int MICROPHONE_REQUEST = 0x5652;
    static final int STATE = 0, AUTO = 1, MICROPHONE = 2, LISTEN = 3, ROOM = 4, ROOM_MUTE = 5, VOLUME = 6;
    private static final String TAG = "BOTWCoopVoice";
    private static final int SLOTS = 4, MTU = CoopVoicePairing.MTU;
    private static final byte[] GOODBYE = {1, 2};
    private final BOTWRecompAndroidActivity activity;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final SecureRandom random = new SecureRandom();
    private final AtomicReferenceArray<Link> links = new AtomicReferenceArray<>(SLOTS);
    private final AtomicLongArray heard = new AtomicLongArray(SLOTS);
    private final AtomicInteger roomMutes = new AtomicInteger();
    private final long[] retryAt = new long[SLOTS];
    private final CoopVoiceAudio audio = new CoopVoiceAudio(this);
    private final AudioManager manager;
    private volatile int playerId = -1;
    private volatile boolean foreground, audioFailed, localVoice, micEnabled, mutedByHost;
    private volatile boolean autoVoice, roomVoice = true, keyed;
    private volatile int voiceVolume;
    // The guest receives this roster over its authenticated connection to the host.
    private volatile int voiceRoster;
    private long localSession;
    private int lastMembers;
    private Button overlay;

    static native long[] nativeLobby();
    static native byte[] nativeRoomCode(long session);
    static native boolean nativeOpen(int id, long local, long remote, long token);
    static native void nativeClose(int id, long token);
    static native int nativePacket(int id, long token, byte[] packet, int offset, int len, boolean send);
    static native long nativeCodec(boolean encoder);
    static native void nativeFreeCodec(long handle, boolean encoder);
    static native int nativeOpus(long handle, short[] pcm, byte[] encoded, int len, boolean encoder);

    private final AudioDeviceCallback routes = new AudioDeviceCallback() {
        @Override public void onAudioDevicesAdded(AudioDeviceInfo[] added) { cancelTalking(); }
        @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) { cancelTalking(); }
    };

    CoopVoiceRoom(BOTWRecompAndroidActivity activity) {
        this.activity = activity;
        manager = activity.getSystemService(AudioManager.class);
        autoVoice = activity.getPreferences(Context.MODE_PRIVATE).getBoolean("coopVoiceAuto", false);
        voiceVolume = activity.getPreferences(Context.MODE_PRIVATE).getInt("coopVoiceVolume", 80);
        audio.volume(voiceVolume);
        if (manager != null) manager.registerAudioDeviceCallback(routes, ui);
    }

    int myId() { return playerId; }
    boolean canListen() { return foreground && localVoice && !audioFailed && anyReady(); }
    boolean canTalk() {
        return micEnabled && localVoice && !mutedByHost && foreground && anyReady()
                && activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    private int hostedVoiceRoster() {
        int roster = 0;
        for (int i = 1; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.ready) {
                roster |= 1 << i;
                if (link.micArmed && (roomMutes.get() & (1 << i)) == 0) roster |= 1 << (SLOTS + i);
            }
        }
        return roster;
    }

    private boolean anyReady() {
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.ready) return true;
        }
        return false;
    }

    void foreground(boolean enabled) {
        foreground = enabled;
        ui.removeCallbacks(poll);
        if (enabled) ui.post(poll);
        else {
            cancelTalking();
            audio.stopPlayback();
        }
        updateOverlay();
    }

    void cancelTalking() {
        audio.stopCapture();
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null) link.out.removeIf(frame -> frame.local);
        }
    }

    void permissionResult() {
        if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            micEnabled = false;
            Toast.makeText(activity, R.string.coop_voice_permission_denied, Toast.LENGTH_SHORT).show();
        }
        updateOverlay();
    }

    void audioError(boolean capture) {
        if (!capture) audioFailed = true;
        ui.post(() -> Toast.makeText(activity, capture ? R.string.coop_voice_capture_failed
                : R.string.coop_voice_playback_failed, Toast.LENGTH_SHORT).show());
    }

    private void closePeer(int id, boolean graceful) {
        Link old = links.getAndSet(id, null);
        if (old != null) {
            if (graceful) old.depart();
            else old.stop();
        }
        heard.set(id, 0);
        audio.dropSpeaker(id);
    }

    private void disconnect(boolean graceful) {
        cancelTalking();
        audio.stopPlayback();
        audio.resetMute();
        roomMutes.set(0);
        mutedByHost = false;
        voiceRoster = 0;
        for (int i = 0; i < SLOTS; i++) closePeer(i, graceful);
        Arrays.fill(retryAt, 0);
    }

    void close() {
        foreground(false);
        disconnect(false);
        if (manager != null) manager.unregisterAudioDeviceCallback(routes);
    }

    private int dp(int n) { return Math.round(n * activity.getResources().getDisplayMetrics().density); }

    private void updateOverlay() {
        boolean visible = foreground && micEnabled && localVoice && !mutedByHost && anyReady();
        if (visible && overlay == null) {
            View root = activity.findViewById(android.R.id.content);
            if (root instanceof FrameLayout) {
                FrameLayout container = (FrameLayout)root;
                overlay = new Button(activity);
                overlay.setContentDescription(activity.getString(R.string.coop_voice_room_ptt));
                overlay.setAlpha(.83f);
                FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(dp(66), dp(52), Gravity.START | Gravity.CENTER_VERTICAL);
                params.setMarginStart(dp(12));
                container.addView(overlay, params);
                overlay.setOnTouchListener((view, event) -> {
                    switch (event.getActionMasked()) {
                        case MotionEvent.ACTION_DOWN:
                            if (canTalk()) audio.startCapture();
                            else if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
                                activity.requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, MICROPHONE_REQUEST);
                            break;
                        case MotionEvent.ACTION_MOVE:
                            if (event.getX() < 0 || event.getX() >= view.getWidth()
                                    || event.getY() < 0 || event.getY() >= view.getHeight()) cancelTalking();
                            break;
                        case MotionEvent.ACTION_UP:
                        case MotionEvent.ACTION_POINTER_UP:
                        case MotionEvent.ACTION_CANCEL:
                            cancelTalking();
                            break;
                        default: break;
                    }
                    return true;
                });
            }
        }
        if (overlay != null) {
            overlay.setText(audio.talking() ? R.string.coop_voice_overlay_live : R.string.coop_voice_overlay_ptt);
            overlay.setVisibility(visible ? View.VISIBLE : View.GONE);
        }
    }

    private final Runnable poll = new Runnable() {
        @Override public void run() {
            refresh();
            if (foreground) ui.postDelayed(this, 250);
        }
    };

    private void refresh() {
        long[] lobby = nativeLobby();
        if (lobby == null) return;
        if (localSession != lobby[0] || playerId != (int)lobby[1]) {
            disconnect(false);
            localSession = lobby[0];
            playerId = (int)lobby[1];
            roomVoice = true;
            localVoice = autoVoice;
            micEnabled = false;
            audioFailed = false;
            byte[] code = nativeRoomCode(localSession);
            keyed = code != null;
            if (code != null) Arrays.fill(code, (byte)0);
        }
        int members = (int)lobby[SLOTS + 2];
        int changed = members ^ lastMembers;
        lastMembers = members;
        if (changed != 0) {
            roomMutes.getAndUpdate(mask -> mask & ~changed);
            audio.clearMutes(changed);
        }
        long now = SystemClock.elapsedRealtime();
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.remote != lobby[i + 2]) {
                closePeer(i, false);
                final int bit = 1 << i;
                roomMutes.getAndUpdate(mask -> mask & ~bit);
                audio.clearMutes(bit);
                retryAt[i] = 0;
                link = null;
            }
            if (link == null && keyed && lobby[i + 2] != 0 && roomVoice && now >= retryAt[i]) {
                byte[] code = nativeRoomCode(localSession);
                if (code != null && !open(i, lobby, code)) Arrays.fill(code, (byte)0);
                // A participant without voice support can stay in the game without a busy retry loop.
                retryAt[i] = now + 15000;
            }
        }
        if (canListen()) audio.listen();
        updateOverlay();
    }

    private boolean open(int id, long[] lobby, byte[] code) {
        long token;
        do { token = random.nextLong(); } while (token == 0);
        if (!nativeOpen(id, lobby[0], lobby[id + 2], token)) return false;
        Link link = new Link(id, lobby[0], lobby[id + 2], token, code, lobby[1] == 0);
        links.set(id, link);
        new Thread(link::run, "CoopVoiceDTLS-" + id).start();
        return true;
    }

    int command(int action, int id, int value) {
        if (action == STATE) {
            if (id < 0) return (autoVoice ? 1 : 0) | (roomVoice ? 2 : 0)
                    | (keyed ? 4 : 0) | (playerId == 0 ? 8 : 0) | (voiceVolume << 8);
            if (id >= SLOTS) return 0;
            Link link = links.get(id);
            boolean self = id == playerId;
            int roster = voiceRoster;
            boolean ready = link != null && link.ready || (roster & (1 << id)) != 0;
            boolean mic = link != null ? link.ready && link.micArmed : (roster & (1 << (SLOTS + id))) != 0;
            return ((self ? anyReady() : ready) ? 1 : 0)
                    | ((self ? micEnabled : mic) ? 2 : 0)
                    | ((self ? !localVoice : audio.muted(id)) ? 4 : 0)
                    | ((self ? mutedByHost : (roomMutes.get() & 1 << id) != 0) ? 8 : 0)
                    | ((self ? audio.talking() : SystemClock.elapsedRealtime() - heard.get(id) < 400) ? 16 : 0);
        }
        ui.post(() -> change(action, id, value));
        return 0;
    }

    private void change(int action, int id, int value) {
        switch (action) {
            case AUTO:
                autoVoice = value != 0;
                activity.getPreferences(Context.MODE_PRIVATE).edit().putBoolean("coopVoiceAuto", autoVoice).apply();
                return;
            case VOLUME:
                voiceVolume = value;
                audio.volume(value);
                activity.getPreferences(Context.MODE_PRIVATE).edit().putInt("coopVoiceVolume", value).apply();
                return;
            case MICROPHONE:
                if (id != playerId || mutedByHost || !keyed) return;
                micEnabled = !micEnabled;
                if (micEnabled) localVoice = true;
                else cancelTalking();
                break;
            case LISTEN:
                if (id == playerId) {
                    localVoice = !localVoice;
                    if (!localVoice) {
                        micEnabled = false;
                        cancelTalking();
                        audio.stopPlayback();
                    }
                } else if (id >= 0 && id < SLOTS) audio.mute(id);
                break;
            case ROOM:
                if (playerId != 0) return;
                roomVoice = value != 0;
                if (!roomVoice) {
                    micEnabled = false;
                    disconnect(true);
                }
                break;
            case ROOM_MUTE:
                if (playerId != 0 || id <= 0 || id >= SLOTS) return;
                int bit = 1 << id;
                int previous = roomMutes.getAndUpdate(mask -> mask ^ bit);
                if ((previous & bit) == 0) {
                    heard.set(id, 0);
                    audio.dropSpeaker(id);
                    for (int i = 0; i < SLOTS; i++) {
                        Link to = links.get(i);
                        if (to != null) to.out.removeIf(frame -> !frame.local && frame.bytes[2] == id);
                    }
                }
                break;
            default:
                return;
        }
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null) link.policyChanged = true;
        }
        refresh();
    }

    void sendLocal(byte[] packet) {
        if (!canTalk()) return;
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.ready && (!link.host || link.listens)) link.send(packet, true);
        }
    }

    private void received(Link link, byte[] datagram, int size) {
        if (size <= CoopVoiceAudio.HEADER || size > CoopVoiceAudio.HEADER + CoopVoiceAudio.MAX_ENCODED
                || datagram[0] != 1 || datagram[1] != 1 || !foreground || links.get(link.id) != link) return;
        int source = link.host ? link.id : datagram[2];
        if (source < 0 || source >= SLOTS || source == playerId
                || (link.host && (roomMutes.get() & (1 << source)) != 0)) return;
        byte[] packet = Arrays.copyOf(datagram, size);
        packet[2] = (byte)source;
        heard.set(source, SystemClock.elapsedRealtime());
        if (localVoice) audio.enqueue(packet);
        if (link.host) for (int i = 0; i < SLOTS; i++) {
            Link other = links.get(i);
            if (other != null && other != link && other.ready && other.listens) other.send(packet, false);
        }
    }

    private static final class Frame {
        final byte[] bytes;
        final long at = SystemClock.elapsedRealtime();
        final boolean local;
        Frame(byte[] bytes, boolean local) { this.bytes = bytes; this.local = local; }
    }

    private final class Link {
        final int id;
        final long local, remote, token;
        final byte[] secret;
        final boolean host;
        final ArrayBlockingQueue<Frame> out = new ArrayBlockingQueue<>(8);
        volatile boolean ready, closed, leaving, policyChanged, listens, micArmed;
        Link(int id, long local, long remote, long token, byte[] secret, boolean host) {
            this.id = id; this.local = local; this.remote = remote; this.token = token; this.secret = secret; this.host = host;
        }

        void send(byte[] packet, boolean local) {
            if (closed) return;
            Frame frame = new Frame(packet, local);
            if (!out.offer(frame)) {
                out.poll();
                out.offer(frame);
            }
        }

        void depart() {
            if (!ready) {
                stop();
                return;
            }
            leaving = true;
            ready = false;
            out.clear();
        }

        void stop() {
            closed = true;
            ready = false;
            out.clear();
            nativeClose(id, token);
        }

        void run() {
            DTLSTransport dtls = null;
            Wire wire = new Wire();
            try {
                CoopVoicePairing.Result paired = CoopVoicePairing.open(host, secret, local, remote, wire, random);
                Arrays.fill(secret, (byte)0);
                try {
                    dtls = CoopVoiceDtls.open(host, paired.key, paired.wire, random);
                } finally {
                    Arrays.fill(paired.key, (byte)0);
                }
                if (closed) return;
                ready = true;
                Log.i(TAG, "DTLS connected " + (host ? "host" : "guest") + "; peer=" + id);
                long lastRx = SystemClock.elapsedRealtime(), nextPing = 0;
                byte[] buffer = new byte[MTU];
                while (!closed) {
                    if (leaving) {
                        dtls.send(GOODBYE, 0, GOODBYE.length);
                        // Leave time for the network thread to send the queued encrypted datagram.
                        SystemClock.sleep(35);
                        break;
                    }
                    long now = SystemClock.elapsedRealtime();
                    if (now - lastRx > 5000) throw new IOException("Voice hello timed out");
                    if (policyChanged || now >= nextPing) {
                        policyChanged = false;
                        int flags = (host && (roomMutes.get() & (1 << id)) != 0 ? 1 : 0)
                                | (localVoice && foreground ? 2 : 0) | (micEnabled && localVoice ? 4 : 0);
                        byte[] beat = {2, 0, (byte)flags, (byte)(host ? hostedVoiceRoster() : 0)};
                        dtls.send(beat, 0, beat.length);
                        nextPing = now + 1000;
                    }
                    for (int sent = 0; sent < 4; sent++) {
                        Frame frame = out.poll();
                        if (frame == null) break;
                        if (foreground && now - frame.at < 80 && (!frame.local || audio.talking()))
                            dtls.send(frame.bytes, 0, frame.bytes.length);
                    }
                    int n = dtls.receive(buffer, 0, buffer.length, 6);
                    if (n > 0) {
                        lastRx = SystemClock.elapsedRealtime();
                        if (n == GOODBYE.length && buffer[0] == 1 && buffer[1] == 2) break;
                        if (n == 4 && buffer[0] == 2 && buffer[1] == 0 && links.get(id) == this) {
                            listens = (buffer[2] & 2) != 0;
                            micArmed = (buffer[2] & 4) != 0;
                            if (!host) voiceRoster = buffer[3] & 0xff;
                            boolean blocked = !host && (buffer[2] & 1) != 0;
                            if (!host && blocked != mutedByHost) {
                                mutedByHost = blocked;
                                if (blocked) cancelTalking();
                            }
                        } else received(this, buffer, n);
                    }
                }
            } catch (IOException | RuntimeException failure) {
                if (!closed && !leaving) {
                    int alert = failure instanceof TlsFatalAlert ? ((TlsFatalAlert)failure).getAlertDescription()
                            : failure instanceof TlsFatalAlertReceived ? ((TlsFatalAlertReceived)failure).getAlertDescription() : -1;
                    Log.w(TAG, "DTLS " + (dtls == null ? "handshake" : "link") + " failed "
                            + (host ? "host" : "guest") + "; peer=" + id
                            + "; " + failure.getClass().getSimpleName() + "; alert=" + alert
                            + "; tx=" + wire.sentRecords + "; rx=" + wire.receivedRecords);
                }
            } finally {
                if (dtls != null) try { dtls.close(); } catch (IOException ignored) {}
                stop();
                Arrays.fill(secret, (byte)0);
                ui.post(() -> {
                    if (links.compareAndSet(id, this, null)) {
                        heard.set(id, 0);
                        if (!host) voiceRoster = 0;
                        if (host) retryAt[id] = SystemClock.elapsedRealtime() + 1000;
                    }
                });
            }
        }

        private final class Wire implements DatagramTransport {
            private final byte[] inbound = new byte[MTU];
            private boolean ended;
            private int sentRecords, receivedRecords;
            @Override public int getReceiveLimit() { return MTU; }
            @Override public int getSendLimit() { return MTU; }

            @Override public int receive(byte[] out, int offset, int length, int wait) throws IOException {
                long deadline = SystemClock.elapsedRealtime() + wait;
                do {
                    if (closed || ended) throw new IOException("Voice link closed");
                    int n = nativePacket(id, token, inbound, 0, inbound.length, false);
                    if (n < 0) throw new IOException("Voice link expired");
                    if (n > 0 && n <= length) {
                        receivedRecords++;
                        System.arraycopy(inbound, 0, out, offset, n);
                        return n;
                    }
                    if (SystemClock.elapsedRealtime() >= deadline) break;
                    SystemClock.sleep(sentRecords == 0 ? 12 : 4);
                } while (true);
                return -1;
            }

            @Override public void send(byte[] data, int offset, int length) throws IOException {
                if (closed || ended || length <= 0 || length > MTU ||
                        nativePacket(id, token, data, offset, length, true) != length)
                    throw new IOException("Voice link closed");
                sentRecords++;
            }

            // The TLS stack closes this transport after an alert as well. Only the link owner
            // marks a user cancellation, so this must not mask an actual handshake failure.
            @Override public void close() { ended = true; }
        }
    }
}
