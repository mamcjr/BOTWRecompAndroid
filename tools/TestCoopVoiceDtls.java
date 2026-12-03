package com.botwrecompandroid;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;

import org.bouncycastle.tls.DTLSTransport;
import org.bouncycastle.tls.DatagramTransport;

// Host-side acceptance, confidentiality and replay checks with the same DTLS adapter as the APK.
public final class TestCoopVoiceDtls {
    private static final class PacketPipe implements DatagramTransport {
        private final ArrayBlockingQueue<byte[]> in = new ArrayBlockingQueue<>(32);
        private volatile boolean closed;
        private volatile byte[] last;
        private boolean dropPairing = true;
        PacketPipe remote;

        @Override public int getReceiveLimit() { return CoopVoicePairing.MTU; }
        @Override public int getSendLimit() { return CoopVoicePairing.MTU; }
        @Override public void send(byte[] buf, int offset, int length) throws IOException {
            if (closed || remote.closed) throw new IOException("Closed pipe");
            if (length > CoopVoicePairing.MTU) throw new IOException("Oversize datagram");
            last = Arrays.copyOfRange(buf, offset, offset + length);
            if (dropPairing && last[0] == 0x56) {
                dropPairing = false;
                return;
            }
            if (!remote.in.offer(last)) throw new IOException("Full pipe");
        }
        @Override public int receive(byte[] buf, int offset, int length, int wait) throws IOException {
            long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(wait);
            try {
                do {
                    if (closed || remote.closed) throw new IOException("Closed pipe");
                    byte[] packet = in.poll(5, TimeUnit.MILLISECONDS);
                    if (packet != null && packet.length <= length) {
                        System.arraycopy(packet, 0, buf, offset, packet.length);
                        return packet.length;
                    }
                } while (System.nanoTime() < deadline);
                return -1;
            } catch (InterruptedException failure) {
                Thread.currentThread().interrupt();
                throw new IOException(failure);
            }
        }
        @Override public void close() { closed = true; }
    }

    private static void require(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static DTLSTransport automatic(boolean host, byte[] code, PacketPipe wire, SecureRandom rng) throws IOException {
        CoopVoicePairing.Result pair = CoopVoicePairing.open(host, code, host ? 17 : 31, host ? 31 : 17, wire, rng);
        try {
            return CoopVoiceDtls.open(host, pair.key, pair.wire, rng);
        } finally {
            Arrays.fill(pair.key, (byte)0);
        }
    }

    private static void exercise(boolean sharedSecret) throws Exception {
        SecureRandom rng = new SecureRandom();
        byte[] secret = new byte[32], wrong = new byte[32];
        rng.nextBytes(secret);
        rng.nextBytes(wrong);
        PacketPipe host = new PacketPipe(), guest = new PacketPipe();
        host.remote = guest;
        guest.remote = host;
        ExecutorService threads = Executors.newFixedThreadPool(2);
        try {
            Future<DTLSTransport> accept = threads.submit(() -> automatic(true, secret, host, rng));
            Future<DTLSTransport> connect = threads.submit(() -> automatic(false, sharedSecret ? secret : wrong, guest, rng));
            if (!sharedSecret) {
                try {
                    connect.get(30, TimeUnit.SECONDS);
                    throw new AssertionError("Wrong invite accepted");
                } catch (ExecutionException refused) {
                    require(refused.getCause() instanceof IOException, "Wrong invite must fail the handshake");
                }
                return;
            }
            DTLSTransport send = connect.get(6, TimeUnit.SECONDS);
            DTLSTransport recv = accept.get(6, TimeUnit.SECONDS);
            byte[] frame = "Voice payload placeholder".getBytes(StandardCharsets.US_ASCII);
            byte[] decoded = new byte[1024];
            send.send(frame, 0, frame.length);
            byte[] captured = guest.last;
            require(!new String(captured, StandardCharsets.ISO_8859_1).contains("Voice payload placeholder"),
                    "Voice payload visible in transport");
            int n = recv.receive(decoded, 0, decoded.length, 200);
            require(Arrays.equals(frame, Arrays.copyOf(decoded, n)), "Payload failed round trip");
            host.in.add(captured);
            require(recv.receive(decoded, 0, decoded.length, 200) < 0, "Replayed packet was accepted");
            send.send(frame, 0, frame.length);
            byte[] genuine = host.in.remove();
            while (genuine[0] == 0x56) genuine = host.in.remove();
            byte[] tampered = genuine.clone();
            tampered[tampered.length - 1] ^= 1;
            host.in.add(tampered);
            require(recv.receive(decoded, 0, decoded.length, 200) < 0, "Modified payload was accepted");
            host.in.add(genuine);
            require(recv.receive(decoded, 0, decoded.length, 200) == frame.length, "Tampering blocked genuine packet");
        } finally {
            host.close();
            guest.close();
            threads.shutdownNow();
            Arrays.fill(secret, (byte)0);
            Arrays.fill(wrong, (byte)0);
        }
    }

    public static void main(String[] args) throws Exception {
        exercise(true);
        exercise(false);
        System.out.println("Automatic voice passed: packet loss, matching room code, DTLS, replay, modification, wrong room code");
    }
}
