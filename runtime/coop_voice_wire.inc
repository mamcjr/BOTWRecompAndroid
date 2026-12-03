/* Android co-op voice carries only DTLS records here. The TLS and Opus workers run outside the game network thread. */
#include <jni.h>
#include <stdatomic.h>

#define VOICE_MAGIC 0x44565753u  /* SWVD */
#define VOICE_SLOTS 4
#define VOICE_MTU 1024
#define VOICE_QUEUE 12
#define VOICE_AGE 200000000ull

typedef struct {
    uint32_t magic;
    uint8_t version, pad;
    uint16_t len;
    uint64_t session, echo;
} VoiceHeader;
_Static_assert(sizeof(VoiceHeader) == 24 && sizeof(VoiceHeader) + VOICE_MTU + COOP_TAG <= WIRE_LIMIT,
               "voice datagram layout and MTU");

typedef struct {
    uint16_t len;
    uint64_t at;
    uint8_t bytes[VOICE_MTU];
} VoiceRecord;
typedef struct {
    unsigned start, count;
    VoiceRecord item[VOICE_QUEUE];
} VoiceQueue;
static struct {
    uint64_t local, remote, token, rx_second;
    unsigned rx_packets, rx_bytes;
    VoiceQueue in, out;
} voice[VOICE_SLOTS];
static _Atomic bool voice_active;

static uint64_t voice_remote_session(int id, uint64_t now) {
    if (!running || refuse_pending || pc_mode || id < 0 || id >= VOICE_SLOTS) return 0;
    if (host_mode)
        return id > 0 && conn_recent(id, now) && !conn[id].pc &&
            now - conn[id].last_ns <= CONN_LIVE_NS ? conn[id].session : 0;
    return id == 0 && have_peer && my_id > 0 && views[0].at_ns &&
        now - views[0].at_ns <= CONN_LIVE_NS ? peer_session : 0;
}

static bool voice_current(int id, uint64_t token, uint64_t now) {
    return id >= 0 && id < VOICE_SLOTS && token && voice[id].token == token &&
           voice[id].local == local_session && voice[id].remote == voice_remote_session(id, now);
}

static void voice_push(VoiceQueue *q, const uint8_t *p, unsigned len, uint64_t now) {
    if (q->count == VOICE_QUEUE) {
        q->start = (q->start + 1) % VOICE_QUEUE;
        q->count--;
    }
    VoiceRecord *r = &q->item[(q->start + q->count++) % VOICE_QUEUE];
    r->at = now;
    r->len = (uint16_t)len;
    memcpy(r->bytes, p, len);
}

static int voice_pop(VoiceQueue *q, uint8_t *p, uint64_t now) {
    while (q->count) {
        VoiceRecord *r = &q->item[q->start];
        q->start = (q->start + 1) % VOICE_QUEUE;
        q->count--;
        if (now - r->at <= VOICE_AGE) {
            memcpy(p, r->bytes, r->len);
            return r->len;
        }
    }
    return 0;
}

static void voice_rx(const unsigned char *wire, int n, const struct sockaddr_in *from) {
    if (!atomic_load(&voice_active) || n <= (int)sizeof(VoiceHeader)) return;
    VoiceHeader h;
    memcpy(&h, wire, sizeof h);
    if (h.version != COOP_VERSION_OWN || h.pad || h.len > VOICE_MTU || n != (int)sizeof h + h.len) return;
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns();
    int id = sender_of(from, h.session, h.echo, 0);
    if (id >= 0 && id < VOICE_SLOTS && voice_current(id, voice[id].token, now)) {
        uint64_t second = now / 1000000000ull;
        if (voice[id].rx_second != second) {
            voice[id].rx_second = second;
            voice[id].rx_packets = voice[id].rx_bytes = 0;
        }
        if (voice[id].rx_packets < 100 && voice[id].rx_bytes + h.len <= 36000) {
            voice[id].rx_packets++;
            voice[id].rx_bytes += h.len;
            voice_push(&voice[id].in, wire + sizeof h, h.len, now);
        }
    }
    pthread_mutex_unlock(&lock);
}

