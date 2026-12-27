// Android host layer (runtime/platform.h), arm64. Based on linux.c; what differs:
// - the guest window goes wherever the app process has room (android/common/guest_window.h) instead of a fixed
//   address: an app process is forked from the zygote, with its libraries already mapped, and can't re-exec itself;
// - stdout / stderr go to logcat (tag BOTWRecompAndroid);
// - no execinfo: backtraces through the unwinder; no re-exec.
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
#include <unwind.h>

#include "../input_bind.h"
#include "../paths.h"
#include "../platform.h"
#include "../rt.h"
#include "cpu_topo.h"
#include "../../android/common/guest_window.h"

uint64_t g_guest_lo;  // the window's start (rt.h GUEST_LO), set by plat_reserve_guest before main()

// ---- the log in a file as well (Settings > Prelaunch > Driver compatibility, to send with a report; from
// LASRecompAndroid): botwrecomp-log.txt in the folder the player picked (BOTWRecompAndroidActivity.openLog, the run
// before's kept beside it), else <data root>/botwrecomp.log (Android lets only adb read there). The first lines (before
// the setting is read, or a later switch on) wait in a buffer, so the file starts with the driver's and the GPU's lines.
static pthread_mutex_t g_logf_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_logf;
static bool g_logf_in_folder;               // g_logf is in the picked folder (else the data root)
static bool g_folder_started, g_root_started;  // this run's file was made there (a later switch on appends)
static char g_early[64 << 10];
static size_t g_early_n;
// The picked folder's file is closed and opened again (append) every LOG_SYNC_S seconds after lines went in, when the
// app goes to the background (nativeLogSync), and before a crash's message or a quit: some document providers write the
// file out only when it is closed (#634: HarmonyOS's Android layer left botwrecomp-log.txt at 0 KB). Lines logged while
// it is reopened - or while a refused reopen waits for the next try - go to g_gap.
#define LOG_SYNC_S 10
static bool g_logf_want;                     // the setting (android_log_file), applied after a reopen in progress
static bool g_logf_dirty;                    // lines went into the picked folder's file since it was opened
static bool g_logf_reopening, g_logf_retry;  // a reopen in progress / the last one refused: lines go to g_gap
static int g_logf_fails;                     // reopens refused in a row (3: the data root's file instead)
static char g_gap[32 << 10];
static size_t g_gap_n;
static unsigned g_gap_dropped;

static void log_keep(char *buf, size_t cap, size_t *n, const char *stamp, size_t sn, const char *line, size_t ln) {
    if (*n + sn + ln + 1 > cap) return;
    memcpy(buf + *n, stamp, sn);
    memcpy(buf + *n + sn, line, ln);
    *n += sn + ln;
    buf[(*n)++] = '\n';
}

static void log_file_line(const char *line) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);
    char stamp[24];
    int sn = snprintf(stamp, sizeof stamp, "%02d:%02d:%02d.%03ld ", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
    size_t ln = strlen(line);
    pthread_mutex_lock(&g_logf_lock);
    if (g_logf) {
        fprintf(g_logf, "%s%s\n", stamp, line);
        fflush(g_logf);
        g_logf_dirty = true;
    } else if (g_logf_reopening || g_logf_retry) {
        size_t before = g_gap_n;
        log_keep(g_gap, sizeof g_gap, &g_gap_n, stamp, (size_t)sn, line, ln);
        if (g_gap_n == before) g_gap_dropped++;
    } else if (!g_folder_started && !g_root_started) {
        log_keep(g_early, sizeof g_early, &g_early_n, stamp, (size_t)sn, line, ln);
    }
    pthread_mutex_unlock(&g_logf_lock);
}

// The phone's own vibration motor (BOTWRecompAndroidActivity.vibrateDevice): amplitude 1-255 for ms, 0 stops it.
// From the SDL thread (hle/input.c input_rumble_apply).
void plat_vibrate(int amplitude, int ms) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = (*env)->GetObjectClass(env, act);
    static jmethodID m;
    if (!m) m = (*env)->GetStaticMethodID(env, c, "vibrateDevice", "(II)V");
    if (m) (*env)->CallStaticVoidMethod(env, c, m, (jint)amplitude, (jint)ms);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
}

// The game itself runs (true: after Play, before boot) or is back on the start screen / over (false): the activity's
// GameKeepAlive foreground service follows (BOTWRecompAndroidActivity.gameRunning). From main().
void plat_game_running(bool on) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, "gameRunning", "(Z)V");
    if (m) (*env)->CallStaticVoidMethod(env, c, m, (jboolean)on);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
}

// Wi-Fi multicast lock (BOTWRecompAndroidActivity.setMulticastLock): needed to receive the co-op rooms' UDP broadcast
// beacons (runtime/coop_net.c coop_net_discover, declared there). Any thread.
void plat_multicast_lock(bool on) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, "setMulticastLock", "(Z)V");
    if (m) (*env)->CallStaticVoidMethod(env, c, m, (jboolean)on);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
}

// Wi-Fi lock (BOTWRecompAndroidActivity.setWifiLock) while a co-op room is on. From coop_net.c's own thread.
void plat_wifi_lock(bool on) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, "setWifiLock", "(Z)V");
    if (m) (*env)->CallStaticVoidMethod(env, c, m, (jboolean)on);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
}

// The fastest refresh rate the screen offers at its current resolution (BOTWRecompAndroidActivity.maxRefreshRate;
// SDL registers only the current mode): 0 unknown.
float plat_max_refresh_hz(void) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return 0;
    float hz = 0;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, "maxRefreshRate", "()F");
    if (m) hz = (*env)->CallStaticFloatMethod(env, c, m);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); hz = 0; }
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
    return hz;
}

// BOTWRecompAndroidActivity.openLog / closeLog. openLog's descriptor stays the activity's (its ParcelFileDescriptor is
// kept open there, so the provider hears of the close): the file here writes to a dup of it, closed before closeLog.
static int log_java(const char *name, const char *sig, bool first) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return -1;
    int fd = -1;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, name, sig);
    if (m && sig[1] == 'Z') fd = (*env)->CallStaticIntMethod(env, c, m, (jboolean)first);
    else if (m) (*env)->CallStaticVoidMethod(env, c, m);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); fd = -1; }
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
    return fd;
}

static FILE *picked_folder_log(bool first) {  // NULL without a usable folder
    int fd = log_java("openLog", "(Z)I", first);
    int own = fd >= 0 ? fcntl(fd, F_DUPFD_CLOEXEC, 0) : -1;  // (close-on-exec: a spawned child would hold the file open)
    FILE *f = own >= 0 ? fdopen(own, "a") : NULL;
    if (own >= 0 && !f) close(own);
    if (f) fseek(f, 0, SEEK_END);  // (a provider that couldn't open it for appending gave "rw")
    else if (fd >= 0) log_java("closeLog", "()V", false);
    return f;
}

static void picked_folder_close(FILE *f) {
    fclose(f);
    log_java("closeLog", "()V", false);
}

// This run's log so far into a new file: the data root's file when there is one (the folder was picked later), else
// the lines kept from the start
static void log_file_begin(FILE *f, const char *root_file) {
    FILE *src = g_root_started ? fopen(root_file, "r") : NULL;
    if (src) {
        char b[16384];
        for (size_t n; (n = fread(b, 1, sizeof b, src)) > 0;) fwrite(b, 1, n, f);
        fclose(src);
    } else {
        fwrite(g_early, 1, g_early_n, f);
    }
    fflush(f);
}

// The data root's file (<data root>/botwrecomp.log, the run before's kept as botwrecomp-previous.log), for this run
static FILE *root_log_open(bool begin) {
    char root[1100], root_prev[1100];
    snprintf(root, sizeof root, "%s/botwrecomp.log", rt_data_root());
    snprintf(root_prev, sizeof root_prev, "%s/botwrecomp-previous.log", rt_data_root());
    if (!g_root_started) rename(root, root_prev);  // (a crash's log survives the next start)
    FILE *f = fopen(root, g_root_started ? "a" : "w");
    if (f && begin && !g_root_started) log_file_begin(f, root);
    g_root_started |= f != NULL;
    return f;
}

static void gap_flush(FILE *f) {  // (g_logf_lock held)
    fwrite(g_gap, 1, g_gap_n, f);
    if (g_gap_dropped) fprintf(f, "(%u lines left out here: too many while the log file was being reopened)\n", g_gap_dropped);
    fflush(f);
    g_gap_n = 0, g_gap_dropped = 0;
}

// The picked folder's file closed and opened again, if lines went in since the last time (or the last try was refused).
// Loggers don't wait for the provider meanwhile: their lines go to g_gap. try_lock: from a crash, whose thread may hold
// the lock.
static void log_file_sync(bool try_lock) {
    if (try_lock ? pthread_mutex_trylock(&g_logf_lock) : pthread_mutex_lock(&g_logf_lock)) return;
    if (!g_logf_in_folder || g_logf_reopening || (!g_logf_dirty && !g_logf_retry)) {
        pthread_mutex_unlock(&g_logf_lock);
        return;
    }
    FILE *old = g_logf;
    g_logf = NULL;
    g_logf_reopening = true;
    pthread_mutex_unlock(&g_logf_lock);
    if (old) picked_folder_close(old);
    FILE *f = picked_folder_log(false);
    pthread_mutex_lock(&g_logf_lock);
    g_logf_reopening = false;
    if (!g_logf_want) {  // (switched off meanwhile)
        if (f) picked_folder_close(f);
        g_logf_in_folder = g_logf_retry = false;
        g_gap_n = 0, g_gap_dropped = 0;
    } else if (f) {
        g_logf_dirty = g_gap_n > 0;
        gap_flush(f);
        g_logf = f;
        g_logf_retry = false, g_logf_fails = 0;
    } else if (++g_logf_fails < 3) {
        g_logf_retry = true;  // (again at the next tick; the lines wait)
    } else {  // (the folder went away, or the provider keeps refusing: the rest of the run in the data root's file)
        g_logf_in_folder = g_logf_retry = false;
        g_logf = root_log_open(false);
        if (g_logf) {
            fprintf(g_logf, "(the picked folder's botwrecomp-log.txt couldn't be opened again: the rest of the log is here)\n");
            gap_flush(g_logf);
        }
    }
    pthread_mutex_unlock(&g_logf_lock);
}

// The thread that does it: every LOG_SYNC_S seconds, or at once when woken (nativeLogSync: the app went to the
// background - the activity's thread only wakes it, the provider may take a while)
static pthread_mutex_t g_sync_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_sync_cv = PTHREAD_COND_INITIALIZER;
static bool g_sync_now;

static void *log_sync_loop(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_sync_m);
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += LOG_SYNC_S;
        while (!g_sync_now && pthread_cond_timedwait(&g_sync_cv, &g_sync_m, &until) == 0) {}
        g_sync_now = false;
        pthread_mutex_unlock(&g_sync_m);
        log_file_sync(false);
    }
    return NULL;
}

