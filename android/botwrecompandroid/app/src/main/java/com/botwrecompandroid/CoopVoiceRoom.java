package com.botwrecompandroid;

import android.Manifest;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PersistableBundle;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLongArray;
import java.util.concurrent.atomic.AtomicReferenceArray;

import org.bouncycastle.tls.DTLSTransport;
import org.bouncycastle.tls.DatagramTransport;

final class CoopVoiceRoom {
    static final int MICROPHONE_REQUEST = 0x5652;
    private static final int SLOTS = 4, MTU = 1024;
    private static final String INVITE_PREFIX = "BOTWVOICE1:";
    private static final byte[] HEARTBEAT = {1, 0, 0}, GOODBYE = {1, 2};
    private final BOTWRecompAndroidActivity activity;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final SecureRandom random = new SecureRandom();
    private final AtomicReferenceArray<Link> links = new AtomicReferenceArray<>(SLOTS);
    private final AtomicLongArray heard = new AtomicLongArray(SLOTS);
    private final AtomicInteger roomMutes = new AtomicInteger();
    private final CoopVoiceAudio audio = new CoopVoiceAudio(this);
    private final AudioManager manager;
    private volatile long localSession;
    private volatile int playerId = -1;
    private volatile boolean foreground, audioFailed, listenOnly = true;
    private boolean hostAllowsVoice;
    private volatile boolean mutedByHost;
    private int lastMembers;
    private AlertDialog dialog;
    private boolean ticking, callbacksRegistered;
    private TextView status;
    private LinearLayout rows;
    private Button ptt, overlay;
    private final int[] failure = new int[SLOTS];

