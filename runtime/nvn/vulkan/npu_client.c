// The host side of the NPU helper (npu_client.h), from Swap2-Native's vka_npu.c / vka_s2nfg.c / vka_ahb_alias.h
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <errno.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <SDL3/SDL_system.h>
#include "npu_client.h"
#include "rt.h"

static const char *env(const char *name) { const char *e = getenv(name); return e && *e ? e : NULL; }

// ---------- the helper: its socket, a request and its reply ----------
bool npu_offered(char *why, size_t n) {
    if (env("LARECOMP_NPU_SOCK")) return true;
    snprintf(why, n, "no NPU helper (it needs a build with QNN and a supported Snapdragon NPU)");
    return false;
}

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

// Asks the app to unpack QNN and start the helper's process (S2nsr.start; only its first call does anything): on the first use, so that a player with neither
// S2NSR nor S2NFG's network has no such process
static void start_helper(void) {
    JNIEnv *e = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!e || !act) return;
    jclass cls = (*e)->GetObjectClass(e, act);
    jmethodID m = (*e)->GetMethodID(e, cls, "startNpuHelper", "()V");
    if (m) (*e)->CallVoidMethod(e, act, m);
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
    (*e)->DeleteLocalRef(e, cls);
    (*e)->DeleteLocalRef(e, act);
}

int npu_connect(char *why, size_t n) {
    if (!npu_offered(why, n)) return -1;
    start_helper();
    const char *name = env("LARECOMP_NPU_SOCK");
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    size_t len = strlen(name); if (len > sizeof a.sun_path - 2) len = sizeof a.sun_path - 2;
    memcpy(a.sun_path + 1, name, len);  // (the abstract namespace: a leading 0, no file)
    socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len);
    // The app binds the helper's service after unpacking QNN: the process may not be listening yet
    int err = 0;
    for (double t0 = now_ms(); now_ms() - t0 < 10000; usleep(50000)) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (fd < 0) { err = errno; break; }
        if (!connect(fd, (struct sockaddr *)&a, al)) {
            // An abstract name is anyone's to take: our buffers go to our own app's process only
            struct ucred cr; socklen_t cl = sizeof cr;
            if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) && cr.uid == getuid()) return fd;
            close(fd);
            snprintf(why, n, "the NPU helper's socket %s belongs to another app", name);
            return -1;
        }
        err = errno;
        close(fd);
    }
    snprintf(why, n, "the NPU helper (socket %s) did not answer in 10 s (errno %d)", name, err);
    return -1;
}

bool npu_ask(int fd, void *msg, size_t len, const int *fds, int nfd, s2_reply *r, char *why, size_t n) {
    memset(r, 0, sizeof *r);
    if (fd < 0 || len < sizeof(s2_hdr) || nfd < 0 || nfd > 2 * S2_NSLOT) { snprintf(why, n, "a bad request to the NPU helper"); return false; }
    ((s2_hdr *)msg)->proto = S2NSR_PROTO;
    struct iovec iov = {msg, len};
    char cbuf[CMSG_SPACE(sizeof(int) * 2 * S2_NSLOT)]; memset(cbuf, 0, sizeof cbuf);
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1};
    if (nfd) {
        mh.msg_control = cbuf; mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfd);
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
    }
    if (sendmsg(fd, &mh, MSG_NOSIGNAL) != (ssize_t)len) { snprintf(why, n, "the NPU helper's connection failed (errno %d)", errno); return false; }
    for (;;) {
        union { s2_hdr h; s2_reply r; s2_log l; } m;
        ssize_t k = recv(fd, &m, sizeof m, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { snprintf(why, n, "the NPU helper did not answer in time"); return false; }
        if (k == (ssize_t)sizeof m.l && m.h.type == S2_LOG) {  // (QNN's warnings, ahead of the reply)
            m.l.text[sizeof m.l.text - 1] = 0;
            LOG("[npu] helper%s: %s\n", m.l.red ? " error" : "", m.l.text);
            continue;
        }
        if (k != (ssize_t)sizeof m.r || m.h.type != S2_REPLY) {
            snprintf(why, n, "the NPU helper's process ended (its log: logcat, tag s2nsr)");
            return false;
        }
        *r = m.r;
        r->text[sizeof r->text - 1] = 0; r->provider[sizeof r->provider - 1] = 0; r->power[sizeof r->power - 1] = 0;
        if (!r->ok) snprintf(why, n, "%s", r->text[0] ? r->text : "the NPU helper refused");
        return r->ok != 0;
    }
}