static void log_sync_start(void) {
    pthread_t t;
    if (!pthread_create(&t, NULL, log_sync_loop, NULL)) {
        pthread_setname_np(t, "log-sync");
        pthread_detach(t);
    }
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeLogSync(JNIEnv *env, jclass c) {
    (void)env, (void)c;
    pthread_mutex_lock(&g_sync_m);
    g_sync_now = true;
    pthread_cond_signal(&g_sync_cv);
    pthread_mutex_unlock(&g_sync_m);
}

// Before a crash's message box and a quit: what was logged reaches the picked folder (the logcat thread gets a moment
// to pass on the last lines first)
static void log_file_final(bool crash) {
    usleep(150000);
    log_file_sync(crash);
}

void android_log_file(bool on) {
    char root[1100];
    snprintf(root, sizeof root, "%s/botwrecomp.log", rt_data_root());
    pthread_mutex_lock(&g_logf_lock);
    g_logf_want = on;
    if (g_logf_reopening) {  // (log_file_sync applies g_logf_want when it's done)
    } else if (!on) {
        if (g_logf && g_logf_in_folder) picked_folder_close(g_logf);
        else if (g_logf) fclose(g_logf);
        g_logf = NULL;
        g_logf_in_folder = g_logf_retry = false;
        g_gap_n = 0, g_gap_dropped = 0;
    } else if (!g_logf || !g_logf_in_folder) {  // (a folder picked while the data root's file is open: it moves)
        if (g_logf) fflush(g_logf);
        FILE *f = picked_folder_log(!g_folder_started);
        if (f) {
            if (!g_folder_started) log_file_begin(f, root);
            if (g_logf) fclose(g_logf);
            g_logf = f;
            g_logf_in_folder = g_folder_started = true;
            g_logf_retry = false, g_logf_fails = 0;
            if (g_gap_n) gap_flush(f);
            static pthread_once_t once = PTHREAD_ONCE_INIT;
            pthread_once(&once, log_sync_start);
        } else if (!g_logf && !g_logf_retry) {
            g_logf = root_log_open(true);
            g_logf_in_folder = false;
        }
    }
    pthread_mutex_unlock(&g_logf_lock);
}

static void log_line(const char *line) {
    __android_log_write(ANDROID_LOG_INFO, "BOTWRecompAndroid", line);
    log_file_line(line);
}

// ---- logcat: the runtime logs with fprintf(stderr), as on the desktop; a thread forwards the lines
// LARECOMP_LOG_FILE=<absolute path>: every line also goes there (logcat drops lines when a debug frame logs thousands)
static void *log_pump(void *arg) {
    int fd = (int)(intptr_t)arg;
    char buf[4096];
    size_t n = 0;
    const char *path = getenv("LARECOMP_LOG_FILE");
    int out = path ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    for (;;) {
        ssize_t r = read(fd, buf + n, sizeof buf - 1 - n);
        if (r <= 0) break;
        if (out >= 0 && write(out, buf + n, (size_t)r) < 0) { close(out); out = -1; }
        n += (size_t)r;
        char *start = buf, *nl;
        while ((nl = memchr(start, '\n', (size_t)(buf + n - start)))) {
            *nl = 0;
            log_line(start);
            start = nl + 1;
        }
        n = (size_t)(buf + n - start);
        memmove(buf, start, n);
        if (n == sizeof buf - 1) {  // (a line longer than the buffer: in pieces)
            buf[n] = 0;
            log_line(buf);
            n = 0;
        }
    }
    return NULL;
}

static void log_to_logcat(void) {
    static bool done;
    if (done) return;
    done = true;
    int p[2];
    if (pipe(p) != 0) return;
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    dup2(p[1], STDOUT_FILENO);
    dup2(p[1], STDERR_FILENO);
    close(p[1]);
    pthread_t t;
    if (pthread_create(&t, NULL, log_pump, (void *)(intptr_t)p[0]) == 0) pthread_detach(t);
}

// ---- guest address space
// Called by runtime/main.c before main() with GUEST_LO / GUEST_HI, while the window has no place yet (GUEST_LO = 0):
// picks one (the lowest 4 GB-aligned free hole above 4 GB and below 2^39) and sets g_guest_lo. Called with a set
// window (it never moves while the process lives), it claims exactly that range, as on Linux.

static bool plat_hugepages_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv("LARECOMP_HUGEPAGES");
        cached = (!e || !*e || atoi(e) != 0) ? 1 : 0;
    }
    return cached != 0;
}

static void plat_advise_hugepage_span(uint64_t lo, uint64_t hi, int *last_rc, int *last_err, uint64_t *advised_bytes) {
    uint64_t a = (lo + 0x1FFFFFull) & ~0x1FFFFFull;
    uint64_t e = hi & ~0x1FFFFFull;
    if (e <= a) return;
#ifdef MADV_HUGEPAGE
    int rc = madvise((void *)(uintptr_t)a, (size_t)(e - a), MADV_HUGEPAGE);
    int err = rc ? errno : 0;
    *last_rc = rc;
    *last_err = err;
    if (!rc && advised_bytes) *advised_bytes += (e - a);
#else
    (void)last_rc; (void)last_err; (void)advised_bytes;
#endif
}

static void plat_advise_hugepage(uint64_t lo, uint64_t hi, bool log_it) {
    if (!plat_hugepages_enabled() || hi <= lo) return;
    uint64_t advised = 0;
    int rc = 0, err = 0;
    plat_advise_hugepage_span(lo, hi, &rc, &err, &advised);
    if (log_it) {
        fprintf(stderr, "[android] hugepage advise %#llx-%#llx: %llu MB (rc=%d, errno=%d)\n",
                (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)(advised >> 20), rc, err);
    }
}

