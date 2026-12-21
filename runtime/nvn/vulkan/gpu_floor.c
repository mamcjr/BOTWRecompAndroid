// GPU clock floor through the kernel driver (KGSL) for Turnip on Adreno. Ported from TOTKRecompAndroid's gpu_floor.c
// (same author, MIT) and extended with the "beat" below; the idea of the beat is Peanuts Native's (GPL-3.0-or-later; its
// code was read for the kernel ABI and the idea only, this is written here).
//
// Why a floor: Turnip has no VK_QCOM_queue_perf_hint, and the ADPF session (platform/android.c) does not raise the GPU
// clock. When the game waits on the GPU for each frame (BOTW does: frame N+1 is not submitted before N's GPU work ends),
// a GPU that idles between frames lets its clock drop, and the next frame then costs more GPU time (the "clock trap").
//
// The constraint. IOCTL_KGSL_SETPROPERTY KGSL_PROP_PWR_CONSTRAINT {KGSL_CONSTRAINT_PWRLEVEL, context, level}: level 1 =
// the highest clock, 2-100 = a floor at that % of it (GMU DCVS, the Adreno 8xx; host-DCVS kernels take only 1). A
// descriptor may set it only on contexts it owns, so Turnip's contexts are those this process's /dev/kgsl-3d0 descriptors
// own after vkCreateDevice and did not own before (one per VkQueue); the ownership test is the same ioctl with
// KGSL_CONSTRAINT_NONE. The rule reaches the GMU only while the context is registered, so it is sent again every 30
// frames.
//
// The beat. On recent kernels (host DCVS: the Adreno 830 of the POCO F7 Ultra, 2026-11-23 - the kernel took the constraint
// and the clock did not move) the constraint is applied only to commands of a context created with
// KGSL_CONTEXT_PWR_CONSTRAINT (0x800) or carrying that flag, and Turnip sets neither. So this file opens a descriptor of
// its own, creates a context with the flag, puts the constraint on it, and submits one CP_NOP there (from the render
// thread, at most every 8 ms, from the submissions). Each submission applies the constraint device-wide; the kernel
// holds the clock until the command has retired and its idle interval has passed (~80 ms), so the floor lapses by
// itself when no frames come.
//
// Policy (Video > "GPU clock floor", settings.h gpu_floor): Off (default: the GPU clock dominates the watts, so it
// heats and drains), On (held while frames come), Auto: held while frames miss their deadline (the present interval
// longer than the frame rate's period by 12 %), released after a hold of 300 frames in which none did; if the release is
// followed by misses within 300 frames the next hold doubles (up to 4800), so a frame that needs the clock does not
// oscillate. Binary: host-DCVS kernels take no step in between.
//
// LARECOMP_GPU_FLOOR=0 / 1 / auto (over the setting; a number 2-100: On, as that % of the highest clock where the
//   kernel takes it - GMU DCVS - else the highest).
// LARECOMP_GPU_FLOOR_BEAT=0: no beat (the constraint alone, as TOTK's); LARECOMP_GPU_FLOOR_BEAT_MS=<n>: its period (8).
// LARECOMP_AB=<n>:gpufloor: on (the mode above, On if it is off) on side 1, off on side 0, every n frames.
// LARECOMP_LOG_GPU_FLOOR=1: each change, and the GPU clock every 2 s (every 10 s while the floor is on, whatever the
//   variable). A line "[gpufloor] clock N MHz ... floor 0/1" is what the phone A/B reads.
// Anything that fails (no /dev/kgsl-3d0, a refused ioctl, not Turnip) is logged once and leaves the floor off.
#ifdef __ANDROID__
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "vk.h"
#include "../../platform.h"
#include "../../rt.h"
#include "../../settings.h"