// From here on a reply that takes longer than ms is a failure (0: no limit). The connection is of no use after one
void npu_timeout(int fd, int ms) {
    struct timeval t = {.tv_sec = ms / 1000, .tv_usec = ms % 1000 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
}

bool npu_hello(int fd, s2_reply *r, char *why, size_t n) {
    s2_hello m; memset(&m, 0, sizeof m); m.h.type = S2_HELLO;
    const char *dir = env("LARECOMP_NPU_DIR"), *power = env("LARECOMP_NPU_POWER"), *sharp = env("LARECOMP_S2NSR_SHARP");
    const char *weights = env("LARECOMP_S2NSR_WEIGHTS"), *net = env("LARECOMP_S2NSR_NET");
    if (!dir) { memset(r, 0, sizeof *r); snprintf(why, n, "LARECOMP_NPU_DIR (QNN's libraries) is not set"); return false; }
    snprintf(m.libdir, sizeof m.libdir, "%s", dir);
    // nom: on an Adreno 830 with S2NSR and S2NFG, 56.7 fps against burst's 54.5 and less GPU time in all four places measured; the NPU
    // takes 2.3 ms a run instead of 1.6, which the frame has room for (the phone shares one power budget)
    snprintf(m.power, sizeof m.power, "%s", power ? power : "nom");
    if (weights) snprintf(m.weights, sizeof m.weights, "%s", weights);  // (none: the sharpening alone)
    m.net = net && (net[0] == 's' || net[0] == 'm' || net[0] == 'l') && strcmp(net, "sharpen") ? net[0] : 0;
    m.sharp = sharp ? (float)atof(sharp) : 0.5f;
    // (both features send S2NSR's settings: the helper keeps what the first session to arrive brought)
    return npu_ask(fd, &m, sizeof m, NULL, 0, r, why, n);
}

// ---------- the shared buffers ----------
// The NDK gives no call for a hardware buffer's descriptor: it is taken from the handle AHardwareBuffer_sendHandleToUnixSocket writes (SCM_RIGHTS)
static int handle_fds(AHardwareBuffer *b, int *fds, int max) {
    int sv[2], n = -1;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) return -1;
    if (!AHardwareBuffer_sendHandleToUnixSocket(b, sv[0])) {
        char data[4096];
        union { char c[CMSG_SPACE(sizeof(int) * 128)]; struct cmsghdr align; } ctl;
        struct iovec io = {data, sizeof data};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = ctl.c, .msg_controllen = sizeof ctl.c};
        ssize_t r;
        do r = recvmsg(sv[1], &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT); while (r < 0 && errno == EINTR);
        if (r >= 0) {
            n = 0;
            for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
                if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
                int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)), got[128];
                memcpy(got, CMSG_DATA(c), (size_t)k * sizeof(int));
                for (int i = 0; i < k; i++) { if (n < max) fds[n++] = got[i]; else close(got[i]); }
            }
        }
    }
    close(sv[0]); close(sv[1]);
    return n;
}

// The descriptor of the buffer's data (the caller's to close), -1 with the reason in why. A handle may carry others (a metadata region): the data's is the one
// whose own shared map shows a mark written through the buffer's lock, and shows it change
static int data_fd(AHardwareBuffer *b, size_t size, uint64_t cpu, char *why, size_t whyn) {
    void *lk = NULL;
    int fds[16], nf, hit = -1;
    if (AHardwareBuffer_lock(b, cpu, -1, NULL, &lk) || !lk) { snprintf(why, whyn, "the hardware buffer could not be locked"); return -1; }
    volatile uint64_t *m0 = lk, *m1 = (volatile uint64_t *)((char *)lk + size - 8);
    uint64_t a = 0x5eed1234abcd0000ull ^ (uint64_t)(uintptr_t)lk ^ (uint64_t)size, c = ~a;
    *m0 = a; *m1 = c;
    if ((nf = handle_fds(b, fds, 16)) < 0) snprintf(why, whyn, "the hardware buffer's handle could not be read (errno %d)", errno);
    else if (!nf) snprintf(why, whyn, "the hardware buffer's handle has no descriptor");
    else {
        for (int i = 0; i < nf && hit < 0; i++) {
            void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fds[i], 0);
            if (p == MAP_FAILED) continue;
            volatile uint64_t *q0 = p, *q1 = (volatile uint64_t *)((char *)p + size - 8);
            if (*q0 == a && *q1 == c) { *m0 = a + 1; if (*q0 == a + 1) { *q1 = c + 1; if (*m1 == c + 1) hit = i; } }
            munmap(p, size);
        }
        if (hit < 0) snprintf(why, whyn, "none of the handle's %d descriptors maps the hardware buffer's data", nf);
        for (int i = 0; i < nf; i++) if (i != hit) close(fds[i]);
    }
    *m0 = 0; *m1 = 0;
    AHardwareBuffer_unlock(b, NULL);
    return hit < 0 ? -1 : fds[hit];
}