bool plat_reserve_guest(uint64_t lo, uint64_t hi) {
    log_to_logcat();
    if (!g_guest_lo) {
        uint64_t base = gw_reserve(hi - lo, GW_ALIGN, GW_FLOOR, GW_VA_LIMIT);
        if (!base) {
            fprintf(stderr, "FATAL: no room for the guest window (%#llx bytes below 2^39)\n", (unsigned long long)(hi - lo));
            return false;
        }
        g_guest_lo = base;
        plat_advise_hugepage(base, base + (hi - lo), true);
        const char *app = getenv("LARECOMP_APP");  // (the activity: version, versionCode, phone, Android)
        if (app && *app) fprintf(stderr, "BOTWRecompAndroid %s\n", app);
        fprintf(stderr, "[android] guest window %#llx-%#llx\n", (unsigned long long)base, (unsigned long long)(base + hi - lo));
        const char *last = getenv("LARECOMP_LAST_EXIT");  // (the activity: ApplicationExitInfo)
        if (last && *last) fprintf(stderr, "[android] the last run ended: %s\n", last);
        const char *boot = getenv("LARECOMP_BOOT_STATE");
        if (boot && *boot) fprintf(stderr, "[android] %s\n", boot);
        const char *boot_props[] = {"ro.boot.bootreason", "sys.boot.reason"};
        for (unsigned i = 0; i < sizeof boot_props / sizeof *boot_props; i++) {
            char value[PROP_VALUE_MAX] = "";
            if (__system_property_get(boot_props[i], value) > 0)
                fprintf(stderr, "[android] %s: %s\n", boot_props[i], value);
        }
        // The crash report from here on, not only once the game's threads run: a custom driver (RADV on an Xclipse,
        // #234 #345 #383) crashed in the first frames, before the game loaded, and the log just stopped.
        // (The handler is process-wide; the game's threads install it again for their own signal stacks.)
        plat_crash_handler_install();
        return true;
    }
    void *p = mmap((void *)(uintptr_t)lo, hi - lo, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return false;
    if (p != (void *)(uintptr_t)lo) { munmap(p, hi - lo); return false; }
    return true;
}

static uint64_t wt_lo, wt_hi;  // (page write tracking, below)
static uint8_t *wt_state;
static void wt_lock(void);
static void wt_unlock(void);

// Fresh zero pages over the whole window (the old ones are released at once).
bool plat_reset_guest(uint64_t lo, uint64_t hi) {
    if (wt_state && lo < wt_hi && hi > wt_lo) {  // (fresh pages are writable: nothing tracked there any more)
        uint64_t a = lo < wt_lo ? wt_lo : lo, e = hi > wt_hi ? wt_hi : hi;
        wt_lock();
        memset(wt_state + ((a - wt_lo) >> 12), 0, (size_t)((e - a) >> 12));
        wt_unlock();
    }
    return mmap((void *)(uintptr_t)lo, hi - lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED,
                -1, 0) == (void *)(uintptr_t)lo;
}

void plat_commit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

// ---- page write tracking (plat_written_pages), for the copy mode of Qualcomm's driver: there the heap isn't GPU
// memory, so the vertex cache and the texture checks need to know what the CPU wrote (else every vertex and index
// buffer was copied each frame: ~90 MB, ~7 ms of the render thread). Linux has no GetWriteWatch: a page asked about
// is made read-only; the first write to it faults (crash_handler -> wt_fault), marks it written and makes it
// writable again. A page not asked about before counts as written. The OS's own writes into guest memory (pread)
// can't fault - they fail with EFAULT - so those make their pages writable first (plat_write_prepare).
// LARECOMP_NO_WRITE_TRACKING=1: off.
static uint64_t wt_lo, wt_hi;
static uint8_t *wt_state;  // per 4 KB page: 0 not tracked (counts as written), 1 read-only since asked, 2 written since
                           // (all three: tentative definitions, declared above plat_reset_guest)
// A write fault reopens the run of still-read-only pages around the faulting one, up to wt_frun pages each way
// (LARECOMP_WT_FAULT_RUN_KB, default 1024), in one mprotect, instead of a page (and the next) per fault. Each page made
// writable alone in a read-only stretch splits the window's mapping in three, and the pieces never merge again: that
// is how a Mali in the copy mode reached Android's ~65000 mappings after half an hour (#450 #496). Fewer SIGSEGV round
// trips too. The pages of the run count as written (state 2), as the faulting one: what lies over them (vertex buffers,
// textures) is checked again at its next use. From Swap2-Native's fault_run (Banana Native 6624426f, MIT), as in
// TOTKRecompAndroid 4fd9095.
static uint64_t wt_frun = 256;  // (pages)
static uint64_t wt_n_runs, wt_n_run_pages;  // (counted for the mappings log, plat_written_pages)
static atomic_flag wt_spin = ATOMIC_FLAG_INIT;  // (taken in the signal handler too: no mutex)
static bool wt_broken;  // (an mprotect failed - out of memory mappings: no new pages tracked)
static void wt_lock(void) { while (atomic_flag_test_and_set_explicit(&wt_spin, memory_order_acquire)) {} }
static void wt_unlock(void) { atomic_flag_clear_explicit(&wt_spin, memory_order_release); }

void plat_write_tracking_enable(uint64_t lo, uint64_t hi) {
    if (wt_state || getenv("LARECOMP_NO_WRITE_TRACKING")) return;
    lo &= ~0xFFFull;
    hi = (hi + 0xFFF) & ~0xFFFull;
    uint8_t *s = calloc((size_t)((hi - lo) >> 12), 1);
    if (!s) return;
    wt_lo = lo; wt_hi = hi;
    wt_state = s;
    {  // (read here, not in the fault handler: getenv isn't signal-safe)
        const char *e = getenv("LARECOMP_WT_FAULT_RUN_KB");
        long kb = e ? atol(e) : 1024;
        wt_frun = kb < 4 ? 1 : (uint64_t)kb >> 2;  // (at least the next page: a store across a boundary, wt_fault)
    }
    fprintf(stderr, "[android] page write tracking on %#llx-%#llx (a fault reopens up to %llu KB each way)\n",
            (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)wt_frun << 2);
}

// (signal handler) a write to a page made read-only here: true when handled
// A fault on a page that should be writable already (not tracked, or written since) is reopened too, unless the same
// address keeps faulting: on an Adreno 650, a Mali-G57 and an Adreno 610 (issues #70, #72, #75, 1.8.2 at its title
// screen) the game's heap lock at 0x34000003c - the heap's first page, the first one tracked - faulted and wasn't
// taken for ours; not on the POCO F7 Ultra with the same path. wt_odd counts those (the crash report shows it).
static uint64_t wt_odd, wt_odd_addr;
static int wt_odd_repeats;

// Each page made read-only or writable on its own splits the window's mapping: after half an hour the process ran into
// Android's limit on mappings (~65000), mprotect failed, the page written to stayed read-only, and the same store
// faulted until it was taken for a real fault - a crash in the game's code on a page marked written (Mali-G720, #196;
// "page tracking 2"). Then the whole window is made writable again in one call (a single mapping), every page counts as
// written (state 0), and tracking starts over from there. (wt_lock held; signal-safe: no allocation, no logging.)
static volatile int wt_reopened;  // (times it happened: plat_written_pages logs it)
static bool wt_reopen_all(void) {
    if (mprotect((void *)(uintptr_t)wt_lo, wt_hi - wt_lo, PROT_READ | PROT_WRITE)) return false;
    memset(wt_state, 0, (size_t)((wt_hi - wt_lo) >> 12));
    wt_reopened++;
    return true;
}

static bool wt_fault(uint64_t a) {
    if (!wt_state || a < wt_lo || a >= wt_hi) return false;
    uint64_t p = (a - wt_lo) >> 12, np = (wt_hi - wt_lo) >> 12;
    bool ours = false;
    wt_lock();
    if (wt_state[p] == 1) wt_odd_repeats = 0;
    else if (wt_odd_addr == a && ++wt_odd_repeats > 8) { wt_unlock(); return false; }  // (a real fault)
    else if (wt_odd_addr != a) wt_odd_addr = a, wt_odd_repeats = 0;
    if (wt_state[p] != 1) wt_odd++;
    if (wt_state[p] == 1) {  // (the run around it, one mprotect - above wt_frun)
        uint64_t s = p, e = p + 1;  // (e: one past the run's last page; the faulting page always, the next while read-only)
        while (s > 0 && p - s < wt_frun && wt_state[s - 1] == 1) s--;
        while (e < np && e - p <= wt_frun && wt_state[e] == 1) e++;
        for (uint64_t k = s; k < e; k++) wt_state[k] = 2;  // (state first, then the protection)
        wt_n_runs++, wt_n_run_pages += e - s;
        if (mprotect((void *)(uintptr_t)(wt_lo + (s << 12)), (size_t)(e - s) << 12, PROT_READ | PROT_WRITE))
            ours = wt_reopen_all();  // (out of mappings, above; else it stays a fault)
        else ours = true;
        wt_unlock();
        return ours;
    }
    // (2: another thread's fault on it got there first - writable already. The next page too: a store across the
    // boundary may report its first byte, in the page before the protected one)
    // (the next page only while still read-only: a real fault on this one must not retry forever)
    for (uint64_t k = p; k < p + 2 && k < np; k++) {
        if (k != p && wt_state[k] != 1) continue;
        if (k == p && wt_state[k] == 0) {  // (untracked: writable unless mprotect can't make it so - a real fault)
            if (mprotect((void *)(uintptr_t)(wt_lo + (k << 12)), 4096, PROT_READ | PROT_WRITE)) {
                if (errno == ENOMEM && wt_reopen_all()) ours = true;  // (out of mappings, above)
                break;
            }
            ours = true;
            continue;
        }
        wt_state[k] = 2;
        if (mprotect((void *)(uintptr_t)(wt_lo + (k << 12)), 4096, PROT_READ | PROT_WRITE)) {
            ours = wt_reopen_all();  // (out of mappings, above; else it stays a fault)
            break;
        }
        ours = true;
    }
    wt_unlock();
    return ours;
}

// (the crash report) the tracking state of a guest page: -1 not tracked by this, else 0-2 (wt_state), and the odd faults
static int plat_write_tracking_state(uint64_t a, uint64_t *odd) {
    *odd = wt_odd;
    if (!wt_state || a < wt_lo || a >= wt_hi) return -1;
    return wt_state[(a - wt_lo) >> 12];
}

void plat_write_prepare(uint64_t addr, uint64_t size) {
    if (!wt_state || !size || addr + size <= wt_lo || addr >= wt_hi) return;
    uint64_t a = addr < wt_lo ? wt_lo : addr, e = addr + size > wt_hi ? wt_hi : addr + size;
    uint64_t p0 = (a - wt_lo) >> 12, p1 = (e - wt_lo + 0xFFF) >> 12;
    wt_lock();
    for (uint64_t p = p0; p < p1;) {
        if (wt_state[p] != 1) { p++; continue; }
        uint64_t q = p;
        while (q < p1 && wt_state[q] == 1) wt_state[q++] = 2;
        mprotect((void *)(uintptr_t)(wt_lo + (p << 12)), (q - p) << 12, PROT_READ | PROT_WRITE);
        p = q;
    }
    wt_unlock();
}

int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    if (!wt_state || addr < wt_lo || addr + size > wt_hi) return -1;
    *page = 4096;
    {   // (the process's mappings, every 5 minutes - how near the limit the tracked pages bring it; and wt_reopen_all)
        static int logged;
        static uint64_t next;
        uint64_t now = plat_now_ns();
        if (wt_reopened != logged) {
            logged = wt_reopened;
            fprintf(stderr, "[android] page write tracking: out of memory mappings, the window reopened whole (%d)\n", logged);
        }
        if (now >= next) {
            // (and whose: the tracked window's own, the GPU driver's device files, the rest - on a Mali the count stayed
            // at 62000 after the window was reopened whole, #249: not all of them the tracking's)
            static long every = -1;  // (LARECOMP_LOG_MAPS_S=<s>: another interval, a test)
            if (every < 0) every = getenv("LARECOMP_LOG_MAPS_S") && atol(getenv("LARECOMP_LOG_MAPS_S")) > 0 ? atol(getenv("LARECOMP_LOG_MAPS_S")) : 300;
            next = now + (uint64_t)every * 1000000000ull;
            FILE *f = fopen("/proc/self/maps", "r");
            int n = 0, in_window = 0, gpu = 0;
            char line[512];
            struct { char name[40]; int n; } top[24];  // (the others by name: [anon:scudo...], a library, a device)
            int ntop = 0;
            while (f && fgets(line, sizeof line, f)) {
                n++;
                unsigned long long lo = strtoull(line, NULL, 16);
                if (lo >= wt_lo && lo < wt_hi) { in_window++; continue; }
                if (strstr(line, "/dev/mali") || strstr(line, "/dev/kgsl") || strstr(line, "dmabuf") || strstr(line, "/dev/dri"))
                    gpu++;
                char *nm = line;  // (the 6th field: after five spaces-separated ones)
                for (int k = 0; k < 5 && nm; k++) { nm = strchr(nm, ' '); while (nm && *nm == ' ') nm++; }
                char key[40];
                snprintf(key, sizeof key, "%s", nm && *nm && *nm != '\n' ? nm : "(no name)");
                key[strcspn(key, "\n")] = 0;
                if (key[0] == '[') key[strcspn(key, ":]") + 1 < sizeof key ? strcspn(key, "]") + 1 : sizeof key - 1] = 0;
                int t = 0;
                while (t < ntop && strcmp(top[t].name, key)) t++;
                if (t == ntop && ntop < 24) snprintf(top[ntop].name, sizeof top[ntop].name, "%s", key), top[ntop++].n = 0;
                if (t < ntop) top[t].n++;
            }
            if (f) fclose(f);
            char most[160] = "";
            for (int r = 0, len = 0; r < 3; r++) {  // (the three most)
                int best = -1;
                for (int t = 0; t < ntop; t++) if (top[t].n > 0 && (best < 0 || top[t].n > top[best].n)) best = t;
                if (best < 0) break;
                len += snprintf(most + len, sizeof most - len, "%s%s %d", r ? ", " : "", top[best].name, top[best].n);
                top[best].n = -top[best].n;
            }
            fprintf(stderr, "[android] memory mappings: %d (the game's memory %d, the GPU driver's %d, other %d; most: %s); "
                    "write faults %llu, reopening %llu pages\n", n, in_window, gpu, n - in_window - gpu, most,
                    (unsigned long long)wt_n_runs, (unsigned long long)wt_n_run_pages);
            {   // whose the mallocs are (#249: [anon:scudo:secondary] grew ~2000 every 5 minutes on a Mali)
                extern int g_cmd_shadow_pages, g_cmd_host_chunks, vk_live_counts(char *out, int cap);
                struct mallinfo mi = mallinfo();
                char vk[768] = "";
                vk_live_counts(vk, sizeof vk);
                // (hblkhd: scudo's count can go below zero - frees of blocks mapped before it counted - and printed
                // unsigned it read 17592186043780 MB, #258: a negative one is left out)
                long long hb = (long long)mi.hblkhd;
                char hbs[48] = "";
                if (hb >= 0) snprintf(hbs, sizeof hbs, " (%lld MB mapped by large blocks)", hb >> 20);
                fprintf(stderr, "[android] malloc %zu MB in use%s; command shadow pages %d, host command chunks %d; %s\n",
                        (size_t)mi.uordblks >> 20, hbs, g_cmd_shadow_pages, g_cmd_host_chunks, vk);
            }
        }
    }
    uint64_t p0 = (addr - wt_lo) >> 12, p1 = (addr + size - wt_lo + 0xFFF) >> 12;
    int n = 0;
    wt_lock();
    {   // LARECOMP_WT_REOPEN_TEST=<s> (test): the out-of-mappings path (wt_reopen_all) taken every that many seconds
        static int every = -1;
        static uint64_t next;
        if (every < 0) every = getenv("LARECOMP_WT_REOPEN_TEST") ? atoi(getenv("LARECOMP_WT_REOPEN_TEST")) : 0;
        uint64_t now = plat_now_ns();
        if (every > 0 && now >= next) {
            bool first = !next;
            next = now + (uint64_t)every * 1000000000ull;
            if (!first && wt_reopen_all()) { wt_unlock(); return -1; }
        }
    }
    for (uint64_t p = p0; p < p1;) {
        if (wt_state[p] == 1) { p++; continue; }
        uint64_t q = p;
        for (; q < p1 && wt_state[q] != 1; q++) {
            if (n < max) pages[n] = wt_lo + (q << 12);
            n++;
        }
        if (!wt_broken) {
            // (state first, then the protection: a write in between lands before the caller copies the page)
            for (uint64_t k = p; k < q; k++) wt_state[k] = 1;
            if (mprotect((void *)(uintptr_t)(wt_lo + (p << 12)), (q - p) << 12, PROT_READ)) {
                if (errno == ENOMEM && wt_reopen_all()) { wt_unlock(); return -1; }  // (out of mappings: start over - all
                                                                                    // counts as written, wt_reopen_all)
                for (uint64_t k = p; k < q; k++) wt_state[k] = 0;
                mprotect((void *)(uintptr_t)(wt_lo + (p << 12)), (q - p) << 12, PROT_READ | PROT_WRITE);
                wt_broken = true;
                fprintf(stderr, "[android] page write tracking: mprotect failed (%d), no new pages tracked\n", errno);
            }
        }
        p = q;
    }
    wt_unlock();
    return n > max ? max : n;
}


int plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == PLAT_PROT_NONE ? PROT_NONE : prot == PLAT_PROT_READ ? PROT_READ : PROT_READ | PROT_WRITE;
    return mprotect((void *)(uintptr_t)addr, size, p);
}

// ---- time
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

void plat_sleep_until_ns(uint64_t t) {
    struct timespec ts = {.tv_sec = (time_t)(t / 1000000000u), .tv_nsec = (long)(t % 1000000000u)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

// Apps can't have real-time scheduling: the display priority Android gives its own frame threads instead.
void plat_thread_realtime(uint64_t period_ns) {
    (void)period_ns;
    setpriority(PRIO_PROCESS, (id_t)gettid(), -8);  // (THREAD_PRIORITY_DISPLAY; fails quietly if not allowed)
}

// ---- process
void plat_init(void) { log_to_logcat(); }

// "The executable": a file in the folder the app copies its shipped resources to (internal storage, files/res: the
// Baloo font, the icon, ...), so runtime/paths.c finds them next to it as on the desktop. Native libraries stay in
// nativeLibraryDir (LARECOMP_NATIVE_LIB_DIR, set by the activity).
bool plat_exe_path(char *buf, size_t size) {
    const char *files = SDL_GetAndroidInternalStoragePath();
    if (!files) return false;
    return (size_t)snprintf(buf, size, "%s/res/botwrecompandroid", files) < size;
}

void plat_exec(char *const argv[]) { (void)argv; }  // (an app process can't replace itself: the caller reports it)

// ---- diagnostics
// The fatal path stays on the calling thread. Keep its reason through the backtrace so an Android tester can
// capture the actual error without needing adb; raw signal faults still use the generic notice below.
static __thread char fatal_message[1024];
void rt_fatal_message(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(fatal_message, sizeof fatal_message, format, args);
    va_end(args);
    fprintf(stderr, "FATAL: %s", fatal_message);
    rt_fatal_trace();
}

const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    Dl_info di = {0};
    if (!dladdr((void *)(uintptr_t)pc, &di) || !di.dli_sname) return NULL;
    if (offset) *offset = pc - (uint64_t)(uintptr_t)di.dli_saddr;
    return di.dli_sname;
}

// A graphics driver the game can't run on: BOTWRecompAndroidActivity.driverErrorDialog offers to install another one
// (or go back to the system's) and starts the app again - the Settings rows that choose the driver are out of reach
// when it fails before the start screen (LAS Recomp for Android 1c05238, from LASRecomp-Android-Plus, MIT). False: no
// dialog shown.
static bool driver_error_dialog(const char *text) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return false;
    bool shown = false;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = (*env)->GetStaticMethodID(env, c, "driverErrorDialog", "(Ljava/lang/String;)Z");
    jstring s = (*env)->NewStringUTF(env, text);
    if (m && s) shown = (*env)->CallStaticBooleanMethod(env, c, m, s);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); shown = false; }
    if (s) (*env)->DeleteLocalRef(env, s);
    (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
    return shown;
}