// msm_kgsl.h (uapi), the parts used here
struct kgsl_dc { unsigned int type, context_id; void *data; size_t size; };
struct kgsl_gp { unsigned int type; void *value; size_t sizebytes; };
struct kgsl_ctx_create { unsigned int flags, id; };
struct kgsl_mem_alloc { unsigned int id, flags; size_t size, mmapsize; unsigned long gpuaddr, pad[2]; };
struct kgsl_cmd_obj { uint64_t offset, gpuaddr, size; unsigned int flags, id; };
struct kgsl_gpu_cmd {
    uint64_t flags, cmdlist;
    unsigned int cmdsize, numcmds;
    uint64_t objlist;
    unsigned int objsize, numobjs;
    uint64_t synclist;
    unsigned int syncsize, numsyncs, context_id, timestamp;
};
#define KGSL_IOCTL_SETPROPERTY _IOW(0x09, 0x32, struct kgsl_gp)
#define KGSL_IOCTL_CTX_CREATE _IOWR(0x09, 0x13, struct kgsl_ctx_create)
#define KGSL_IOCTL_MEM_ALLOC _IOWR(0x09, 0x34, struct kgsl_mem_alloc)
#define KGSL_IOCTL_GPU_COMMAND _IOWR(0x09, 0x4A, struct kgsl_gpu_cmd)
#define KGSL_PROP_PWR_CONSTRAINT 0x12
#define KGSL_CTX_NO_GMEM_ALLOC 0x2u
#define KGSL_CTX_PREAMBLE 0x10u
#define KGSL_CTX_PWR_CONSTRAINT 0x800u
#define KGSL_CMDLIST_IB 0x1u
#define CP_NOP_PACKET 0x70108000u  // type-7 packet, CP_NOP, no payload, parity bits included
enum { KG_FDS = 4, KG_IDS = 1024, KG_CTX = 8 };

static int kg_fd[KG_FDS], kg_nfd;
static uint8_t kg_own[KG_FDS][KG_IDS / 8];
static int was_fd[KG_FDS], was_n;
static uint8_t was_own[KG_FDS][KG_IDS / 8];
static struct { int fd; unsigned id; } kg[KG_CTX];
static int kg_n, kg_host, is_turnip;

static int ioc(int fd, unsigned long req, void *arg) {
    int r;
    do r = ioctl(fd, req, arg);
    while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r < 0 ? -errno : 0;
}

static int kg_set(int fd, unsigned id, int type, unsigned level) {
    unsigned lv = level;
    struct kgsl_dc c = {(unsigned)type, id, &lv, sizeof lv};
    struct kgsl_gp g = {KGSL_PROP_PWR_CONSTRAINT, &c, sizeof c};
    return ioc(fd, KGSL_IOCTL_SETPROPERTY, &g);
}

static void kg_scan(void) {  // this process's descriptors on /dev/kgsl-3d0 and the context ids each owns
    kg_nfd = 0;
    DIR *d = opendir("/proc/self/fd");
    if (!d) return;
    struct dirent *de;
    char path[64], to[64];
    while ((de = readdir(d)) && kg_nfd < KG_FDS) {
        int fd = atoi(de->d_name);
        if (fd <= 2) continue;
        snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
        ssize_t n = readlink(path, to, sizeof to - 1);
        if (n <= 0) continue;
        to[n] = 0;
        if (!strncmp(to, "/dev/kgsl-3d", 12)) kg_fd[kg_nfd++] = fd;
    }
    closedir(d);
    for (int i = 0; i < kg_nfd; i++) {
        memset(kg_own[i], 0, sizeof kg_own[i]);
        for (unsigned id = 1; id < KG_IDS; id++)
            if (!kg_set(kg_fd[i], id, 0, 0)) kg_own[i][id / 8] |= (uint8_t)(1u << (id % 8));
    }
}

// ---- the policy's inputs: the mode (-1: the setting), 0 off, 1 on, 2 auto; pct: the level asked by a number
static int env_mode(int *pct) {
    static int mode = -2, p = 100;
    if (mode == -2) {
        const char *e = getenv("LARECOMP_GPU_FLOOR");
        if (!e || !*e) mode = -1;
        else if (!strcmp(e, "auto")) mode = 2;
        else {
            int v = atoi(e);
            mode = v <= 0 ? 0 : 1;
            if (v >= 2) p = v > 100 ? 100 : v;
        }
    }
    *pct = p;
    return mode;
}

