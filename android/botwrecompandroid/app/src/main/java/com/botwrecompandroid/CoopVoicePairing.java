package com.botwrecompandroid;

import java.io.IOException;
import java.math.BigInteger;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;
import org.bouncycastle.crypto.CryptoException;
import org.bouncycastle.crypto.agreement.jpake.*;
import org.bouncycastle.crypto.digests.SHA256Digest;
import org.bouncycastle.crypto.generators.HKDFBytesGenerator;
import org.bouncycastle.crypto.params.HKDFParameters;
import org.bouncycastle.tls.DatagramTransport;
import org.bouncycastle.util.BigIntegers;

// The room code authenticates a standard password-authenticated exchange. Only its fresh
// high-entropy result is supplied to DTLS. The game session IDs bind the two participant roles.
final class CoopVoicePairing {
    static final int MTU = 1152;
    private static final byte MAGIC = 0x56, VERSION = 1;
    private static final int[] LENGTH = {0, 1091, 547, 35};
    private static final int MOD = 256, SCALAR = 32;
    private CoopVoicePairing() {}

    private static ByteBuffer out(int phase) {
        return ByteBuffer.allocate(LENGTH[phase]).put(MAGIC).put(VERSION).put((byte)phase);
    }
    private static void put(ByteBuffer dst, BigInteger number, int bytes) {
        dst.put(BigIntegers.asUnsignedByteArray(bytes, number));
    }
    private static void putProof(ByteBuffer dst, BigInteger[] proof) {
        put(dst, proof[0], MOD);
        put(dst, proof[1], SCALAR);
    }
    private static BigInteger get(ByteBuffer src, int bytes) {
        byte[] raw = new byte[bytes];
        src.get(raw);
        return new BigInteger(1, raw);
    }
    private static BigInteger[] getProof(ByteBuffer src) {
        return new BigInteger[]{get(src, MOD), get(src, SCALAR)};
    }

    private static boolean isPairing(byte[] data, int offset, int n) {
        return n >= 3 && data[offset] == MAGIC && data[offset + 1] == VERSION;
    }

    private static final class FinishingWire implements DatagramTransport {
        private final DatagramTransport wire;
        private final byte[] confirmation;
        private final long until = System.nanoTime() + TimeUnit.SECONDS.toNanos(6);
        FinishingWire(DatagramTransport wire, byte[] confirmation) {
            this.wire = wire;
            this.confirmation = confirmation;
        }
        @Override public int getReceiveLimit() throws IOException { return wire.getReceiveLimit(); }
        @Override public int getSendLimit() throws IOException { return wire.getSendLimit(); }
        @Override public void send(byte[] data, int offset, int n) throws IOException {
            if (System.nanoTime() < until) wire.send(confirmation, 0, confirmation.length);
            wire.send(data, offset, n);
        }
        @Override public int receive(byte[] data, int offset, int n, int wait) throws IOException {
            long end = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(wait);
            do {
                int len = wire.receive(data, offset, n, wait);
                if (!isPairing(data, offset, len)) return len;
                if (data[offset + 2] == 2 && System.nanoTime() < until)
                    wire.send(confirmation, 0, confirmation.length);
                wait = (int)Math.max(0, TimeUnit.NANOSECONDS.toMillis(end - System.nanoTime()));
            } while (wait > 0);
            return -1;
        }
        @Override public void close() throws IOException { wire.close(); }
    }

    static final class Result {
        final byte[] key;
        final DatagramTransport wire;
        Result(byte[] key, DatagramTransport wire) { this.key = key; this.wire = wire; }
    }

