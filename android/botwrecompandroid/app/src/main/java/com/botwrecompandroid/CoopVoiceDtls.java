package com.botwrecompandroid;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;

import org.bouncycastle.tls.CipherSuite;
import org.bouncycastle.tls.DTLSClientProtocol;
import org.bouncycastle.tls.DTLSServerProtocol;
import org.bouncycastle.tls.DTLSTransport;
import org.bouncycastle.tls.DatagramTransport;
import org.bouncycastle.tls.PSKTlsClient;
import org.bouncycastle.tls.PSKTlsServer;
import org.bouncycastle.tls.ProtocolVersion;
import org.bouncycastle.tls.TlsPSKIdentity;
import org.bouncycastle.tls.TlsPSKIdentityManager;
import org.bouncycastle.tls.crypto.impl.bc.BcTlsCrypto;

final class CoopVoiceDtls {
    private static final byte[] ID = "BOTWCoopVoice/1".getBytes(StandardCharsets.US_ASCII);
    private static final int SUITE = CipherSuite.TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256;

    private CoopVoiceDtls() {}

    static DTLSTransport open(boolean host, byte[] secret, DatagramTransport wire, SecureRandom random)
            throws IOException {
        if (secret.length != 32) throw new IOException("Invalid voice invite");
        BcTlsCrypto crypto = new BcTlsCrypto(random);
        if (host) {
            TlsPSKIdentityManager identity = new TlsPSKIdentityManager() {
                @Override public byte[] getHint() { return null; }
                @Override public byte[] getPSK(byte[] id) { return Arrays.equals(ID, id) ? secret.clone() : null; }
            };
            return new DTLSServerProtocol().accept(new PSKTlsServer(crypto, identity) {
                @Override protected ProtocolVersion[] getSupportedVersions() { return ProtocolVersion.DTLSv12.only(); }
                @Override protected int[] getSupportedCipherSuites() { return new int[]{SUITE}; }
                @Override public int getHandshakeTimeoutMillis() { return 180000; }
            }, wire);
        }
        TlsPSKIdentity identity = new TlsPSKIdentity() {
            @Override public void skipIdentityHint() {}
            @Override public void notifyIdentityHint(byte[] hint) {}
            @Override public byte[] getPSKIdentity() { return ID.clone(); }
            @Override public byte[] getPSK() { return secret.clone(); }
        };
        return new DTLSClientProtocol().connect(new PSKTlsClient(crypto, identity) {
            @Override protected ProtocolVersion[] getSupportedVersions() { return ProtocolVersion.DTLSv12.only(); }
            @Override protected int[] getSupportedCipherSuites() { return new int[]{SUITE}; }
            @Override public int getHandshakeTimeoutMillis() { return 25000; }
        }, wire);
    }
}