static void buf_drop(NpuBuf *b, size_t size) {
    if (b->mapped) munmap(b->mapped, size);
    if (b->fd >= 0) close(b->fd);
    if (b->buf) vkDestroyBuffer(g_vk.dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(g_vk.dev, b->mem, NULL);
    if (b->ahb) AHardwareBuffer_release(b->ahb);
    *b = (NpuBuf){.fd = -1};
}

bool npu_buf_new(NpuBuf *b, size_t size, char *why, size_t n) {
    *b = (NpuBuf){.fd = -1};
    if (size < 16 || size > 0x7fffffffu) { snprintf(why, n, "no hardware buffer has %zu bytes", size); return false; }
    // A device call of an extension that was not enabled has no address: without it nothing below may be called
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID props = g_vk.dev ? (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
        vkGetDeviceProcAddr(g_vk.dev, "vkGetAndroidHardwareBufferPropertiesANDROID") : NULL;
    if (!props) { snprintf(why, n, "VK_ANDROID_external_memory_android_hardware_buffer is not enabled on the device"); return false; }
    const uint64_t cpu = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    AHardwareBuffer_Desc d = {.width = (uint32_t)size, .height = 1, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_BLOB,
                              .usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | cpu};
    AHardwareBuffer *ahb = NULL;
    int ar = AHardwareBuffer_allocate(&d, &ahb);
    if (ar || !ahb) { snprintf(why, n, "AHardwareBuffer_allocate of %zu bytes failed (%d)", size, ar); return false; }
    b->ahb = ahb;
    if ((b->fd = data_fd(ahb, size, cpu, why, n)) < 0) goto fail;
    VkExternalMemoryBufferCreateInfo ei = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ei, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkResult r = vkCreateBuffer(g_vk.dev, &bi, NULL, &b->buf);
    if (r) { snprintf(why, n, "vkCreateBuffer for a hardware buffer failed (%d)", r); goto fail; }
    VkAndroidHardwareBufferPropertiesANDROID hp = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    r = props(g_vk.dev, ahb, &hp);
    if (r || !hp.memoryTypeBits || hp.allocationSize < size) {
        snprintf(why, n, "the driver's properties of the hardware buffer: result %d, memory types %#x, %llu bytes for %zu", r, hp.memoryTypeBits,
                 (unsigned long long)hp.allocationSize, size);
        goto fail;
    }
    VkImportAndroidHardwareBufferInfoANDROID im = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .buffer = ahb};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &im, .allocationSize = hp.allocationSize,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(hp.memoryTypeBits)};
    if ((r = vkAllocateMemory(g_vk.dev, &ai, NULL, &b->mem))) { snprintf(why, n, "the hardware buffer's import failed (vkAllocateMemory %d)", r); goto fail; }
    if ((r = vkBindBufferMemory(g_vk.dev, b->buf, b->mem, 0))) { snprintf(why, n, "vkBindBufferMemory on the imported memory failed (%d)", r); goto fail; }
    void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (map == MAP_FAILED) { snprintf(why, n, "the hardware buffer's map failed (errno %d)", errno); goto fail; }
    b->mapped = map;
    b->size = size;
    return true;
fail:
    buf_drop(b, size);
    return false;
}

void npu_buf_free(NpuBuf *b) {
    if (b && b->size) buf_drop(b, b->size);  // (size is set only on a whole buffer: a zeroed struct's fd 0 is not ours to close)
}
#endif