    static native long[] nativeLobby();
    static native byte[] nativePeerName(int id);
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
    }

    int myId() { return playerId; }
    boolean canListen() { return foreground && !audioFailed && anyReady(); }
    boolean canTalk() {
        return !listenOnly && !mutedByHost && foreground && anyReady() &&
                activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    private boolean anyReady() {
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.ready) return true;
        }
        return false;
    }

    private boolean anyLink() {
        for (int i = 0; i < SLOTS; i++) if (links.get(i) != null) return true;
        return false;
    }

    void foreground(boolean enabled) {
        foreground = enabled;
        if (!enabled) {
            cancelTalking();
            audio.stopPlayback();
            for (int i = 0; i < SLOTS; i++) {
                Link link = links.get(i);
                if (link != null) link.out.clear();
            }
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
        if (status == null) return;
        if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
            status.setText(R.string.coop_voice_permission_denied);
        else status.setText(R.string.coop_voice_room_ptt_hint);
    }

    void audioError(boolean capture) {
        if (!capture) audioFailed = true;
        ui.post(() -> {
            if (status != null) status.setText(capture ? R.string.coop_voice_capture_failed : R.string.coop_voice_playback_failed);
        });
    }

    private void disconnect() {
        cancelTalking();
        audio.stopPlayback();
        audio.resetMute();
        roomMutes.set(0);
        mutedByHost = false;
        Arrays.fill(failure, 0);
        for (int i = 0; i < SLOTS; i++) {
            heard.set(i, 0);
            Link old = links.getAndSet(i, null);
            if (old != null) old.depart();
        }
        listenOnly = true;
        audioFailed = false;
        updateOverlay();
    }

    private void stopVoice() {
        hostAllowsVoice = false;
        disconnect();
    }

    void close() {
        foreground(false);
        stopVoice();
        if (dialog != null) dialog.dismiss();
        ui.removeCallbacks(poll);
        ticking = false;
        if (callbacksRegistered && manager != null) manager.unregisterAudioDeviceCallback(routes);
        callbacksRegistered = false;
    }

    void show() {
        if (dialog != null || activity.isDestroyed()) return;
        LinearLayout panel = new LinearLayout(activity);
        panel.setOrientation(LinearLayout.VERTICAL);
        int padding = dp(20);
        panel.setPadding(padding, 0, padding, padding);
        status = new TextView(activity);
        status.setText(R.string.coop_voice_room_help);
        panel.addView(status);
        rows = new LinearLayout(activity);
        rows.setOrientation(LinearLayout.VERTICAL);
        panel.addView(rows);
        TextView volume = new TextView(activity);
        volume.setText(R.string.coop_voice_volume);
        panel.addView(volume);
        SeekBar slider = new SeekBar(activity);
        slider.setMax(100);
        slider.setProgress(activity.getPreferences(Context.MODE_PRIVATE).getInt("coopVoiceVolume", 80));
        audio.volume(slider.getProgress());
        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean user) {
                audio.volume(progress);
                if (user) activity.getPreferences(Context.MODE_PRIVATE).edit().putInt("coopVoiceVolume", progress).apply();
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {}
        });
        panel.addView(slider);
        Button mode = button(panel, listenOnly ? R.string.coop_voice_enable_ptt : R.string.coop_voice_listen);
        mode.setOnClickListener(view -> {
            listenOnly = !listenOnly;
            cancelTalking();
            mode.setText(listenOnly ? R.string.coop_voice_enable_ptt : R.string.coop_voice_listen);
            updateOverlay();
        });
        ptt = button(panel, R.string.coop_voice_room_ptt);
        bindPtt(ptt);
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(panel);
        dialog = new AlertDialog.Builder(activity).setTitle(R.string.coop_voice_room_title).setView(scroll)
                .setPositiveButton(R.string.coop_voice_back_to_game, null)
                .setNeutralButton(R.string.coop_voice_disconnect, (d, which) -> stopVoice()).create();
        dialog.setOnDismissListener(d -> {
            cancelTalking();
            dialog = null;
            rows = null;
            status = null;
            ptt = null;
            updateOverlay();
        });
        dialog.show();
        if (!callbacksRegistered && manager != null) {
            manager.registerAudioDeviceCallback(routes, ui);
            callbacksRegistered = true;
        }
        refresh(true);
        if (!ticking) {
            ticking = true;
            ui.postDelayed(poll, 300);
        }
    }

    private int dp(int n) { return Math.round(n * activity.getResources().getDisplayMetrics().density); }

    private Button button(LinearLayout layout, int label) {
        Button b = new Button(activity);
        b.setText(label);
        layout.addView(b);
        return b;
    }

    private void bindPtt(Button b) {
        b.setOnTouchListener((view, event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    if (!listenOnly && !mutedByHost && anyReady()) {
                        if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED)
                            audio.startCapture();
                        else {
                            if (status != null) status.setText(R.string.coop_voice_permission_reason);
                            activity.requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, MICROPHONE_REQUEST);
                        }
                    }
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (event.getX() < 0 || event.getX() >= b.getWidth()
                            || event.getY() < 0 || event.getY() >= b.getHeight()) cancelTalking();
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_POINTER_UP:
                case MotionEvent.ACTION_CANCEL:
                    cancelTalking();
                    return true;
                default:
                    return true;
            }
        });
    }

    private void updateOverlay() {
        boolean visible = foreground && dialog == null && !listenOnly && !mutedByHost && anyReady();
        if (visible && overlay == null) {
            View root = activity.findViewById(android.R.id.content);
            if (root instanceof FrameLayout) {
                FrameLayout container = (FrameLayout)root;
                overlay = new Button(activity);
                overlay.setText(R.string.coop_voice_overlay_ptt);
                overlay.setContentDescription(activity.getString(R.string.coop_voice_room_ptt));
                overlay.setAlpha(.83f);
                FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(dp(66), dp(52), Gravity.START | Gravity.CENTER_VERTICAL);
                params.setMarginStart(dp(12));
                container.addView(overlay, params);
                bindPtt(overlay);
            }
        }
        if (overlay != null) {
            overlay.setText(audio.talking() ? R.string.coop_voice_overlay_live : R.string.coop_voice_overlay_ptt);
            overlay.setVisibility(visible ? View.VISIBLE : View.GONE);
        }
    }

    private final Runnable poll = new Runnable() {
        @Override public void run() {
            refresh(false);
            if (dialog != null || anyLink()) ui.postDelayed(this, 300);
            else {
                ticking = false;
                if (callbacksRegistered && manager != null) manager.unregisterAudioDeviceCallback(routes);
                callbacksRegistered = false;
            }
        }
    };

    private long[] shownLobby;
    private int shownSignature;
    private void refresh(boolean force) {
        long[] lobby = nativeLobby();
        if (lobby == null) return;
        if (localSession != lobby[0] || playerId != (int)lobby[1]) {
            stopVoice();
            localSession = lobby[0];
            playerId = (int)lobby[1];
        }
        long now = SystemClock.elapsedRealtime();
        int members = (int)lobby[SLOTS + 2];
        int changed = members ^ lastMembers;
        lastMembers = members;
        if (changed != 0) {
            roomMutes.getAndUpdate(mask -> mask & ~changed);
            audio.clearMutes(changed);
        }
        int signature = roomMutes.get() | (hostAllowsVoice ? 1 << 8 : 0) | (mutedByHost ? 1 << 9 : 0);
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.remote != lobby[i + 2]) {
                link.stop();
                links.compareAndSet(i, link, null);
                heard.set(i, 0);
                link = null;
                failure[i] = 0;
                final int bit = 1 << i;
                roomMutes.getAndUpdate(mask -> mask & ~bit);
                audio.clearMutes(bit);
            }
            int state = link == null ? failure[i] : link.ready ? 2 : 1;
            signature = signature * 13 + state + (now - heard.get(i) < 400 ? 5 : 0) + (audio.muted(i) ? 250 : 0);
        }
        if (canListen()) audio.listen();
        if (ptt != null) {
            ptt.setEnabled(!listenOnly && !mutedByHost && anyReady());
            ptt.setText(mutedByHost ? R.string.coop_voice_muted_by_host : audio.talking() ?
                    R.string.coop_voice_recording : R.string.coop_voice_room_ptt);
        }
        if (rows != null && (force || !Arrays.equals(shownLobby, lobby) || shownSignature != signature)) {
            drawRows(lobby, now);
            shownLobby = lobby;
            shownSignature = signature;
        }
        updateOverlay();
    }

    private String name(int id) {
        byte[] text = nativePeerName(id);
        return text == null || text.length == 0 ? activity.getString(R.string.coop_voice_player, id + 1)
                : new String(text, StandardCharsets.UTF_8);
    }

    private void drawRows(long[] lobby, long now) {
        rows.removeAllViews();
        if (playerId < 0) {
            TextView waiting = new TextView(activity);
            waiting.setText(R.string.coop_voice_unavailable);
            rows.addView(waiting);
            return;
        }
        if (playerId == 0) {
            button(rows, hostAllowsVoice ? R.string.coop_voice_disable_room : R.string.coop_voice_enable_room)
                    .setOnClickListener(view -> {
                        if (hostAllowsVoice) stopVoice();
                        else hostAllowsVoice = true;
                        refresh(true);
                    });
            if (!hostAllowsVoice) return;
        }
        if (playerId > 0 && lobby[2] != 0 && links.get(0) == null) {
            button(rows, R.string.coop_voice_paste).setOnClickListener(view -> paste(lobby));
        }
        for (int id = 0; id < SLOTS; id++) {
            if (id == playerId || (lastMembers & (1 << id)) == 0 ||
                    (playerId == 0 && lobby[id + 2] == 0)) continue;
            final int index = id;
            Link link = links.get(id);
            String label = name(id);
            TextView peer = new TextView(activity);
            int state = link == null ? (failure[id] == 0 ? R.string.coop_voice_idle : R.string.coop_voice_failed)
                    : link.ready ? R.string.coop_voice_connected : R.string.coop_voice_handshake;
            peer.setText(activity.getString(R.string.coop_voice_peer, label, activity.getString(
                    heard.get(id) != 0 && now - heard.get(id) < 400 ? R.string.coop_voice_speaking : state)));
            rows.addView(peer);
            if (playerId == 0) {
                if (link == null) button(rows, R.string.coop_voice_invite).setOnClickListener(view -> invite(index, lobby));
                else button(rows, R.string.coop_voice_remove).setOnClickListener(view -> {
                    Link old = links.getAndSet(index, null);
                    if (old != null) old.depart();
                    roomMutes.getAndUpdate(mask -> mask & ~(1 << index));
                    refresh(true);
                });
                if (link != null && link.ready) {
                    boolean blocked = (roomMutes.get() & (1 << index)) != 0;
                    button(rows, blocked ? R.string.coop_voice_room_unmute : R.string.coop_voice_room_mute)
                            .setOnClickListener(view -> {
                                int bit = 1 << index;
                                int previous = roomMutes.getAndUpdate(mask -> mask ^ bit);
                                link.policyChanged = true;
                                if ((previous & bit) == 0) {
                                    heard.set(index, 0);
                                    audio.dropSpeaker(index);
                                    for (int i = 0; i < SLOTS; i++) {
                                        Link to = links.get(i);
                                        if (to != null) to.out.removeIf(frame -> !frame.local && frame.bytes[2] == index);
                                    }
                                }
                                refresh(true);
                            });
                }
            }
            if ((playerId == 0 && link != null && link.ready) || (playerId > 0 && links.get(0) != null)) {
                button(rows, audio.muted(id) ? R.string.coop_voice_unmute : R.string.coop_voice_mute).setOnClickListener(view -> {
                    audio.mute(index);
                    refresh(true);
                });
            }
        }
    }

    private void invite(int id, long[] lobby) {
        if (!hostAllowsVoice) return;
        byte[] secret = new byte[32];
        random.nextBytes(secret);
        StringBuilder encoded = new StringBuilder(INVITE_PREFIX);
        for (byte b : secret) {
            encoded.append(Character.forDigit((b >>> 4) & 15, 16));
            encoded.append(Character.forDigit(b & 15, 16));
        }
        ClipboardManager clipboard = activity.getSystemService(ClipboardManager.class);
        if (clipboard == null || !open(id, lobby, secret)) {
            Arrays.fill(secret, (byte)0);
            return;
        }
        ClipData clip = ClipData.newPlainText(activity.getString(R.string.coop_voice_invite), encoded.toString());
        if (Build.VERSION.SDK_INT >= 24) {
            PersistableBundle extras = new PersistableBundle();
            extras.putBoolean("android.content.extra.IS_SENSITIVE", true);
            clip.getDescription().setExtras(extras);
        }
        clipboard.setPrimaryClip(clip);
        if (status != null) status.setText(R.string.coop_voice_invite_copied);
    }

    private void paste(long[] lobby) {
        ClipboardManager clipboard = activity.getSystemService(ClipboardManager.class);
        ClipData clip = clipboard == null ? null : clipboard.getPrimaryClip();
        CharSequence chars = clip == null || clip.getItemCount() == 0 ? null : clip.getItemAt(0).getText();
        String code = chars == null ? "" : chars.toString().trim();
        byte[] secret = new byte[32];
        boolean valid = code.startsWith(INVITE_PREFIX) && code.length() == INVITE_PREFIX.length() + 64;
        if (valid) for (int i = 0; i < secret.length; i++) {
            int a = Character.digit(code.charAt(INVITE_PREFIX.length() + i * 2), 16);
            int b = Character.digit(code.charAt(INVITE_PREFIX.length() + i * 2 + 1), 16);
            if (a < 0 || b < 0) {
                valid = false;
                break;
            }
            secret[i] = (byte)(a << 4 | b);
        }
        if (!valid || !open(0, lobby, secret)) {
            Arrays.fill(secret, (byte)0);
            if (status != null) status.setText(R.string.coop_voice_bad_invite);
        }
    }

    private boolean open(int id, long[] lobby, byte[] secret) {
        long token;
        do { token = random.nextLong(); } while (token == 0);
        if (links.get(id) != null || !nativeOpen(id, lobby[0], lobby[id + 2], token)) return false;
        audioFailed = false;
        failure[id] = 0;
        Link link = new Link(id, lobby[id + 2], token, secret, lobby[1] == 0);
        links.set(id, link);
        new Thread(link::run, "CoopVoiceDTLS-" + id).start();
        refresh(true);
        return true;
    }

    void sendLocal(byte[] packet) {
        if (!canTalk()) return;
        for (int i = 0; i < SLOTS; i++) {
            Link link = links.get(i);
            if (link != null && link.ready) link.send(packet, true);
        }
    }

    private void received(Link link, byte[] datagram, int size) {
        if (size <= CoopVoiceAudio.HEADER || size > CoopVoiceAudio.HEADER + CoopVoiceAudio.MAX_ENCODED ||
                datagram[0] != 1 || datagram[1] != 1 || !foreground || links.get(link.id) != link) return;
        int source = link.host ? link.id : datagram[2];
        if (source < 0 || source >= SLOTS || source == playerId ||
                (link.host && (roomMutes.get() & (1 << source)) != 0)) return;
        byte[] packet = Arrays.copyOf(datagram, size);
        packet[2] = (byte)source;
        heard.set(source, SystemClock.elapsedRealtime());
        audio.enqueue(packet);
        if (link.host) for (int i = 0; i < SLOTS; i++) {
            Link other = links.get(i);
            if (other != null && other != link && other.ready) other.send(packet, false);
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
        final long remote, token;
        final byte[] secret;
        final boolean host;
        final ArrayBlockingQueue<Frame> out = new ArrayBlockingQueue<>(8);
        volatile boolean ready, closed, leaving, policyChanged;
        Link(int id, long remote, long token, byte[] secret, boolean host) {
            this.id = id; this.remote = remote; this.token = token; this.secret = secret; this.host = host;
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
            boolean error = false;
            try {
                dtls = CoopVoiceDtls.open(host, secret, new Wire(), random);
                Arrays.fill(secret, (byte)0);
                if (closed) return;
                ready = true;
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
                        byte[] beat = host && (roomMutes.get() & (1 << id)) != 0
                                ? new byte[]{1, 0, 1} : HEARTBEAT;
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
                        if (!host && n == 3 && buffer[0] == 1 && buffer[1] == 0 && links.get(id) == this) {
                            boolean blocked = buffer[2] == 1;
                            if (blocked != mutedByHost) {
                                mutedByHost = blocked;
                                if (blocked) cancelTalking();
                            }
                        } else received(this, buffer, n);
                    }
                }
            } catch (IOException | RuntimeException failure) {
                error = !closed && !leaving;
            } finally {
                if (dtls != null) try { dtls.close(); } catch (IOException ignored) {}
                stop();
                Arrays.fill(secret, (byte)0);
                boolean failed = error;
                ui.post(() -> {
                    if (links.compareAndSet(id, this, null)) {
                        heard.set(id, 0);
                        failure[id] = failed ? 3 : 0;
                        refresh(true);
                    }
                });
            }
        }

        private final class Wire implements DatagramTransport {
            private final byte[] inbound = new byte[MTU];
            @Override public int getReceiveLimit() { return MTU; }
            @Override public int getSendLimit() { return MTU; }

            @Override public int receive(byte[] out, int offset, int length, int wait) throws IOException {
                long deadline = SystemClock.elapsedRealtime() + wait;
                do {
                    if (closed) throw new IOException("Voice link closed");
                    int n = nativePacket(id, token, inbound, 0, inbound.length, false);
                    if (n < 0) throw new IOException("Voice link expired");
                    if (n > 0 && n <= length) {
                        System.arraycopy(inbound, 0, out, offset, n);
                        return n;
                    }
                    if (SystemClock.elapsedRealtime() >= deadline) break;
                    SystemClock.sleep(4);
                } while (true);
                return -1;
            }

            @Override public void send(byte[] data, int offset, int length) throws IOException {
                if (closed || length <= 0 || length > MTU ||
                        nativePacket(id, token, data, offset, length, true) != length)
                    throw new IOException("Voice link closed");
            }

            @Override public void close() { stop(); }
        }
    }
}