static bool log_on(void) {
    static int v = -1;
    if (v < 0) v = getenv("LARECOMP_LOG_GPU_FLOOR") && atoi(getenv("LARECOMP_LOG_GPU_FLOOR"));
    return v;
}

// Bound the optional heartbeat interval: malformed values fall back to the
// default, while zero/negative and huge values cannot cause per-submit hammering
// or effectively disable the heartbeat through unsigned conversion.
static int beat_interval_ms(void) {
    const char *e = getenv("LARECOMP_GPU_FLOOR_BEAT_MS");
    if (!e || !*e) return 8;
    errno = 0;
    char *end = NULL;
    long value = strtol(e, &end, 10);
    if (errno || end == e || *end) return 8;
    if (value < 4) return 4;
    if (value > 1000) return 1000;
    return (int)value;
}

// ---- the beat: a kernel context of its own with KGSL_CONTEXT_PWR_CONSTRAINT and one CP_NOP now and then
static pthread_mutex_t beat_mu = PTHREAD_MUTEX_INITIALIZER;
static int beat_state;  // 0 not set up, 1 ready, -1 off (failed, or switched off)
static int beat_fd = -1;
static unsigned beat_ctx, beat_buf_id;
static uint64_t beat_va, beat_last, beat_count, beat_fail;
static _Atomic int beat_wanted;  // (the game thread's policy: the render thread's submissions beat while it is set)
static int beat_level = -1;      // (the constraint on the beat context: its level)

static bool beat_enabled(void) {
    const char *e = getenv("LARECOMP_GPU_FLOOR_BEAT");
    return !e || atoi(e) != 0;
}

static int beat_setup(void) {  // (beat_mu held)
    if (!beat_enabled()) {
        LOG("[gpufloor] beat: off (LARECOMP_GPU_FLOOR_BEAT=0)\n");
        return -1;
    }
    beat_fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (beat_fd < 0) {
        LOG("[gpufloor] beat: /dev/kgsl-3d0 not opened (%d): off\n", errno);
        return -1;
    }
    struct kgsl_ctx_create c = {KGSL_CTX_NO_GMEM_ALLOC | KGSL_CTX_PREAMBLE | KGSL_CTX_PWR_CONSTRAINT, 0};
    int r = ioc(beat_fd, KGSL_IOCTL_CTX_CREATE, &c);
    if (r) {
        LOG("[gpufloor] beat: no kernel context (%d): off\n", r);
        goto fail;
    }
    beat_ctx = c.id;
    struct kgsl_mem_alloc a = {0};
    a.size = 4096;
    r = ioc(beat_fd, KGSL_IOCTL_MEM_ALLOC, &a);
    if (r || !a.gpuaddr) {
        LOG("[gpufloor] beat: no command buffer (%d): off\n", r);
        goto fail;
    }
    beat_buf_id = a.id;
    beat_va = a.gpuaddr;
    void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, beat_fd, (off_t)a.id << 12);
    if (m == MAP_FAILED) {
        LOG("[gpufloor] beat: the command buffer is not mapped (%d): off\n", errno);
        goto fail;
    }
    for (int i = 0; i < 4; i++) ((volatile uint32_t *)m)[i] = CP_NOP_PACKET;
    munmap(m, 4096);
    r = kg_set(beat_fd, beat_ctx, 1, 1);
    if (r) {
        LOG("[gpufloor] beat: the constraint was refused (%d): off\n", r);
        goto fail;
    }
    beat_level = 1;
    LOG("[gpufloor] beat: kernel context %u with KGSL_CONTEXT_PWR_CONSTRAINT, one CP_NOP at most every %d ms\n", beat_ctx,
        beat_interval_ms());
    return 1;
fail:
    close(beat_fd);  // (closing the descriptor destroys its context and frees its memory)
    beat_fd = -1;
    return -1;
}