static void voice_tick(uint64_t now) {
    if (!atomic_load(&voice_active)) return;
    pthread_mutex_lock(&lock);
    bool active = false;
    for (int id = 0; id < VOICE_SLOTS; id++) {
        if (!voice_current(id, voice[id].token, now)) {
            if (voice[id].token) memset(&voice[id], 0, sizeof voice[id]);
            continue;
        }
        active = true;
        const struct sockaddr_in *to = host_mode ? &conn[id].addr : &peer;
        for (int i = 0; i < 3; i++) {
            uint8_t packet[sizeof(VoiceHeader) + VOICE_MTU + COOP_TAG];
            int len = voice_pop(&voice[id].out, packet + sizeof(VoiceHeader), now);
            if (!len) break;
            VoiceHeader h = {.magic = VOICE_MAGIC, .version = COOP_VERSION_OWN, .len = (uint16_t)len,
                             .session = local_session, .echo = voice[id].remote};
            memcpy(packet, &h, sizeof h);
            int n = (int)sizeof h + len;
            tag_put(packet + n, siphash24(code_k0, code_k1, packet, (size_t)n));
            raw_sendto(sock, packet, n + COOP_TAG, to);
        }
    }
    atomic_store(&voice_active, active);
    pthread_mutex_unlock(&lock);
}

JNIEXPORT jlongArray JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeLobby(JNIEnv *env, jclass cls) {
    (void)cls;
    jlong state[VOICE_SLOTS + 3] = {0};
    pthread_mutex_lock(&lock);
    if (running && !pc_mode) {
        state[0] = (jlong)local_session;
        state[1] = my_id;
        uint64_t now = plat_now_ns();
        state[VOICE_SLOTS + 2] = host_mode ? players_now(now) : players_mask;
        for (int i = 0; i < VOICE_SLOTS; i++) state[i + 2] = (jlong)voice_remote_session(i, now);
    } else state[1] = -1;
    pthread_mutex_unlock(&lock);
    jlongArray out = (*env)->NewLongArray(env, VOICE_SLOTS + 3);
    if (out) (*env)->SetLongArrayRegion(env, out, 0, VOICE_SLOTS + 3, state);
    return out;
}

JNIEXPORT jboolean JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeOpen(
        JNIEnv *env, jclass cls, jint id, jlong local, jlong remote, jlong token) {
    (void)env; (void)cls;
    if (id < 0 || id >= VOICE_SLOTS || !token || !remote) return false;
    pthread_mutex_lock(&lock);
    bool ok = local_session == (uint64_t)local && voice_remote_session(id, plat_now_ns()) == (uint64_t)remote;
    if (ok) {
        memset(&voice[id], 0, sizeof voice[id]);
        voice[id].local = (uint64_t)local;
        voice[id].remote = (uint64_t)remote;
        voice[id].token = (uint64_t)token;
        atomic_store(&voice_active, true);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativeClose(
        JNIEnv *env, jclass cls, jint id, jlong token) {
    (void)env; (void)cls;
    if (id < 0 || id >= VOICE_SLOTS || !token) return;
    pthread_mutex_lock(&lock);
    if (voice[id].token == (uint64_t)token) memset(&voice[id], 0, sizeof voice[id]);
    pthread_mutex_unlock(&lock);
}

JNIEXPORT jint JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativePacket(
        JNIEnv *env, jclass cls, jint id, jlong token, jbyteArray buffer, jint offset, jint size, jboolean send) {
    (void)cls;
    uint8_t p[VOICE_MTU];
    if (!buffer || offset < 0 || size < 0 || size > VOICE_MTU || offset > (*env)->GetArrayLength(env, buffer) - size)
        return -1;
    if (send) (*env)->GetByteArrayRegion(env, buffer, offset, size, (jbyte *)p);
    pthread_mutex_lock(&lock);
    uint64_t now = plat_now_ns();
    int len = -1;
    if (voice_current(id, (uint64_t)token, now)) {
        if (send) {
            if (size > 0) voice_push(&voice[id].out, p, (unsigned)size, now);
            len = size;
        } else if (size >= VOICE_MTU) len = voice_pop(&voice[id].in, p, now);
    }
    pthread_mutex_unlock(&lock);
    if (!send && len > 0) (*env)->SetByteArrayRegion(env, buffer, offset, len, (const jbyte *)p);
    return len;
}

JNIEXPORT jbyteArray JNICALL Java_com_botwrecompandroid_CoopVoiceRoom_nativePeerName(JNIEnv *env, jclass cls, jint id) {
    (void)cls;
    char name[COOP_NAME_LEN];
    if (!coop_net_player_name(id, name, sizeof name)) return NULL;
    jsize len = (jsize)strlen(name);
    jbyteArray out = (*env)->NewByteArray(env, len);
    if (out) (*env)->SetByteArrayRegion(env, out, 0, len, (const jbyte *)name);
    return out;
}