void plat_fatal_notice(void) {
    extern void vk_pass_ring_dump(void);
    vk_pass_ring_dump();  // (the crashing thread's last passes, where kept: vulkan/rpcompat.c)
    fflush(stderr);
    log_file_final(true);
    char message[1400];
    snprintf(message, sizeof message, "BOTWRecompAndroid stopped because of an error.\n\n%s\n\n"
             "Please include a screenshot of this message and your app/driver version in your bug report.\n"
             "More details: logcat, tag BOTWRecompAndroid.", fatal_message[0] ? fatal_message : "The runtime encountered a fatal error.");
    if (strcasestr(fatal_message, "vulkan") && driver_error_dialog(message)) return;  // (the driver's own errors)
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "BOTWRecompAndroid", message, NULL);
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c

typedef struct { void **pcs; int n, max; } Trace;
static _Unwind_Reason_Code trace_step(struct _Unwind_Context *ctx, void *arg) {
    Trace *t = arg;
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc && t->n < t->max) t->pcs[t->n++] = (void *)pc;
    return t->n < t->max ? _URC_NO_REASON : _URC_END_OF_STACK;
}

void plat_print_backtrace(void) {
    void *bt[64];
    Trace t = {bt, 0, 64};
    _Unwind_Backtrace(trace_step, &t);
    Dl_info self = {0};
    dladdr((void *)plat_print_backtrace, &self);
    for (int i = 0; i < t.n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        Dl_info di = {0};
        if (!dladdr(bt[i], &di)) di.dli_fname = NULL;
        bool ours = di.dli_fbase && di.dli_fbase == self.dli_fbase;
        const char *s = plat_symbol(pc, &off);
        if (!s && ours) s = rt_host_fn_name(pc, &off);
        const char *mod = di.dli_fname ? (strrchr(di.dli_fname, '/') ? strrchr(di.dli_fname, '/') + 1 : di.dli_fname) : "?";
        uint64_t moff = pc - (uint64_t)(uintptr_t)di.dli_fbase;
        if (s) fprintf(stderr, "  #%-2d %016llx %s+%llx (%s+%llx)\n", i, (unsigned long long)pc, s, (unsigned long long)off,
                       mod, (unsigned long long)moff);
        else fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, mod, (unsigned long long)moff);
    }
}

// The game's code reading the null page (an address under 64 KB): the load answers zero and the code goes on. The game
// checks some pointers that are still being set up only by what they point to - a rune's or the Slate camera's target
// tag (0x88 off a null or -1 pointer, #235 #241 #247) - and both modes crashed there. Only plain loads into general
// registers (LDR / LDRB / LDRH / LDRS*, LDP) without a base write-back; in the game's code only (recompiled:
// botwgame.so; Native: the guest window). Each place logged once. LARECOMP_NO_NULL_READS=1: off.
static bool null_read(ucontext_t *uc, uint64_t fa, uint64_t pc) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_NULL_READS") != NULL;
    if (off || fa >= 0x10000 || (pc & 3)) return false;
    bool game = pc >= GUEST_LO && pc < GUEST_HI;
    if (!game) {
        Dl_info di = {0};
        game = dladdr((void *)(uintptr_t)pc, &di) && di.dli_fname && strstr(di.dli_fname, "botwgame");
    }
    if (!game) return false;
    uint32_t in = *(const uint32_t *)(uintptr_t)pc;
    int rt = in & 31, rt2 = -1;
    if ((in & 0x3B000000u) == 0x39000000u) {  // (LDR* unsigned offset: opc 01, or 10 / 11 sign-extending but PRFM)
        int opc = (in >> 22) & 3, size = in >> 30;
        if (opc == 0 || (opc == 2 && size == 3)) return false;
    } else if ((in & 0x3B200C00u) == 0x38000000u || (in & 0x3B200C00u) == 0x38200800u) {  // (unscaled; register offset)
        int opc = (in >> 22) & 3, size = in >> 30;
        if (opc == 0 || (opc == 2 && size == 3)) return false;
    } else if ((in & 0x3BC00000u) == 0x29400000u) {  // (LDP / LDPSW, signed offset: no write-back)
        rt2 = (in >> 10) & 31;
    } else return false;
    if (rt < 31) uc->uc_mcontext.regs[rt] = 0;
    if (rt2 >= 0 && rt2 < 31) uc->uc_mcontext.regs[rt2] = 0;
    uc->uc_mcontext.pc = pc + 4;
    static uint64_t seen[32];
    static int nseen;
    bool known = false;
    for (int i = 0; i < nseen && !known; i++) known = seen[i] == pc;
    if (!known && nseen < 32) {
        seen[nseen++] = pc;
        Dl_info di = {0};
        uint64_t mo = dladdr((void *)(uintptr_t)pc, &di) ? pc - (uint64_t)(uintptr_t)di.dli_fbase : pc;
        fprintf(stderr, "[android] the game's code read address %#llx: zero, and on (%s+%llx, lr %llx)\n",
                (unsigned long long)fa, game && pc >= GUEST_LO && pc < GUEST_HI ? "guest" : "botwgame.so",
                (unsigned long long)mo, (unsigned long long)uc->uc_mcontext.regs[30]);
    }
    return true;
}

// Native mode: the game's code calling a null function pointer (often one null_read just gave as zero) - the CPU jumps
// to an address under 64 KB and faults there. Back to the caller with 0, as Recompiled mode does (dispatch.c
// null_call): a Mali-G720 on 1.0.0 crashed so at "Open your eyes" (#305, after a read at 0x20). Only when the return
// address is the game's code. LARECOMP_NO_NULL_CALLS=1: off.
static bool null_call_native(ucontext_t *uc, uint64_t pc) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_NULL_CALLS") != NULL;
    uint64_t lr = uc->uc_mcontext.regs[30];
    if (off || pc >= 0x10000 || lr < GUEST_LO || lr >= GUEST_HI || (lr & 3)) return false;
    uc->uc_mcontext.regs[0] = 0;
    uc->uc_mcontext.pc = lr;
    static int n;
    if (n++ < 10) fprintf(stderr, "[android] the game's code called address %#llx: returned 0 (lr %llx)\n",
                          (unsigned long long)pc, (unsigned long long)lr);
    return true;
}

// (installed through ART's signal chain: ART still handles its own faults first)
static void crash_handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    static volatile int depth;
    if (sig == SIGABRT && depth++ > 0) { signal(SIGABRT, SIG_DFL); abort(); }  // (nested: just die)
    uint64_t fa = (uint64_t)(uintptr_t)si->si_addr;
    uint64_t pc = uc->uc_mcontext.pc, lr = uc->uc_mcontext.regs[30];
    {  // (the fault's ESR, when the kernel gives it: WnR, bit 6)
        extern int g_fault_wnr;
        g_fault_wnr = -1;
        struct _aarch64_ctx *h = (struct _aarch64_ctx *)(void *)uc->uc_mcontext.__reserved;
        for (int i = 0; i < 64 && h->magic && h->size; i++, h = (struct _aarch64_ctx *)((char *)h + h->size))
            if (h->magic == ESR_MAGIC) { g_fault_wnr = (int)((((struct esr_context *)h)->esr >> 6) & 1); break; }
    }
    if (rt_fault_watch(fa, pc)) return;  // (debugging watches first: a watched page may be write-tracked too)
    {   // (the null page read: zero, above)
        extern int g_fault_wnr;
        if (sig == SIGSEGV && pc < 0x10000 && null_call_native(uc, pc)) return;  // (a jump to a null function pointer)
        if (sig == SIGSEGV && g_fault_wnr != 1 && null_read(uc, fa, pc)) return;
    }
    if (sig == SIGSEGV && wt_fault(fa)) return;  // (write tracking - whatever the code: mprotect decides, #70)
    if (sig == SIGSEGV) {  // (what the next report needs: the kernel's code, and the page's tracking state)
        extern int g_fault_wnr;
        uint64_t odd;
        int st = plat_write_tracking_state(fa, &odd);
        fprintf(stderr, "*** SIGSEGV code %d (%s), write %d, page tracking %d, odd write faults %llu\n", si->si_code,
                si->si_code == SEGV_ACCERR ? "no access" : si->si_code == SEGV_MAPERR ? "not mapped" : "other", g_fault_wnr,
                st, (unsigned long long)odd);
    }
    char what[32];
    snprintf(what, sizeof what, "signal %d", sig);
    if (pc >= GUEST_LO && pc < GUEST_HI) {  // (the game's own code on the CPU: its registers are the signal's, not the Cpu's)
        extern Cpu *kernel_current_cpu(void);  // (kernel.c)
        Cpu *c = kernel_current_cpu();
        if (c) {
            memcpy(c->x, uc->uc_mcontext.regs, 31 * sizeof c->x[0]);
            c->sp = uc->uc_mcontext.sp;
            c->pc = pc;
        }
    }
    rt_fault_report(what, fa, pc, lr);
}

void plat_crash_handler_install(void) {
    stack_t ss = {.ss_sp = malloc(1 << 20), .ss_size = 1 << 20};
    sigaltstack(&ss, NULL);
    struct sigaction sa = {0};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}

// ---- child processes (none of the desktop's helpers exist on Android yet: docs/las/ANDROID-PORT.md, Fases 6-7)
#include <ftw.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;

PlatProc plat_spawn(const char *const argv[], const char *log_path, bool append_log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log_path ? log_path : "/dev/null",
                                     O_WRONLY | O_CREAT | (append_log ? O_APPEND : O_TRUNC), 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    return rc ? 0 : (PlatProc)pid;
}

void plat_proc_kill(PlatProc p) {
    kill(-(pid_t)p, SIGKILL);
    waitpid((pid_t)p, NULL, 0);
}

int plat_proc_wait(PlatProc p, bool block) {
    int st = 0;
    pid_t r = waitpid((pid_t)p, &st, block ? 0 : WNOHANG);
    if (r == 0) return -1;
    if (r < 0) return 255;
    return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 255;  // (128+n: stopped by signal n)
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    return remove(path);
}
bool plat_remove_tree(const char *dir) { return nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS) == 0; }

void plat_terminate(void) {
    fflush(stderr);
    log_file_final(false);
    _exit(0);
}

// ---- device state for the performance overlay (runtime/ui/perf_overlay.mm)
#include <dirent.h>
#include <jni.h>
#include <stdatomic.h>