void vk_gpu_floor_beat(void) {  // (exec.c, each submission, on the render thread)
    if (!atomic_load_explicit(&beat_wanted, memory_order_relaxed) || beat_state < 0) return;
    static int ms;
    if (!ms) ms = beat_interval_ms();
    uint64_t now = plat_now_ns();
    if (beat_state && now - beat_last < (uint64_t)ms * 1000000ull) return;
    pthread_mutex_lock(&beat_mu);
    if (!beat_state) beat_state = beat_setup();
    if (beat_state > 0) {
        struct kgsl_cmd_obj o = {0, beat_va, 4, KGSL_CMDLIST_IB, beat_buf_id};
        struct kgsl_gpu_cmd gc = {0};
        gc.flags = KGSL_CTX_PWR_CONSTRAINT;
        gc.cmdlist = (uint64_t)(uintptr_t)&o;
        gc.cmdsize = sizeof o;
        gc.numcmds = 1;
        gc.context_id = beat_ctx;
        int r = ioc(beat_fd, KGSL_IOCTL_GPU_COMMAND, &gc);
        beat_last = now;
        if (r) {
            if (++beat_fail <= 4) LOG("[gpufloor] beat: submission refused (%d)%s\n", r, beat_fail >= 4 ? ": off" : "");
            if (beat_fail >= 4) beat_state = -1;
        } else if (++beat_count == 1)
            LOG("[gpufloor] beat: first command submitted (timestamp %u)\n", gc.timestamp);
    }
    pthread_mutex_unlock(&beat_mu);
}

// ---- Turnip's own contexts (the constraint alone)
void vk_gpu_floor_before(bool turnip) {  // (device.c, right before vkCreateDevice)
    is_turnip = turnip;
    if (!turnip) return;
    kg_scan();
    was_n = kg_nfd;
    memcpy(was_fd, kg_fd, sizeof kg_fd);
    memcpy(was_own, kg_own, sizeof kg_own);
}

void vk_gpu_floor_after(void) {  // (device.c, right after vkCreateDevice)
    if (!is_turnip) return;
    kg_scan();
    kg_n = 0;
    for (int i = 0; i < kg_nfd; i++) {
        int w = -1;
        for (int j = 0; j < was_n; j++)
            if (was_fd[j] == kg_fd[i]) w = j;
        for (unsigned id = 1; id < KG_IDS && kg_n < KG_CTX; id++)
            if ((kg_own[i][id / 8] >> (id % 8) & 1) && !(w >= 0 && (was_own[w][id / 8] >> (id % 8) & 1))) {
                kg[kg_n].fd = kg_fd[i];
                kg[kg_n].id = id;
                kg_n++;
            }
    }
    if (kg_n) {  // the level form the kernel takes: 2-100 % with GMU DCVS, else -EINVAL and only 1 (the highest)
        kg_host = kg_set(kg[0].fd, kg[0].id, 1, 50) == -EINVAL;
        kg_set(kg[0].fd, kg[0].id, 0, 0);
    }
    char b[96];
    size_t o = 0;
    b[0] = 0;
    for (int k = 0; k < kg_n && o < sizeof b; k++) o += (size_t)snprintf(b + o, sizeof b - o, "%s%u", k ? "," : "", kg[k].id);
    if (kg_n)
        LOG("[gpufloor] KGSL: Turnip's kernel context%s %s (%d descriptor%s; %s)\n", kg_n > 1 ? "s" : "", b, kg_nfd,
            kg_nfd == 1 ? "" : "s", kg_host ? "host DCVS: highest clock only, applied through the beat" : "GMU DCVS: floor in % of the highest clock");
    else
        LOG("[gpufloor] KGSL: %s (the beat's context alone)\n", kg_nfd ? "no kernel context of the device's own" : "no /dev/kgsl-3d0 descriptor");
}