    static Result open(boolean host, byte[] code, long local, long remote, DatagramTransport wire, SecureRandom rng)
            throws IOException {
        if (code.length == 0) throw new IOException("Room code required");
        byte[] buffer = new byte[MTU];
        byte[][] rx = new byte[4][];
        if (host) {
            // The guest initiates pairing once its lobby sees the host.
            do {
                int n = wire.receive(buffer, 0, buffer.length, 150);
                if (n == LENGTH[1] && isPairing(buffer, 0, n) && buffer[2] == 1)
                    rx[1] = Arrays.copyOfRange(buffer, 3, n);
            } while (rx[1] == null);
        }
        String hostId = "host:" + Long.toHexString(host ? local : remote);
        String guestId = "guest:" + Long.toHexString(host ? remote : local);
        String other = host ? guestId : hostId;
        char[] password = new char[code.length];
        for (int i = 0; i < code.length; i++) password[i] = (char)(code[i] & 255);
        JPAKEParticipant pake = new JPAKEParticipant(host ? hostId : guestId, password,
                JPAKEPrimeOrderGroups.NIST_2048, new SHA256Digest(), rng);
        Arrays.fill(password, '\0');
        byte[][] tx = new byte[4][];
        JPAKERound1Payload first = pake.createRound1PayloadToSend();
        ByteBuffer data = out(1);
        put(data, first.getGx1(), MOD);
        put(data, first.getGx2(), MOD);
        putProof(data, first.getKnowledgeProofForX1());
        putProof(data, first.getKnowledgeProofForX2());
        tx[1] = data.array();
        BigInteger material = null;
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5);
        long nextSend = 0;
        int phase = 1;
        try {
            while (System.nanoTime() < deadline) {
                long now = System.nanoTime();
                if (now >= nextSend) {
                    for (int i = 1; i <= phase; i++) wire.send(tx[i], 0, tx[i].length);
                    nextSend = now + TimeUnit.MILLISECONDS.toNanos(300);
                }
                int n = wire.receive(buffer, 0, buffer.length, 150);
                if (isPairing(buffer, 0, n)) {
                    int i = buffer[2];
                    if (i >= 1 && i <= 3 && n == LENGTH[i] && rx[i] == null)
                        rx[i] = Arrays.copyOfRange(buffer, 3, n);
                }
                if (rx[phase] == null) continue;
                ByteBuffer in = ByteBuffer.wrap(rx[phase]);
                switch (phase) {
                    case 1:
                        pake.validateRound1PayloadReceived(new JPAKERound1Payload(other, get(in, MOD), get(in, MOD),
                                getProof(in), getProof(in)));
                        JPAKERound2Payload second = pake.createRound2PayloadToSend();
                        ByteBuffer round2 = out(2);
                        put(round2, second.getA(), MOD);
                        putProof(round2, second.getKnowledgeProofForX2s());
                        tx[2] = round2.array();
                        break;
                    case 2:
                        pake.validateRound2PayloadReceived(new JPAKERound2Payload(other, get(in, MOD), getProof(in)));
                        material = pake.calculateKeyingMaterial();
                        byte[] mac = pake.createRound3PayloadToSend(material).getMacTag().toByteArray();
                        ByteBuffer round3 = out(3);
                        byte padding = mac[0] < 0 ? (byte)-1 : 0;
                        for (int i = mac.length; i < SCALAR; i++) round3.put(padding);
                        round3.put(mac);
                        tx[3] = round3.array();
                        wire.send(tx[3], 0, tx[3].length);
                        break;
                    case 3:
                        pake.validateRound3PayloadReceived(new JPAKERound3Payload(other, new BigInteger(rx[3])), material);
                        byte[] ikm = BigIntegers.asUnsignedByteArray(MOD, material);
                        byte[] key = new byte[32];
                        HKDFBytesGenerator hkdf = new HKDFBytesGenerator(new SHA256Digest());
                        hkdf.init(new HKDFParameters(ikm, null,
                                ("BOTW voice DTLS PSK/2 " + hostId + " " + guestId).getBytes(StandardCharsets.US_ASCII)));
                        hkdf.generateBytes(key, 0, key.length);
                        Arrays.fill(ikm, (byte)0);
                        return new Result(key, new FinishingWire(wire, tx[3]));
                    default: throw new AssertionError();
                }
                phase++;
                nextSend = 0;
            }
        } catch (CryptoException | IllegalArgumentException failure) {
            throw new IOException("Voice pairing rejected", failure);
        }
        throw new IOException("Voice pairing timed out");
    }
}