// What the activity reports once a second (BOTWRecompAndroidActivity.reportDeviceStats: public Android APIs; apps can't read
// the battery or most thermal sensors in /sys).
static pthread_mutex_t g_ds_lock = PTHREAD_MUTEX_INITIALIZER;
static PlatDeviceStats g_ds = {.batt_temp_c = -1, .batt_pct = -1, .thermal = -1, .headroom = -1, .plugged = -1};
static _Atomic int g_thermal_atomic = -1;
int plat_thermal_status(void) { return atomic_load_explicit(&g_thermal_atomic, memory_order_relaxed); }
static _Atomic uint32_t g_live_disp_hz_x100;
static _Atomic uint32_t g_live_disp_hz_gen;
static _Atomic uint64_t g_live_disp_hz_ns;
float plat_live_display_hz(void) { return (float)atomic_load_explicit(&g_live_disp_hz_x100, memory_order_acquire) / 100.0f; }
uint32_t plat_live_display_hz_gen(void) { return atomic_load_explicit(&g_live_disp_hz_gen, memory_order_acquire); }
uint64_t plat_live_display_hz_ns(void) { return atomic_load_explicit(&g_live_disp_hz_ns, memory_order_acquire); }
bool plat_set_preferred_display_hz(float hz) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env) return false;
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!act) return false;
    jclass cls = (*env)->GetObjectClass(env, act);
    jboolean ok = JNI_FALSE;
    if (cls) {
        jmethodID mid = (*env)->GetStaticMethodID(env, cls, "setPreferredDisplayHz", "(F)Z");
        if (mid) ok = (*env)->CallStaticBooleanMethod(env, cls, mid, (jfloat)hz);
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ok = JNI_FALSE; }
        (*env)->DeleteLocalRef(env, cls);
    }
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ok = JNI_FALSE; }
    (*env)->DeleteLocalRef(env, act);
    return ok == JNI_TRUE;
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeDisplayRefreshHz(
        JNIEnv *env, jclass cls, jfloat hz) {
    (void)env; (void)cls;
    if (hz >= 20.0f && hz <= 300.0f) {
        atomic_store_explicit(&g_live_disp_hz_x100, (uint32_t)(hz * 100.0f + 0.5f), memory_order_release);
        atomic_store_explicit(&g_live_disp_hz_ns, plat_now_ns(), memory_order_release);
        atomic_fetch_add_explicit(&g_live_disp_hz_gen, 1u, memory_order_release);
    }
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeOnResume(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    plat_adpf_on_resume();
    vk_android_on_resume();
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeMemoryPressure(
        JNIEnv *env, jclass cls, jint level, jlong available, jlong total, jlong threshold, jboolean low, jint pss) {
    (void)env; (void)cls;
    LOG("[android] memory pressure level %d: available %llu MB / %llu MB, low threshold %llu MB, low %d, process PSS %d MB\n",
        level, (unsigned long long)available >> 20, (unsigned long long)total >> 20,
        (unsigned long long)threshold >> 20, low != 0, pss / 1024);
}

// Controllers SDL has no gamepad mapping for (#370): the activity's key and motion events (hle/input.c: input_raw_pad_*)
JNIEXPORT jint JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativePadAttach(JNIEnv *env, jclass cls, jint dev, jint vendor,
                                                                                           jint product, jstring jname) {
    (void)cls;
    const char *name = jname ? (*env)->GetStringUTFChars(env, jname, NULL) : NULL;
    int r = input_raw_pad_attach(dev, vendor, product, name);
    if (name) (*env)->ReleaseStringUTFChars(env, jname, name);
    return r;
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativePadDetach(JNIEnv *env, jclass cls, jint dev) {
    (void)env, (void)cls;
    input_raw_pad_detach(dev);
}

JNIEXPORT jboolean JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativePadKey(JNIEnv *env, jclass cls, jint dev, jint keycode,
                                                                                            jboolean down) {
    (void)env, (void)cls;
    return input_raw_pad_key(dev, keycode, down != 0);
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativePadAxes(JNIEnv *env, jclass cls, jint dev, jfloat lx, jfloat ly,
                                                                                         jfloat rx, jfloat ry, jfloat lt, jfloat rt, jfloat hx,
                                                                                         jfloat hy) {
    (void)env, (void)cls;
    input_raw_pad_axes(dev, lx, ly, rx, ry, lt, rt, hx, hy);
}

JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeDeviceStats(JNIEnv *env, jclass cls, jfloat batt_temp_c,
                                                                            jfloat batt_pct, jfloat watts, jint thermal,
                                                                            jfloat headroom, jint plugged) {
    (void)env, (void)cls;
    pthread_mutex_lock(&g_ds_lock);
    g_ds.batt_temp_c = batt_temp_c;
    g_ds.batt_pct = batt_pct;
    g_ds.watts = watts;
    g_ds.thermal = thermal;
    atomic_store_explicit(&g_thermal_atomic, thermal, memory_order_relaxed);
    g_ds.headroom = headroom;
    g_ds.plugged = plugged;
    pthread_mutex_unlock(&g_ds_lock);
    extern void framepace_thermal_sample(int thermal, float headroom);  // (hle/framepace.c: 30 fps while too hot)
    framepace_thermal_sample(thermal, headroom);
    // LARECOMP_LOG_POWER=1 (a test, on battery only: on the charger the current is the charger's): the power draw each
    // second with the CPU clusters' clocks, this process's CPU share and the A/B side (LARECOMP_AB)
    static int log_power = -1;
    if (log_power < 0) log_power = getenv("LARECOMP_LOG_POWER") != NULL;
    if (log_power) {
        extern int vk_ab(const char *what);
        extern uint64_t renderer_present_count(void);
        PlatDeviceStats s;
        plat_device_stats(&s);
        char mhz[64] = {0};
        for (int i = 0, n = 0; i < s.ncluster && n < (int)sizeof mhz - 8; i++)
            n += snprintf(mhz + n, sizeof mhz - n, "%s%u", i ? "/" : "", s.cluster_mhz[i]);
        LOG("[power] %.2f W battery %.1f C soc %.1f C cpu %.0f%% mhz %s thermal %d headroom %.2f frame %llu ab %d\n", watts,
            batt_temp_c, s.soc_temp_c, s.cpu_pct, mhz, thermal, headroom, (unsigned long long)renderer_present_count(), vk_ab(NULL));
    }
}

static uint64_t read_u64(const char *path) {
    char buf[64] = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    return n > 0 ? strtoull(buf, NULL, 10) : 0;
}

// The CPU clusters (cpufreq policies) and the thermal zones an app may read, found once.
static char g_policy[8][96];
static int g_npolicy = -1;
static char g_tzone[96];  // a readable SoC / CPU temperature (most aren't readable by apps)

static void find_sources(void) {
    if (g_npolicy >= 0) return;
    g_npolicy = 0;
    DIR *d = opendir("/sys/devices/system/cpu/cpufreq");
    if (d) {
        char names[8][32];
        int n = 0;
        for (struct dirent *e; (e = readdir(d)) && n < 8;)
            if (!strncmp(e->d_name, "policy", 6)) snprintf(names[n++], sizeof names[0], "%s", e->d_name);
        closedir(d);
        for (int i = 0; i < n; i++)  // (in core order: policy0, policy2, policy6 ...)
            for (int j = i + 1; j < n; j++)
                if (atoi(names[j] + 6) < atoi(names[i] + 6)) { char t[32]; memcpy(t, names[i], 32); memcpy(names[i], names[j], 32); memcpy(names[j], t, 32); }
        for (int i = 0; i < n; i++)
            snprintf(g_policy[g_npolicy++], sizeof g_policy[0], "/sys/devices/system/cpu/cpufreq/%s/scaling_cur_freq", names[i]);
    }
    int best = -1;  // (prefer CPU / SoC zones; any readable one beats none)
    for (int z = 0; z < 128; z++) {
        char tp[96], type[64] = {0}, path[96];
        snprintf(tp, sizeof tp, "/sys/class/thermal/thermal_zone%d/type", z);
        int fd = open(tp, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, type, sizeof type - 1);
        close(fd);
        if (n <= 0) continue;
        snprintf(path, sizeof path, "/sys/class/thermal/thermal_zone%d/temp", z);
        uint64_t v = read_u64(path);
        if (!v || v > 200000) continue;
        int score = strstr(type, "cpu") ? 3 : strstr(type, "soc") || strstr(type, "aoss") ? 2 : 1;
        if (score > best) { best = score; snprintf(g_tzone, sizeof g_tzone, "%s", path); }
    }
    fprintf(stderr, "[perf] %d CPU clusters, temperature from %s\n", g_npolicy, g_tzone[0] ? g_tzone : "(none readable)");
}

void plat_device_stats(PlatDeviceStats *out) {
    find_sources();
    pthread_mutex_lock(&g_ds_lock);
    *out = g_ds;
    pthread_mutex_unlock(&g_ds_lock);
    out->ncluster = g_npolicy;
    for (int i = 0; i < g_npolicy; i++) out->cluster_mhz[i] = (uint32_t)(read_u64(g_policy[i]) / 1000);
    out->soc_temp_c = g_tzone[0] ? (float)read_u64(g_tzone) / 1000.0f : -1;
    // this process's CPU time since the last call, as a share of every core
    static uint64_t last_ticks, last_ns;
    char buf[1024] = {0};
    int fd = open("/proc/self/stat", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, buf, sizeof buf - 1);
        close(fd);
        const char *p = n > 0 ? strrchr(buf, ')') : NULL;  // (fields after the command name: utime = 14th, stime = 15th)
        unsigned long long ut = 0, st = 0;
        if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2) {
            uint64_t ticks = ut + st, ns = plat_now_ns();
            long hz = sysconf(_SC_CLK_TCK), cores = sysconf(_SC_NPROCESSORS_ONLN);
            if (last_ns && ns > last_ns && hz > 0 && cores > 0)
                out->cpu_pct = (float)((double)(ticks - last_ticks) / hz / ((ns - last_ns) / 1e9) / cores * 100.0);
            last_ticks = ticks, last_ns = ns;
        }
    }
    // memory: this process's resident set, and what the system has available
    out->rss_mb = out->avail_mb = 0;
    FILE *f = fopen("/proc/self/status", "re");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) if (!strncmp(line, "VmRSS:", 6)) out->rss_mb = (uint32_t)(atoll(line + 6) / 1024);
        fclose(f);
    }
    if ((f = fopen("/proc/meminfo", "re"))) {
        char line[256];
        while (fgets(line, sizeof line, f)) if (!strncmp(line, "MemAvailable:", 13)) out->avail_mb = (uint32_t)(atoll(line + 13) / 1024);
        fclose(f);
    }
}

// ---- ADPF (Android Dynamic Performance Framework, API 33+): the presenting thread's work per frame against its
// target. Android's governor otherwise keeps a thread that works ~65% of each 60 fps frame on a middling clock (or
// core), and a frame with more of the game's work than usual (2-3x in places) overran: the overworld fell back to its
// 30 fps mode. Loaded at run time (minSdk 30). LARECOMP_NO_ADPF=1: off.
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;

// LARECOMP_PIN=1 (experiment, off by default): the presenting thread (the game's main thread, which also records the
// frame) on the cores with the highest clock. Left to the scheduler it stays on the middle cluster (cores 0-5 at
// ~2.4 GHz on a Snapdragon 8 Elite) while the two prime cores idle at 1 GHz. But pinned, it crashed the game within a
// minute or two every time (2026-10-16, four runs): a job worker called into a job the main thread had already moved
// on from - a race in the game's job system that a main thread much faster than its workers wins (on the Switch every
// core runs at the same clock).
static cpu_set_t g_all_cores;
static bool g_all_cores_valid;
static atomic_bool g_pinned;
static pthread_once_t g_topo_once = PTHREAD_ONCE_INIT;
static PlatCpuTopo g_cpu_topo;
static int g_cpu_aff_mode;
static bool g_cpu_aff_env_set;
static atomic_int g_cpu_auto_mode;
static atomic_bool g_x925_solo_fallen_back;
static atomic_bool g_ui_mask_was_subset;

static bool read_cpu_mask(pid_t tid, uint64_t *mask_out) {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(tid, sizeof set, &set) != 0) return false;
    uint64_t mask = 0;
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &set)) mask |= 1ull << c;
    }
    *mask_out = mask;
    return true;
}

static bool apply_cpu_mask(pid_t tid, uint64_t mask) {
    if (!mask) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (mask & (1ull << c)) CPU_SET(c, &set);
    }
    return sched_setaffinity(tid, sizeof set, &set) == 0;
}

static bool android_read_self_cpu_mask(void *ctx, uint64_t *out_mask) {
    (void)ctx;
    return read_cpu_mask(0, out_mask);
}

static bool android_write_self_cpu_mask(void *ctx, uint64_t mask) {
    (void)ctx;
    return apply_cpu_mask(0, mask);
}

static uint64_t read_online_cpu_mask(void) {
    FILE *f = fopen("/sys/devices/system/cpu/online", "re");
    if (!f) return 0;
    char buf[128] = "";
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return plat_cpu_topo_parse_cpulist(buf);
}