// ---- the clock
static int gpu_clock_mhz(void) {  // (-1 when the app may not read it)
    static const char *const paths[] = {"/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", "/sys/class/kgsl/kgsl-3d0/gpuclk",
                                        "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/cur_freq"};
    static int fd = -2;
    if (fd == -2) {
        fd = -1;
        for (size_t i = 0; i < sizeof paths / sizeof *paths && fd < 0; i++) fd = open(paths[i], O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0) return -1;
    char b[32];
    ssize_t n = pread(fd, b, sizeof b - 1, 0);
    if (n <= 0) return -1;
    b[n] = 0;
    unsigned long long v = strtoull(b, NULL, 10);
    return (int)(v >= 1000000ull ? v / 1000000ull : v);  // (Hz; a bare MHz is left as it is)
}

// ---- the frame's policy, each present on the game thread
void vk_gpu_floor_frame(uint64_t frame) {
    if (!is_turnip) return;
    extern int vk_ab(const char *what);
    extern uint64_t framepace_period_ns(void);
    int pct = 100, mode = env_mode(&pct);
    if (mode < 0) mode = g_settings.gpu_floor;
    int ab = vk_ab("gpufloor");
    if (ab == 0) mode = 0;
    else if (ab == 1 && mode == 0) mode = 1;

    // frames that missed their deadline (a present interval over the period by 12 %; a stall of 250 ms or more, a load
    // or a pause, does not count)
    static uint64_t last_ns, hold_until, dropped_at, hold = 300, misses_win;
    static unsigned win_n, win_miss;
    static int boost, cur_mode = -1;
    uint64_t now = plat_now_ns();
    if (last_ns && mode == 2) {
        uint64_t dt = now - last_ns, period = framepace_period_ns();
        bool miss = dt > period + period / 8 && dt < 250000000ull;
        win_n++;
        win_miss += miss;
        if (miss) misses_win++;
        if (win_n == 20) {
            bool bad = win_miss >= 6;
            if (!boost && bad) {
                boost = 1;
                if (dropped_at && frame - dropped_at < 300 && hold < 4800) hold *= 2;  // (the release did not hold)
                else if (!dropped_at || frame - dropped_at >= 300) hold = 300;
                hold_until = frame + hold;
            } else if (boost && win_miss) {
                hold_until = frame + hold;  // (still missing: not yet)
            }
            win_n = win_miss = 0;
        }
        if (boost && frame >= hold_until) boost = 0, dropped_at = frame;
    }
    last_ns = now;
    if (mode != 2) boost = 0, win_n = win_miss = 0;
    bool want = mode == 1 || (mode == 2 && boost);

    if (mode != cur_mode || want != (bool)atomic_load(&beat_wanted)) {
        if (log_on() || mode != cur_mode)
            LOG("[gpufloor] mode %s, floor %s%s (frame %llu)\n", mode == 0 ? "off" : mode == 1 ? "on" : "auto", want ? "on" : "off",
                mode == 2 && boost ? " (frames missing their deadline)" : "", (unsigned long long)frame);
        cur_mode = mode;
    }
    atomic_store_explicit(&beat_wanted, want, memory_order_relaxed);

    // Turnip's own contexts: the constraint, sent again every 30 frames
    static int cur = -1;
    static uint64_t sent;
    int s = want ? pct : 0;
    bool again = s > 0 && (frame >= sent + 30 || frame < sent);
    if (kg_n && (s != cur || again)) {
        sent = frame;
        int bad = 0;
        for (int k = 0; k < kg_n; k++) {
            int r = s <= 0 ? kg_set(kg[k].fd, kg[k].id, 0, 0)
                           : kg_set(kg[k].fd, kg[k].id, 1, s >= 100 || kg_host ? 1u : (unsigned)(s < 2 ? 2 : s));
            if (r) bad = r;
        }
        if (bad && cur != s) LOG("[gpufloor] constraint %d %% on Turnip's contexts: %d\n", s, bad);
    }
    cur = s;

    // the clock: every 10 s while the floor is on (every 2 s with LARECOMP_LOG_GPU_FLOOR=1)
    static uint64_t last_log;
    uint64_t every = log_on() ? 2000000000ull : 10000000000ull;
    if ((want || log_on() || mode != 0) && now - last_log >= every) {
        last_log = now;
        LOG("[gpufloor] clock %d MHz, floor %d (mode %s), %llu frames missed in all, %llu beats%s\n", gpu_clock_mhz(), want,
            mode == 0 ? "off" : mode == 1 ? "on" : "auto", (unsigned long long)misses_win, (unsigned long long)beat_count,
            beat_state < 0 ? ", beat off" : "");
    }
}
#endif