static void plat_cpu_topo_init(void) {
    // LARECOMP_CPU_AFFINITY=0..4: override automatic heterogeneous cluster/worker pinning (0=off, 1=cluster,
    // 2=split, 3=render+workers only, 4=opt-in X925 solo).
    const char *e = getenv("LARECOMP_CPU_AFFINITY");
    g_cpu_aff_env_set = (e != NULL);
    int mode = e ? atoi(e) : 0;
    if (mode < 0) mode = 0;
    if (mode > PLAT_CPU_AFFINITY_MAX) mode = PLAT_CPU_AFFINITY_MAX;
    g_cpu_aff_mode = mode;

    const char *solo_e = getenv("LARECOMP_MALI_X925_SOLO");
    bool want_solo = (solo_e && atoi(solo_e) != 0);

    uint64_t ui_allowed = 0;
    read_cpu_mask(getpid(), &ui_allowed);
    uint64_t online_mask = read_online_cpu_mask();
    uint64_t allowed = plat_cpu_topo_probe_effective_mask(
        ui_allowed, online_mask, android_read_self_cpu_mask, android_write_self_cpu_mask, NULL);
    if (allowed != 0) {
        CPU_ZERO(&g_all_cores);
        for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
            if (allowed & (1ull << c)) CPU_SET(c, &g_all_cores);
        }
        g_all_cores_valid = true;
    }
    if (allowed != ui_allowed && allowed != 0) {
        atomic_store_explicit(&g_ui_mask_was_subset, true, memory_order_release);
        LOG("[android] cpu topology: expanded allowed mask 0x%llx -> 0x%llx (online=0x%llx; UI thread subset-pinned)\n",
            (unsigned long long)ui_allowed, (unsigned long long)allowed, (unsigned long long)online_mask);
    }

    uint32_t cap[64] = {0};
    long khz[64] = {0};
    int max_c = 0;
    bool any_l3 = false, all_l2 = (allowed != 0);
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE *fc = fopen(path, "re");
        if (fc) {
            unsigned v = 0;
            if (fscanf(fc, "%u", &v) == 1) cap[c] = v;
            fclose(fc);
            if (c + 1 > max_c) max_c = c + 1;
        }
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *ff = fopen(path, "re");
        if (ff) {
            long v = 0;
            if (fscanf(ff, "%ld", &v) == 1) khz[c] = v;
            fclose(ff);
            if (c + 1 > max_c) max_c = c + 1;
        }
        if (allowed & (1ull << c)) {
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/level", c);
            FILE *fl3 = fopen(path, "re");
            if (fl3) { any_l3 = true; fclose(fl3); }
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index2/level", c);
            FILE *fl2 = fopen(path, "re");
            if (fl2) fclose(fl2);
            else all_l2 = false;
        }
    }
    int shared_l3 = any_l3 ? 1 : (all_l2 ? 0 : -1);
    plat_cpu_topo_classify_cache(cap, khz, shared_l3, max_c, allowed, &g_cpu_topo);
    if (!g_cpu_aff_env_set && want_solo && plat_cpu_topo_supports_x925_solo(&g_cpu_topo)) {
        g_cpu_aff_mode = PLAT_CPU_AFFINITY_X925_SOLO;
        g_cpu_aff_env_set = true;
    }
    LOG("[android] cpu topology: mode=%d x925_solo=%d valid=%d dual6p2=%d shared_l3=%d src=%s allowed=0x%llx little=0x%llx(%d) "
        "big=0x%llx(%d) mid=0x%llx(%d) prime=0x%llx(%d) rpair=0x%llx(%d) gpair=0x%llx(%d) worker=0x%llx(%d) guest_hot=0x%llx(%d)\n",
        g_cpu_aff_mode, g_cpu_aff_mode == PLAT_CPU_AFFINITY_X925_SOLO ? 1 : 0,
        g_cpu_topo.valid, g_cpu_topo.dual_6plus2, shared_l3,
        g_cpu_topo.used_capacity ? "cpu_capacity" : "max_freq",
        (unsigned long long)g_cpu_topo.allowed_mask,
        (unsigned long long)g_cpu_topo.little_mask, g_cpu_topo.n_little,
        (unsigned long long)g_cpu_topo.big_mask, g_cpu_topo.n_big,
        (unsigned long long)g_cpu_topo.mid_big_mask, g_cpu_topo.n_mid_big,
        (unsigned long long)g_cpu_topo.prime_mask, g_cpu_topo.n_prime,
        (unsigned long long)g_cpu_topo.render_pair_mask, g_cpu_topo.n_render_pair,
        (unsigned long long)g_cpu_topo.guest_pair_mask, g_cpu_topo.n_guest_pair,
        (unsigned long long)g_cpu_topo.worker_mask, g_cpu_topo.n_worker,
        (unsigned long long)g_cpu_topo.guest_hot_mask, g_cpu_topo.n_guest_hot);
}

static _Atomic uint32_t g_aff_resume_gen;

static void bump_cpu_affinity_epoch(bool clear_solo_fallback, const char *why);

void plat_cpu_set_auto_affinity(int mode) {
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    if (mode < 0) mode = 0;
    if (mode > PLAT_CPU_AFFINITY_MAX) mode = PLAT_CPU_AFFINITY_MAX;
    if (atomic_load_explicit(&g_cpu_auto_mode, memory_order_relaxed) == mode) return;
    int prev = atomic_exchange_explicit(&g_cpu_auto_mode, mode, memory_order_acq_rel);
    if (prev != mode && !g_cpu_aff_env_set) {
        bump_cpu_affinity_epoch(false, "auto-affinity");
    }
}

bool plat_cpu_is_dual_6plus2(void) {
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    return g_cpu_topo.valid && g_cpu_topo.dual_6plus2;
}

int plat_cpu_affinity_mode(void) {
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    if (!g_cpu_topo.valid) return 0;
    int m = g_cpu_aff_env_set ? g_cpu_aff_mode : atomic_load_explicit(&g_cpu_auto_mode, memory_order_acquire);
    return plat_cpu_affinity_mode_resolve(
        &g_cpu_topo, m, atomic_load_explicit(&g_x925_solo_fallen_back, memory_order_acquire));
}

bool plat_adpf_guests_enabled(void) {
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    // LARECOMP_ADPF_GUESTS=1: include top active guest threads in the ADPF performance hint session.
    static _Atomic int cached = -1;
    int cur = atomic_load_explicit(&cached, memory_order_relaxed);
    if (cur < 0) {
        const char *e = getenv("LARECOMP_ADPF_GUESTS");
        cur = (e && atoi(e) != 0) ? 1 : 0;
        atomic_store_explicit(&cached, cur, memory_order_relaxed);
    }
    return cur != 0;
}

uint32_t plat_cpu_affinity_epoch(void) {
    return atomic_load_explicit(&g_aff_resume_gen, memory_order_acquire);
}

static void bump_cpu_affinity_epoch(bool clear_solo_fallback, const char *why) {
    if (clear_solo_fallback) {
        atomic_store_explicit(&g_x925_solo_fallen_back, false, memory_order_release);
    }
    uint32_t gen = atomic_fetch_add_explicit(&g_aff_resume_gen, 1, memory_order_acq_rel) + 1;
    LOG("[android] %s: reapplying CPU affinity (epoch=%u)\n", why, gen);
}

void plat_cpu_reapply_affinity(void) {
    bump_cpu_affinity_epoch(true, "resume");
}

uint64_t plat_cpu_role_mask(int role) {
    int mode = plat_cpu_affinity_mode();
    if (!g_cpu_topo.valid) return 0;
    return plat_cpu_topo_mask_for_role(&g_cpu_topo, mode, role);
}

uint64_t plat_cpu_all_cores_mask(void) {
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    return g_cpu_topo.allowed_mask;
}

bool plat_thread_pin_role(int32_t tid, int role) {
    int mode = plat_cpu_affinity_mode();
    if (!g_cpu_topo.valid) return false;
    if (role == PLAT_CPU_ROLE_ALL && g_cpu_topo.allowed_mask)
        return apply_cpu_mask((pid_t)tid, g_cpu_topo.allowed_mask);
    uint64_t mask = plat_cpu_topo_mask_for_role(&g_cpu_topo, mode, role);
    if (!mask) return false;
    return apply_cpu_mask((pid_t)tid, mask);
}

bool plat_worker_thread_pin(void) {
    int mode = plat_cpu_affinity_mode();
    if (mode != 0 && g_cpu_topo.valid) {
        uint64_t mask = plat_cpu_topo_mask_for_role(&g_cpu_topo, mode, PLAT_CPU_ROLE_WORKER);
        bool ok = apply_cpu_mask(0, mask);
        static atomic_bool logged;
        if (!atomic_exchange(&logged, true)) {
            LOG("[android] background worker pinned to worker cluster 0x%llx (%d cores): %s\n",
                (unsigned long long)mask, plat_cpu_popcnt64(mask),
                ok ? "ok" : strerror(errno));
        }
        return ok;
    }
    if (g_cpu_topo.valid) plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
    plat_thread_unpin();
    return false;
}

// LARECOMP_UCLAMP_MIN=<1-1024> (a test, issue #41): a utilization floor for every thread that starts here (the game's,
// the render thread, audio), so the governor runs their cores at least at that share of their top clock, however
// briefly each thread works. On a Snapdragon 8 Gen 3 (MagicOS) the game's busiest core stayed at ~600 MHz in the open
// world - ~12 fps - with the ADPF session on, the app in the game list and performance mode. Per thread, so the
// threads' relative speeds stay as they were (LARECOMP_PIN's fast main thread crashed the game's job system).
// sched_setattr with SCHED_FLAG_UTIL_CLAMP_MIN keeps the policy and priority; whether Android allows it (seccomp,
// SELinux, the cgroup's uclamp.max) goes to the log once.
static void uclamp_min_thread(void) {
    static int want = -1;
    if (want < 0) {
        const char *e = getenv("LARECOMP_UCLAMP_MIN");
        want = e && atoi(e) > 0 ? (atoi(e) > 1024 ? 1024 : atoi(e)) : 0;
    }
    if (!want) return;
    struct {
        uint32_t size, policy;
        uint64_t flags;
        int32_t nice;
        uint32_t priority;
        uint64_t runtime, deadline, period;
        uint32_t util_min, util_max;
    } attr = {.size = 56, .flags = 0x08 | 0x10 | 0x20, .util_min = (uint32_t)want};  // (KEEP_POLICY | KEEP_PARAMS |
                                                                                    //  UTIL_CLAMP_MIN; struct ver. 1)
    long r = syscall(__NR_sched_setattr, 0, &attr, 0);
    static atomic_int logged;
    if (!atomic_exchange(&logged, 1))
        LOG("[android] uclamp.min %d for the game's threads: %s\n", want, r ? strerror(errno) : "ok");
}

// The render thread (vulkan/async.c, ours: no part of the game's job system that LARECOMP_PIN broke) on the fastest
// cores. Left to the scheduler on a Galaxy Tab A9+ (Snapdragon 695: 2 x A78, 6 x A55) it sat on a little core,
// 90 ms a frame translating the world, while the game's thread had a big one (2026-11-08). Default: on low RAM
// (vulkan/exec.c vk_low_ram - the weak phones); LARECOMP_RENDER_BIG=1 / 0.
static void x925_solo_fallback_to_big(uint64_t got_mask) {
    bool first = !atomic_exchange_explicit(&g_x925_solo_fallen_back, true, memory_order_acq_rel);
    uint64_t fb = g_cpu_topo.big_mask ? g_cpu_topo.big_mask : g_cpu_topo.allowed_mask;
    apply_cpu_mask(0, fb);
    if (first) {
        LOG("[android] WARNING: X925_SOLO affinity reset detected (got=0x%llx expected=0x%llx); "
            "falling back to big cluster 0x%llx\n",
            (unsigned long long)got_mask, (unsigned long long)g_cpu_topo.prime_mask, (unsigned long long)fb);
        bump_cpu_affinity_epoch(false, "x925-solo fallback");
    }
}

bool plat_render_verify_solo_affinity(void) {
    if (plat_cpu_affinity_mode() != PLAT_CPU_AFFINITY_X925_SOLO) return true;
    uint64_t got = 0;
    bool retried_ok = false;
    if (plat_x925_solo_verify_mask(&g_cpu_topo, android_read_self_cpu_mask, android_write_self_cpu_mask,
                                   NULL, &got, &retried_ok)) {
        if (retried_ok) {
            LOG("[android] X925_SOLO affinity restored to 0x%llx (was 0x%llx)\n",
                (unsigned long long)g_cpu_topo.prime_mask, (unsigned long long)got);
        }
        return true;
    }
    x925_solo_fallback_to_big(got);
    return false;
}

void plat_render_thread_pin(void) {
    int mode = plat_cpu_affinity_mode();
    if (mode != 0 && g_cpu_topo.valid) {
        uint64_t rmask = plat_cpu_topo_mask_for_role(&g_cpu_topo, mode, PLAT_CPU_ROLE_RENDER);
        errno = 0;
        bool ok = plat_thread_pin_role(0, PLAT_CPU_ROLE_RENDER);
        LOG("[android] render thread pinned to cluster 0x%llx (%d cores): %s\n",
            (unsigned long long)rmask, plat_cpu_popcnt64(rmask), ok ? "ok" : (errno ? strerror(errno) : "unavailable"));
        if (!ok && mode == PLAT_CPU_AFFINITY_X925_SOLO) x925_solo_fallback_to_big(0);
        return;
    }
    if (g_cpu_topo.valid) plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
    const char *e = getenv("LARECOMP_RENDER_BIG");
    extern bool vk_low_ram(void);
    if (e ? !atoi(e) : !vk_low_ram()) return;
    long best = 0, mhz[64] = {0};
    int n = 0;
    for (int c = 0; c < 64; c++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (fscanf(f, "%ld", &mhz[c]) != 1) mhz[c] = 0;
        fclose(f);
        if (mhz[c] > best) best = mhz[c];
        n = c + 1;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    int k = 0;
    for (int c = 0; c < n; c++)
        if (mhz[c] == best) {
            CPU_SET(c, &set);
            k++;
        }
    if (!best || k == 0 || k == n) return;
    int r = sched_setaffinity(0, sizeof set, &set);
    LOG("[android] render thread on the %d fastest cores (%ld MHz): %s\n", k, best / 1000, r ? strerror(errno) : "ok");
}

void plat_thread_unpin(void) {
    int mode = plat_cpu_affinity_mode();
    if (mode == PLAT_CPU_AFFINITY_X925_SOLO && g_cpu_topo.valid) {
        plat_thread_pin_role(0, PLAT_CPU_ROLE_AUX);
        uclamp_min_thread();
        return;
    }
    if ((atomic_load_explicit(&g_pinned, memory_order_acquire) || mode != 0 ||
         atomic_load_explicit(&g_ui_mask_was_subset, memory_order_acquire)) &&
        g_all_cores_valid)
        sched_setaffinity(0, sizeof g_all_cores, &g_all_cores);
    uclamp_min_thread();
}

static void pin_to_fastest_cores(void) {
    if (!getenv("LARECOMP_PIN")) return;
    pthread_once(&g_topo_once, plat_cpu_topo_init);
    long best = 0, mhz[CPU_SETSIZE] = {0};
    int n = 0;
    for (int c = 0; c < CPU_SETSIZE && c < 64; c++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (fscanf(f, "%ld", &mhz[c]) != 1) mhz[c] = 0;
        fclose(f);
        if (mhz[c] > best) best = mhz[c];
        n = c + 1;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    int k = 0;
    for (int c = 0; c < n; c++)
        if (mhz[c] == best) {
            CPU_SET(c, &set);
            k++;
        }
    if (!best || k == 0 || k == n) return;  // (one cluster: nothing to pick)
    if (!g_all_cores_valid && sched_getaffinity(0, sizeof g_all_cores, &g_all_cores) == 0)
        g_all_cores_valid = true;
    if (!g_all_cores_valid) return;
    atomic_store_explicit(&g_pinned, true, memory_order_release);  // (before: child threads restore g_all_cores)
    int r = sched_setaffinity(0, sizeof set, &set);
    LOG("[android] presenting thread on the %d fastest cores (%ld MHz): %s\n", k, best / 1000, r ? strerror(errno) : "ok");
}

// One session for both threads by default (the presenting thread and the render thread; LARECOMP_ADPF_SPLIT=1 for
// two separate sessions). The presenting thread reports the frame's critical path (max of both threads' busy times).
typedef struct AWorkDuration AWorkDuration;
static int loaded;  // 0 untried, 1 on, -1 off, -2 disabled
static int s_split = -1;
static int s_errors, s_last_error, s_recreated;
static int32_t s_presenting_tid, s_render_tid;
static int32_t s_guest_tids[3];
static int s_guest_ntids;
static uint32_t s_guest_gen, s_applied_guest_gen;
static int32_t s_pinned_present_tid;
static int s_session_threads;
static float s_target_ms, s_work_ms, s_game_ms, s_render_ms;
static int s_game_cpu = -1, s_render_cpu = -1;
static _Atomic uint32_t g_adpf_resume_gen;

void plat_adpf_on_resume(void) {
    atomic_fetch_add_explicit(&g_adpf_resume_gen, 1, memory_order_release);
}

static pthread_mutex_t adpf_lock = PTHREAD_MUTEX_INITIALIZER;

static int adpf_collect_tids(int32_t out[5]) {
    int n = 0;
    int32_t cand[5] = {s_presenting_tid, s_render_tid, s_guest_tids[0], s_guest_tids[1], s_guest_tids[2]};
    for (int i = 0; i < 5; i++) {
        int32_t tid = cand[i];
        if (tid <= 0) continue;
        bool dup = false;
        for (int j = 0; j < n; j++) {
            if (out[j] == tid) { dup = true; break; }
        }
        if (!dup) out[n++] = tid;
    }
    return n;
}

void plat_adpf_set_guest_tids(const int32_t *tids, int count) {
    pthread_mutex_lock(&adpf_lock);
    int32_t next[3] = {0};
    int nn = 0;
    if (tids && count > 0) {
        for (int i = 0; i < count && nn < 3; i++) {
            int32_t tid = tids[i];
            if (tid <= 0 || tid == s_presenting_tid || tid == s_render_tid) continue;
            bool dup = false;
            for (int j = 0; j < nn; j++) {
                if (next[j] == tid) { dup = true; break; }
            }
            if (!dup) next[nn++] = tid;
        }
    }
    // Canonical ascending sort so rank swaps between equal-load guest threads do not trigger ADPF set_threads().
    for (int i = 1; i < nn; i++) {
        int32_t k = next[i];
        int j = i - 1;
        while (j >= 0 && next[j] > k) { next[j + 1] = next[j]; j--; }
        next[j + 1] = k;
    }
    bool changed = (nn != s_guest_ntids);
    if (!changed) {
        for (int i = 0; i < nn; i++) {
            if (next[i] != s_guest_tids[i]) { changed = true; break; }
        }
    }
    if (changed) {
        memcpy(s_guest_tids, next, sizeof s_guest_tids);
        s_guest_ntids = nn;
        s_guest_gen++;
    }
    pthread_mutex_unlock(&adpf_lock);
}

// Caller holds adpf_lock, including initialization and session replacement.
static void adpf_work_locked(int slot, uint64_t work_ns, uint64_t target_ns, uint64_t gpu_ns, uint64_t game_ns) {
    static APerformanceHintManager *(*get_manager)(void);
    static APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    static int (*report)(APerformanceHintSession *, int64_t);
    static int (*retarget)(APerformanceHintSession *, int64_t);
    static int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t);
    static void (*close_session)(APerformanceHintSession *);
    static int state[2];  // per slot: 0 untried, 1 on, -1 off
    static APerformanceHintSession *session[2];
    static uint64_t target[2];
    static uint64_t last_retarget_ns[2];
    static uint32_t s_applied_resume_gen;
    // (API 35+: a work duration with the GPU's time - the governor then raises the GPU's clock too)
    static AWorkDuration *(*wd_create)(void);
    static void (*wd_start)(AWorkDuration *, int64_t), (*wd_total)(AWorkDuration *, int64_t), (*wd_cpu)(AWorkDuration *, int64_t),
        (*wd_gpu)(AWorkDuration *, int64_t);
    static int (*report2)(APerformanceHintSession *, AWorkDuration *);
    static AWorkDuration *wd;
    uint32_t rgen = atomic_load_explicit(&g_adpf_resume_gen, memory_order_acquire);
    if (rgen != s_applied_resume_gen && slot == 0) {
        s_applied_resume_gen = rgen;
        for (int i = 0; i < 2; i++) {
            if (session[i] && close_session) close_session(session[i]);
            session[i] = NULL;
            if (state[i] > 0) state[i] = 0;
            target[i] = 0;
            last_retarget_ns[i] = 0;
        }
        s_pinned_present_tid = 0;
        s_session_threads = 0;
        s_recreated++;
    }
    if (loaded < 0 || state[slot] < 0) return;
    if (!loaded) {
        if (getenv("LARECOMP_NO_ADPF")) { loaded = -2; return; }
        loaded = -1;
        void *lib = dlopen("libandroid.so", RTLD_NOW);
        if (!lib) return;
        get_manager = (APerformanceHintManager * (*)(void)) dlsym(lib, "APerformanceHint_getManager");
        create = (APerformanceHintSession * (*)(APerformanceHintManager *, const int32_t *, size_t, int64_t))
            dlsym(lib, "APerformanceHint_createSession");
        report = (int (*)(APerformanceHintSession *, int64_t))dlsym(lib, "APerformanceHint_reportActualWorkDuration");
        retarget = (int (*)(APerformanceHintSession *, int64_t))dlsym(lib, "APerformanceHint_updateTargetWorkDuration");
        set_threads = (int (*)(APerformanceHintSession *, const int32_t *, size_t))dlsym(lib, "APerformanceHint_setThreads");
        close_session = (void (*)(APerformanceHintSession *))dlsym(lib, "APerformanceHint_closeSession");
        if (!get_manager || !create || !report || !retarget) return;
        wd_create = (AWorkDuration * (*)(void)) dlsym(lib, "AWorkDuration_create");
        wd_start = (void (*)(AWorkDuration *, int64_t))dlsym(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos");
        wd_total = (void (*)(AWorkDuration *, int64_t))dlsym(lib, "AWorkDuration_setActualTotalDurationNanos");
        wd_cpu = (void (*)(AWorkDuration *, int64_t))dlsym(lib, "AWorkDuration_setActualCpuDurationNanos");
        wd_gpu = (void (*)(AWorkDuration *, int64_t))dlsym(lib, "AWorkDuration_setActualGpuDurationNanos");
        report2 = (int (*)(APerformanceHintSession *, AWorkDuration *))dlsym(lib, "APerformanceHint_reportActualWorkDuration2");
        if (wd_create && wd_start && wd_total && wd_cpu && wd_gpu && report2) wd = wd_create();
        LOG("[android] performance hints with the GPU's time: %s\n", wd ? "yes" : "no (API < 35)");
        {   // (whether the GPU's clock can be read, logged once: below)
            void plat_gpu_clock_mhz(int *now_mhz, int *cap_mhz);
            int g, cap;
            plat_gpu_clock_mhz(&g, &cap);
        }
        loaded = 1;
    }
    if (s_split < 0) s_split = getenv("LARECOMP_ADPF_SPLIT") != NULL;

    // Target duration adjustment: default 20% margin (headroom for the governor to ramp clocks up before missing
    // vsync, target ~13.3 ms for 60 fps; LARECOMP_ADPF_MARGIN=n to change, =0 to disable; LARECOMP_ADPF_TARGET_US=n)
    static int target_override_us = -1, margin_pct = -1;
    if (target_override_us < 0) {
        const char *to = getenv("LARECOMP_ADPF_TARGET_US");
        target_override_us = to ? atoi(to) : 0;
        const char *mp = getenv("LARECOMP_ADPF_MARGIN");
        margin_pct = mp ? atoi(mp) : 20;
    }
    if (target_override_us > 0) target_ns = (uint64_t)target_override_us * 1000ull;
    else if (margin_pct > 0 && margin_pct < 100) target_ns = target_ns * (100 - margin_pct) / 100;

    if (slot == 0) {  // Presenting thread (game's main loop)
        s_presenting_tid = (int32_t)gettid();
        s_game_cpu = sched_getcpu();
        float gms = (float)(game_ns ? game_ns : work_ns) / 1e6f;
        s_game_ms = s_game_ms > 0 ? s_game_ms * 0.9f + gms * 0.1f : gms;
        s_work_ms = (float)work_ns / 1e6f;
        s_target_ms = (float)target_ns / 1e6f;
    } else {          // Render thread (Vulkan command translation)
        s_render_tid = (int32_t)gettid();
        s_render_cpu = sched_getcpu();
        float rms = (float)work_ns / 1e6f;
        s_render_ms = s_render_ms > 0 ? s_render_ms * 0.9f + rms * 0.1f : rms;
    }

    // Only the presenting thread owns the unified session; render publishes telemetry.
    if (!s_split && slot != 0) return;

    APerformanceHintManager *m = get_manager();
    if (!m) return;

    // A session the system won't create isn't asked for again each frame: every try is a Binder call, and Android 12
    // closed the app for "Too many Binders sent to SYSTEM" after 3-4 minutes - 4625 createHintSession calls in its bug
    // report (#544, Adreno 660). 10 s between tries, none after the third failure.
    static uint64_t create_retry_ns;
    static int create_fails;
    static int s_pinned_present_mode = 0;
    if (!s_split) {
        int mode = plat_cpu_affinity_mode();
        if (slot == 0 && s_presenting_tid > 0 && (s_presenting_tid != s_pinned_present_tid || mode != s_pinned_present_mode)) {
            if (mode != 0 && g_cpu_topo.valid) {
                uint64_t pmask = plat_cpu_topo_mask_for_role(&g_cpu_topo, mode, PLAT_CPU_ROLE_PRESENT);
                if (!pmask) {
                    if (s_pinned_present_mode != 0) plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
                    s_pinned_present_tid = s_presenting_tid;
                    s_pinned_present_mode = mode;
                } else if (plat_thread_pin_role(0, PLAT_CPU_ROLE_PRESENT)) {
                    s_pinned_present_tid = s_presenting_tid;
                    s_pinned_present_mode = mode;
                    LOG("[android] presenting thread (%d) pinned to cluster 0x%llx (%d cores): ok\n",
                        s_presenting_tid, (unsigned long long)pmask, plat_cpu_popcnt64(pmask));
                }
            } else {
                if (s_pinned_present_mode != 0) plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
                s_pinned_present_tid = s_presenting_tid;
                s_pinned_present_mode = 0;
            }
        }
        // --- Single session mode (presenting + render + up to 3 hot guest threads in session[0]) ---
        int32_t tids[5];
        int ntids = adpf_collect_tids(tids);
        if (!session[0]) {
            if (create_fails >= 3 || plat_now_ns() < create_retry_ns) return;
            if (slot == 0 && !(mode != 0 && g_cpu_topo.valid)) pin_to_fastest_cores();
            if (ntids > 0) {
                session[0] = create(m, tids, (size_t)ntids, (int64_t)target_ns);
                if (session[0]) {
                    s_session_threads = ntids;
                    s_applied_guest_gen = s_guest_gen;
                    target[0] = target_ns;
                    state[0] = 1;
                    create_fails = 0;
                    LOG("[android] performance hint single session (%d thread%s): on\n", ntids, ntids > 1 ? "s" : "");
                    if (mode != 0 && g_cpu_topo.valid) {
                        plat_thread_pin_role(0, PLAT_CPU_ROLE_PRESENT);
                        bump_cpu_affinity_epoch(false, "adpf-session");
                    }
                } else {
                    s_errors++;
                    s_last_error = errno;
                    create_retry_ns = plat_now_ns() + 10000000000ull;
                    LOG("[android] performance hint session not created (error %d)%s\n", errno,
                        ++create_fails >= 3 ? ": not asked for again" : ": again in 10 s");
                }
            }
        } else if (ntids > 0 && (s_session_threads != ntids || s_applied_guest_gen != s_guest_gen)) {
            int ok = 0;
            if (set_threads) {
                int r = set_threads(session[0], tids, (size_t)ntids);
                if (r == 0) {
                    ok = 1;
                    s_session_threads = ntids;
                    s_applied_guest_gen = s_guest_gen;
                    LOG("[android] performance hint session updated: %d threads (guests=%d)\n", ntids, s_guest_ntids);
                    if (mode != 0 && g_cpu_topo.valid) {
                        plat_thread_pin_role(0, PLAT_CPU_ROLE_PRESENT);
                        bump_cpu_affinity_epoch(false, "adpf-session");
                    }
                } else {
                    s_errors++;
                    s_last_error = r;
                }
            }
            if (!ok) {
                if (close_session) close_session(session[0]);
                session[0] = create(m, tids, (size_t)ntids, (int64_t)target_ns);
                if (!session[0] && s_guest_ntids > 0) {
                    s_guest_ntids = 0;
                    memset(s_guest_tids, 0, sizeof s_guest_tids);
                    ntids = adpf_collect_tids(tids);
                    if (ntids > 0) session[0] = create(m, tids, (size_t)ntids, (int64_t)target_ns);
                }
                if (session[0]) {
                    s_session_threads = ntids;
                    s_applied_guest_gen = s_guest_gen;
                    s_recreated++;
                    LOG("[android] performance hint session recreated with %d threads (guests=%d): on\n",
                        ntids, s_guest_ntids);
                    if (mode != 0 && g_cpu_topo.valid) {
                        plat_thread_pin_role(0, PLAT_CPU_ROLE_PRESENT);
                        bump_cpu_affinity_epoch(false, "adpf-session");
                    }
                } else {  // (the old one closed: the branch above asks again, with its waits)
                    s_errors++;
                    s_last_error = errno;
                    create_retry_ns = plat_now_ns() + 10000000000ull;
                    ++create_fails;
                }
            }
        }
        if (slot != 0 || !session[0]) return;  // Render thread doesn't report separately in single-session mode

        if (target_ns != target[0]) {
            uint64_t diff_ns = target_ns > target[0] ? target_ns - target[0] : target[0] - target_ns;
            uint64_t now_rt = plat_now_ns();
            bool major_jump = diff_ns >= 2000000ull;  // >= 2.0 ms mode switch updates immediately
            if (major_jump || (diff_ns >= 500000ull && (!last_retarget_ns[0] || now_rt - last_retarget_ns[0] >= 500000000ull))) {
                int r = retarget(session[0], (int64_t)target_ns);
                if (r != 0) { s_errors++; s_last_error = r; }
                target[0] = target_ns;
                last_retarget_ns[0] = now_rt;
            }
        }
        if (gpu_ns && wd) {
            int64_t now = (int64_t)plat_now_ns(), cpu = (int64_t)(work_ns ? work_ns : 1), gpu = (int64_t)gpu_ns;
            wd_start(wd, now - (cpu > gpu ? cpu : gpu));
            wd_total(wd, cpu > gpu ? cpu : gpu);
            wd_cpu(wd, cpu);
            wd_gpu(wd, gpu);
            int r = report2(session[0], wd);
            if (r != 0) {
                s_errors++;
                s_last_error = r;
                static bool told;
                if (!told) { told = true; LOG("[android] performance hint with GPU: error %d\n", r); }
            } else {
                return;
            }
        }
        if (work_ns) {
            int r = report(session[0], (int64_t)work_ns);
            if (r != 0) {
                s_errors++;
                s_last_error = r;
                static bool told;
                if (!told) { told = true; LOG("[android] performance hint report error %d\n", r); }
            }
        }
    } else {
        // --- Split session mode (one session per thread) ---
        if (!state[slot]) {
            state[slot] = -1;
            if (slot == 0) pin_to_fastest_cores();
            int32_t tid = (int32_t)gettid();
            session[slot] = create(m, &tid, 1, (int64_t)target_ns);
            LOG("[android] performance hint session (%s thread): %s\n", slot ? "render" : "presenting",
                session[slot] ? "on" : "not available");
            if (!session[slot]) { s_errors++; s_last_error = errno; return; }
            target[slot] = target_ns;
            state[slot] = 1;
            s_session_threads = (session[0] ? 1 : 0) + (session[1] ? 1 : 0);
        }
        if (!session[slot]) return;
        if (target_ns != target[slot]) {
            int r = retarget(session[slot], (int64_t)target_ns);
            if (r != 0) { s_errors++; s_last_error = r; }
            target[slot] = target_ns;
        }
        if (slot == 0 && gpu_ns && wd) {
            int64_t now = (int64_t)plat_now_ns(), cpu = (int64_t)(work_ns ? work_ns : 1), gpu = (int64_t)gpu_ns;
            wd_start(wd, now - (cpu > gpu ? cpu : gpu));
            wd_total(wd, cpu > gpu ? cpu : gpu);
            wd_cpu(wd, cpu);
            wd_gpu(wd, gpu);
            int r = report2(session[slot], wd);
            if (r != 0) { s_errors++; s_last_error = r; }
            else return;
        }
        if (work_ns) {
            int r = report(session[slot], (int64_t)work_ns);
            if (r != 0) { s_errors++; s_last_error = r; }
        }
    }
}

static void adpf_work(int slot, uint64_t work_ns, uint64_t target_ns, uint64_t gpu_ns, uint64_t game_ns) {
    pthread_mutex_lock(&adpf_lock);
    adpf_work_locked(slot, work_ns, target_ns, gpu_ns, game_ns);
    pthread_mutex_unlock(&adpf_lock);
}

void plat_frame_work(uint64_t work_ns, uint64_t target_ns) { adpf_work(0, work_ns, target_ns, 0, work_ns); }
void plat_frame_work_gpu(uint64_t cpu_ns, uint64_t gpu_ns, uint64_t target_ns, uint64_t game_ns) {
    adpf_work(0, cpu_ns, target_ns, gpu_ns, game_ns);
}
void plat_render_work(uint64_t work_ns, uint64_t target_ns) { adpf_work(1, work_ns, target_ns, 0, 0); }

// The GPU's clock now and the system's cap on it, MHz, from the kernel (Adreno: kgsl-3d0 gpuclk and max_gpuclk, in Hz),
// for the log - where the frame rate drops to 20 fps and the tries at 30 fail, whether the clock sat low (#557, #367;
// Swap2-Native saw an Adreno 830's cap walked down by the system after a menu). -1 each when the system doesn't let
// the app read them (adb's shell can't on the POCO F7 Ultra); the first call logs which.
static int gpu_clock_file(const char *name) {
    char p[96];
    snprintf(p, sizeof p, "/sys/class/kgsl/kgsl-3d0/%s", name);
    return open(p, O_RDONLY | O_CLOEXEC);
}
static int gpu_clock_read(int fd) {
    char b[32];
    ssize_t n = fd >= 0 ? pread(fd, b, sizeof b - 1, 0) : -1;
    if (n <= 0) return -1;
    b[n] = 0;
    long long hz = atoll(b);
    return hz > 1000000 ? (int)(hz / 1000000) : hz > 0 ? (int)hz : -1;  // (Hz; some kernels say MHz)
}
void plat_gpu_clock_mhz(int *now_mhz, int *cap_mhz) {
    static int fd_now = -2, fd_cap = -2;
    if (fd_now == -2) {
        fd_now = gpu_clock_file("gpuclk");
        int e1 = fd_now < 0 ? errno : 0;
        fd_cap = gpu_clock_file("max_gpuclk");
        int a = gpu_clock_read(fd_now), c = gpu_clock_read(fd_cap);
        LOG("[android] GPU clock: %s%s\n", a > 0 ? "readable" : "not readable",
            a > 0 ? "" : e1 == EACCES ? " (permission denied)" : e1 ? " (no kgsl-3d0)" : "");
        if (a > 0) LOG("[android] GPU clock now %d MHz, cap %d MHz\n", a, c);
    }
    *now_mhz = gpu_clock_read(fd_now);
    *cap_mhz = gpu_clock_read(fd_cap);
}

void plat_adpf_stats(PlatAdpfStats *out) {
    if (!out) return;
    pthread_mutex_lock(&adpf_lock);
    memset(out, 0, sizeof(*out));
    out->state = loaded;
    out->sessions = s_split ? 2 : 1;
    out->threads = s_session_threads;
    out->errors = s_errors;
    out->last_error = s_last_error;
    out->recreated = s_recreated;
    out->target_ms = s_target_ms;
    out->work_ms = s_work_ms;
    out->game_ms = s_game_ms;
    out->render_ms = s_render_ms;
    out->game_cpu = s_game_cpu;
    out->render_cpu = s_render_cpu;
    pthread_mutex_unlock(&adpf_lock);
}
