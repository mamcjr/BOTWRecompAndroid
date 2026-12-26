// A small Horizon kernel: handles, threads, synchronization, memory, and the SVC dispatcher.
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/syscall.h>
#endif

#include "hle.h"
#include "kernel.h"
#include "platform/thread_name.h"

// ------------------------------------------------------------------ results
#undef R_OK
#define R_OK 0
#define R_TIMEOUT 0xEA01
#define R_CANCELLED 0xEC01
#define R_INVALID_HANDLE 0xE401
#define R_INVALID_STATE 0xFA01
#define R_INVALID_ADDRESS 0xCC01
#define R_NOT_FOUND 0xF201
#define R_INVALID_ENUM 0xF001
#define R_OUT_OF_RESOURCE 0xD001
#define R_INVALID_CORE 0xE801
#define R_INVALID_COMBINATION 0xF001

#define PSEUDO_THREAD 0xFFFF8000u
#define PSEUDO_PROCESS 0xFFFF8001u
#define WAITERS_BIT 0x40000000u

pthread_mutex_t g_klock = PTHREAD_MUTEX_INITIALIZER;
static __thread KThread *t_cur;

// ------------------------------------------------------------------ handle table
#define MAX_HANDLES 4096
static KObject *handles[MAX_HANDLES];

static uint32_t handle_alloc(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            return 0x100 + i;
        }
    }
    FATAL("out of handles\n");
}

KObject *handle_get(uint32_t h) {
    if (h == PSEUDO_THREAD) return &t_cur->obj;
    if (h < 0x101 || h >= 0x100 + MAX_HANDLES) return NULL;
    return handles[h - 0x100];
}

uint32_t kernel_new_handle(KObject *o) {
    pthread_mutex_lock(&g_klock);
    uint32_t h = handle_alloc(o);
    pthread_mutex_unlock(&g_klock);
    return h;
}

static void handle_close(uint32_t h) {
    KObject *o = handle_get(h);
    if (!o || h == PSEUDO_THREAD) return;
    handles[h - 0x100] = NULL;
    o->refs--;
}

// Threads blocked in WaitSynchronization; object signals wake only these (caller holds g_klock).
static KThread *g_syncwaiters;

static void wake(KThread *t) { pthread_cond_signal(&t->cond); }

void kernel_signal(KObject *o) {
    // caller holds g_klock
    o->signaled = true;
    for (KThread *t = g_syncwaiters; t; t = t->snext) {
        if (t->sync_overflow) { wake(t); continue; }
        for (int i = 0; i < t->sync_nobjs; i++)
            if (t->sync_objs[i] == o) { wake(t); break; }
    }
}

// ------------------------------------------------------------------ time

uint64_t rt_ticks(void) {
    // 19.2 MHz system tick (running the game's own code: the counter its rewritten reads see, native.c)
    if (native_on()) return native_ticks();
    uint64_t ns = plat_now_ns();
    static double scale = -1;
    if (scale < 0) scale = getenv("LARECOMP_TICK_SCALE") ? atof(getenv("LARECOMP_TICK_SCALE")) : 1.0;
    if (scale != 1.0) ns = (uint64_t)(ns * scale);
    return (uint64_t)((__uint128_t)ns * 192 / 10000);
}

// The kernel's timed waits (sleeps, timed waits on objects, condvars, arbiters) run on CLOCK_MONOTONIC: a deadline on the
// wall clock (CLOCK_REALTIME, the default of pthread_cond_timedwait) moves when Android sets the time - a network time
// correction or a time zone change backwards made a game thread's 100 ms sleep last until the clock caught up, minutes
// (seen as a freeze; peanuts-native dm/host/hle_thread.c wait_cv_init does the same, MIT). Every condition the
// kernel waits on with a deadline is made by kcond_init, so the clock it reads and the one it waits on agree.
#if defined(__linux__) || defined(__ANDROID__)
#define KCLOCK CLOCK_MONOTONIC
static void kcond_init(pthread_cond_t *c) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}
#else
#define KCLOCK CLOCK_REALTIME  // (macOS: no pthread_condattr_setclock)
static void kcond_init(pthread_cond_t *c) { pthread_cond_init(c, NULL); }
#endif

static void deadline(struct timespec *ts, int64_t timeout_ns) {
    clock_gettime(KCLOCK, ts);
    ts->tv_sec += timeout_ns / 1000000000;
    ts->tv_nsec += timeout_ns % 1000000000;
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}

// Sleep on the current thread's condition. Returns false on timeout. Caller holds g_klock.
static pthread_cond_t g_nothread_cond;  // (kcond_init, once: nothread_cond_init)
static pthread_once_t g_nothread_once = PTHREAD_ONCE_INIT;
static void nothread_cond_init(void) { kcond_init(&g_nothread_cond); }
// Time this thread spent blocked in the kernel (waits, sleeps): idle, not work. Frame pacing (exec.c vk_pace_frame)
// takes the presenting thread's: a frame's busy time is its period minus this.
__thread uint64_t g_blocked_ns;

static void add_blocked_ns(KThread *t, uint64_t dt) {
    if (t) t->blocked_ns += dt;
    else g_blocked_ns += dt;
}

uint64_t kernel_blocked_ns(void) { return g_blocked_ns + (t_cur ? t_cur->blocked_ns : 0); }

static bool kwait(int64_t timeout_ns, const struct timespec *ts) {
    KThread *t = t_cur;
    if (!t) pthread_once(&g_nothread_once, nothread_cond_init);
    pthread_cond_t *cv = t ? &t->cond : &g_nothread_cond;
    uint64_t t0 = plat_now_ns();
    bool r = true;
    if (timeout_ns < 0) pthread_cond_wait(cv, &g_klock);
    else r = pthread_cond_timedwait(cv, &g_klock, ts) == 0;
    add_blocked_ns(t, plat_now_ns() - t0);
    return r;
}

// ------------------------------------------------------------------ memory map
typedef struct { uint64_t addr, size; uint32_t type, perm; } Region;
static Region regions[1024];
static int nregions;
static uint64_t heap_size;
#ifdef __ANDROID__
static uint64_t tls_next;  // (TLS_BASE moves with the window: kernel_init sets it)
#else
static uint64_t tls_next = TLS_BASE;
#endif
uint64_t kernel_heap_size(void) { return heap_size; }  // bytes from HEAP_BASE set by SetHeapSize
// Writable guest data regions (heap, mapped/physical memory, module .data): for debug/runtime memory scans.
int kernel_data_regions(uint64_t *addr, uint64_t *size, int max) {
    int n = 0;
    for (int i = 0; i < nregions && n < max; i++)
        if ((regions[i].perm & 2) && regions[i].type != 0xB && regions[i].type != 0xC) {
            addr[n] = regions[i].addr; size[n] = regions[i].size; n++;
        }
    return n;
}

// [addr, addr+size) inside the guest's window
static bool guest_range_ok(uint64_t addr, uint64_t size) {
    return addr >= GUEST_LO && addr <= GUEST_HI && size <= GUEST_HI - addr;
}

static void region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (nregions == 1024) FATAL("too many regions\n");
    plat_commit(addr, size);  // back it before the OS writes there (Windows: file reads into the heap)
    int i = nregions++;
    while (i > 0 && regions[i - 1].addr > addr) { regions[i] = regions[i - 1]; i--; }
    regions[i] = (Region){addr, size, type, perm};
}

static void region_remove(uint64_t addr) {
    for (int i = 0; i < nregions; i++) {
        if (regions[i].addr == addr) {
            memmove(&regions[i], &regions[i + 1], (nregions - i - 1) * sizeof(Region));
            nregions--;
            return;
        }
    }
}

static void query_memory(uint64_t addr, uint64_t out) {
    uint64_t prev_end = 0;
    uint64_t info[5] = {0};  // addr, size, type|attr<<32, perm|ipc<<32, device|pad<<32
    for (int i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        if (addr >= r->addr && addr < r->addr + r->size) {
            info[0] = r->addr;
            info[1] = r->size;
            info[2] = r->type;
            info[3] = r->perm;
            memcpy((void *)out, info, 0x28);
            return;
        }
        if (addr < r->addr) {
            info[0] = prev_end;
            info[1] = r->addr - prev_end;
            memcpy((void *)out, info, 0x28);
            return;
        }
        prev_end = r->addr + r->size;
    }
    info[0] = prev_end;
    info[1] = (1ull << 39) - prev_end;
    memcpy((void *)out, info, 0x28);
}

// ------------------------------------------------------------------ threads
static uint64_t next_thread_id = 0x50;

// ------------------------------------------------------------------ in-place reboot
// Recompiled guest code can't be killed from outside, so a reboot (runtime/main.c) sets g_rt_unwind, wakes every
// waiting thread, and each guest thread longjmps back to thread_main at its next safe point: rt_svc (entry and
// exit), an HLE call (runtime/dispatch.c), or a kernel wait (which returns early while g_rt_unwind is set). The
// frames dropped are recompiled code (its state lives in guest memory, which is wiped next) and HLE functions;
// none of those hold a host lock across a call into the guest, so nothing stays locked. svcExitThread ends a
// thread the same way.
volatile int g_rt_unwind;
static KThread *g_threads;  // every thread of this boot (g_klock)

void rt_unwind_point(void) {
    if (__builtin_expect(g_rt_unwind, 0) && t_cur) longjmp(t_cur->unwind, 1);
}

#ifdef __ANDROID__
// ---- core 0, one thread at a time (LARECOMP_NO_CORE0=1: off)
// On the Switch the threads of one core take turns: one runs until it blocks in the kernel (a wait, a sleep, a yield,
// an IPC request), and only then does another of that core run. The game relies on it. Its job workers are created
// for the main thread's core (core -2: the process's, 0) at the main thread's priority, so to the main thread a
// worker's "run the job, then tell its owner" is one step - here, with every thread truly parallel, the main thread
// sometimes moved on between the two and the worker told an owner that was gone (2026-10-16: crashes, and a hang
// when the notification was skipped instead: hle/job_race.c). So the threads of core 0 take turns here too: a runnable
// queue, held while the thread runs and handed on at its blocking SVCs (and around the host's long waits for the
// renderer: kernel_blocking_begin / _end). Cores 1-3 stay parallel by default.
// LARECOMP_CORE_LOCKS=<mask> (default 1: core 0 only; 7: cores 0-2): the same turns on those cores too, as on the
// Switch, where two threads of one core never run at once. #401 (Mali-G1, 0.4.8): the main thread looped forever in
// a corrupted list of the effect system (nw::eft2::System at main+0x658f0, list walk at main+0x4e9c0); the game's
// effect code picks a 0x830-byte work context by a TLS slot, or GetCurrentCoreNumber() for a thread without one
// (main+0x105b5c8), so two such threads of core 1 or 2 running at once here share one context.
static pthread_mutex_t c0_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c0_cv = PTHREAD_COND_INITIALIZER;
static struct { KThread *head, *tail, *holder; uint64_t since; } cq[4];  // (c0_m) each core's queue and its holder
#define c0_head cq[0].head
#define c0_tail cq[0].tail
#define c0_holder cq[0].holder  // (c0_m) the thread that has core 0, since c0_since
#define c0_since cq[0].since
static int c0_on = -1;
static bool c0_ready;
static unsigned core_locks = 1;  // the cores whose threads take turns (bit n: core n)
bool g_core_turns_past0;
static int cq_nwaiters[4];

// Priorities (LARECOMP_TURN_PRIO; default: on when cores past 0 take turns, Settings > Switch-style core turns). On the
// Switch a thread that becomes runnable takes its core from a running one of lower priority (a higher number) at once;
// here a core's queue is kept in priority order (first come first among equals) and the holder of lower priority is
// asked to give the turn up at its next safe point - the next function the lifted game enters (cpu.h FN_ENTER,
// fnprof.c) or its next return from a host function (kernel_hle_leave: Native mode's only one, besides blocking),
// never inside a host function the game called (it may hold the runtime's locks there). Why: with turns on cores 0-2, a
// low-priority game thread's pass over the map's placement objects (1.9.0 main+0x15453d0, ~43 ms in Recompiled mode,
// every 10 s in Zora's Domain) kept a job worker's core and stalled the frame (simpleperf, POCO F7 Ultra, 14/12).
// There (Recompiled, turns on cores 0-2, 2 x 45 s): without it 1% low 26.0 / 25.0 fps, 3 / 4 frames over 40 ms (one
// every 10 s); with it 27.2 / 26.8, 1 / 1. Native: 29.5 / 29.6, none over 40 ms (with the job-queue wait, hle/jobq.c).
static int turn_prio;
static int c0_nyield;  // (c0_m) threads asked to give their turn up (g_fnprof bit 4: FN_ENTER calls the safe point)
static struct { uint64_t asked, given; } yield_stat;  // (c0_m)
static uint64_t inh_stat;  // (c0_m) priorities passed to a mutex's owner (turn_inherit)

// Telemetry (c0_m; issue #41: how much of a frame goes to waiting for core 0, against a slow clock): every 30 s one log
// line - how often core 0 changed hands, the waits for it (total, longest) and how much of the time it was held.
static struct { uint64_t start, takes, waited, longest, held; } c0_stat;
static void c0_held_until(uint64_t now) {
    if (c0_holder) c0_stat.held += now - c0_since;
}
static void c0_stat_log(uint64_t now) {
    if (!c0_stat.start) { c0_stat.start = now; return; }
    uint64_t span = now - c0_stat.start;
    if (span < 30000000000ull) return;
    LOG("[kernel] core 0, last %.0f s: %llu takes, waited %.0f ms in all (longest %.1f ms), held %.0f%% of the time\n",
        span / 1e9, (unsigned long long)c0_stat.takes, c0_stat.waited / 1e6, c0_stat.longest / 1e6,
        100.0 * (double)c0_stat.held / (double)span);
    if (turn_prio) {
        LOG("[kernel] turns by priority, last %.0f s: %llu holders asked to give way, %llu gave it at a safe point, %llu "
            "mutex owners took a waiter's priority\n", span / 1e9, (unsigned long long)yield_stat.asked,
            (unsigned long long)yield_stat.given, (unsigned long long)inh_stat);
        memset(&yield_stat, 0, sizeof yield_stat);
        inh_stat = 0;
    }
    memset(&c0_stat, 0, sizeof c0_stat);
    c0_stat.start = now;
}

// Optional cooperative slices: request a handoff at the next function entry/SVC, never run two owners at once.
// BOTW's busy waits depend on workers on other cores, handled by SetThreadCoreMask, not by forcing a handoff.
// (LARECOMP_C0_SLICE_MS: the slice; default 0)
extern volatile int g_fnprof;  // runtime/fnprof.c
static int c0_nevicted;  // (c0_m)
static uint64_t c0_slice_ns;  // affinity handles BOTW's cross-core waits; slicing is diagnostic only
static void *core0_slicer(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec ts = {0, 2000000};
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&c0_m);
        if (c0_holder && c0_head && !c0_holder->core0_evicted && plat_now_ns() - c0_since > c0_slice_ns) {
            static uint64_t n;
            if (n++ < 10 || ENV("LARECOMP_LOG_C0"))
                LOG("[kernel] core 0: t%llu ran %llums without blocking, handoff requested\n", (unsigned long long)c0_holder->id,
                    (unsigned long long)((plat_now_ns() - c0_since) / 1000000));
            __atomic_store_n(&c0_holder->core0_evicted, true, __ATOMIC_RELEASE);
            if (c0_nevicted++ == 0) __atomic_fetch_or(&g_fnprof, 2, __ATOMIC_SEQ_CST);
            // The old owner must reach a safe point before another thread can run. Merely clearing the owner
            // here lets both execute guest code at once, corrupting the game's supposedly serial work queues.
        }
        pthread_mutex_unlock(&c0_m);
    }
    return NULL;
}

static pthread_once_t c0_once = PTHREAD_ONCE_INIT;
static void core0_init(void) {
    c0_on = !getenv("LARECOMP_NO_CORE0");
    const char *cl = getenv("LARECOMP_CORE_LOCKS");
    extern __attribute__((weak)) bool settings_core_turns(void);  // (settings.c; absent in the tests)
    if (cl && *cl) core_locks = (unsigned)strtoul(cl, NULL, 0) & 0xF;
    else if (settings_core_turns && settings_core_turns()) core_locks = 7;  // (Settings > Switch-style core turns)
    if (!c0_on) core_locks = 0;
    if (core_locks != 1) LOG("[kernel] threads take turns on cores (mask) %#x (LARECOMP_CORE_LOCKS)\n", core_locks);
    const char *tp = getenv("LARECOMP_TURN_PRIO");
    turn_prio = tp && *tp ? atoi(tp) != 0 : (core_locks & ~1u) != 0;
    if (turn_prio) LOG("[kernel] core turns by priority: a waiter of higher priority takes the turn at the holder's next "
                       "safe point (LARECOMP_TURN_PRIO)\n");
    const char *e = getenv("LARECOMP_C0_SLICE_MS");
    if (e && atoi(e) > 0) c0_slice_ns = (uint64_t)atoi(e) * 1000000;
    if (c0_on && c0_slice_ns) {
        pthread_t th;
        pthread_create(&th, NULL, core0_slicer, NULL);
        pthread_detach(th);
    }
    __atomic_store_n(&g_core_turns_past0, c0_on && (core_locks & ~1u) != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&c0_ready, true, __ATOMIC_RELEASE);
}
// A thread's priority for its core's turn: its own, or a higher one it inherits while it holds a mutex a thread of
// higher priority waits for (turn_inh, svc_arbitrate_lock - as Horizon's mutexes do)
static int eprio(const KThread *t) {
    int i = __atomic_load_n(&t->turn_inh, __ATOMIC_RELAXED);
    return i && i < t->prio ? i : t->prio;
}
// Queue t for core's turn in priority order, after the waiters of the same priority, and ask a holder of lower
// priority to give way (caller holds c0_m)
static void cq_insert(int core, KThread *t) {
    int p = eprio(t);
    KThread **q = &cq[core].head;
    while (*q && eprio(*q) <= p) q = &(*q)->core0_next;
    t->core0_next = *q;
    *q = t;
    if (!t->core0_next) cq[core].tail = t;
    KThread *h = cq[core].holder;
    if (h && h != t && eprio(h) > p && !h->turn_yield) {
        __atomic_store_n(&h->turn_yield, true, __ATOMIC_RELEASE);
        if (c0_nyield++ == 0) __atomic_fetch_or(&g_fnprof, 4, __ATOMIC_SEQ_CST);
        yield_stat.asked++;
        static int nlog;
        if (nlog < 10 || ENV("LARECOMP_LOG_C0"))
            nlog++, LOG("[kernel] core %d: t%llu (priority %d) waits, t%llu (priority %d) asked to give way after "
                        "%.1f ms\n", core, (unsigned long long)t->id, p, (unsigned long long)h->id, eprio(h),
                        (plat_now_ns() - cq[core].since) / 1e6);
    }
}
// owner holds a mutex that a thread of priority p now waits for (svc_arbitrate_lock, caller holds g_klock): owner
// takes that priority for its core's turn until it lets a mutex go - moved up its core's queue if it waits there,
// and the holder of that core asked to give way (on the Switch it takes the core at once). The main thread waited
// 30 ms every 10 s for a mutex whose owner (priority 48) waited for core 2's turn behind the thread doing the map's
// placement pass (also 48), Recompiled mode, Zora's Domain, POCO 14/12.
static void turn_inherit(KThread *owner, int p) {
    if (!turn_prio || !c0_on || eprio(owner) <= p) return;
    pthread_mutex_lock(&c0_m);
    __atomic_store_n(&owner->turn_inh, p, __ATOMIC_RELAXED);
    inh_stat++;
    for (int k = 0; k < 4; k++) {
        KThread **q = &cq[k].head, *prev = NULL;
        while (*q && *q != owner) prev = *q, q = &(*q)->core0_next;
        if (!*q) continue;
        *q = owner->core0_next;  // (out, and in again at its new place)
        if (cq[k].tail == owner) cq[k].tail = prev;
        owner->core0_next = NULL;
        cq_insert(k, owner);
        pthread_cond_broadcast(&c0_cv);
        break;
    }
    pthread_mutex_unlock(&c0_m);
}
// A holder's request to give way, done or no longer needed (caller holds c0_m)
static void yield_clear(KThread *t) {
    if (!t->turn_yield) return;
    __atomic_store_n(&t->turn_yield, false, __ATOMIC_RELEASE);
    if (--c0_nyield == 0) __atomic_fetch_and(&g_fnprof, ~4, __ATOMIC_SEQ_CST);
}
// Give up the turn t holds (caller holds c0_m)
static void core_drop(KThread *t) {
    yield_clear(t);
    if (!t->core0_held) return;
    t->core0_held = false;
    int k = t->lock_core;
    if (cq[k].holder == t) {
        if (!k) c0_held_until(plat_now_ns());
        cq[k].holder = NULL;
    }
    if (cq[k].head) pthread_cond_broadcast(&c0_cv);
}
static void core0_acquire(KThread *t) {
    if (!t) return;
    if (!__atomic_load_n(&c0_ready, __ATOMIC_ACQUIRE)) pthread_once(&c0_once, core0_init);
    if (!c0_on) return;
    int core0 = __atomic_load_n(&t->core, __ATOMIC_ACQUIRE);
    if (!t->core0_held && !__atomic_load_n(&t->core0_evicted, __ATOMIC_ACQUIRE) &&
        (core0 < 0 || core0 > 3 || !(core_locks & (1u << core0))))
        return;
    pthread_mutex_lock(&c0_m);
    if (t->core0_evicted) {
        __atomic_store_n(&t->core0_evicted, false, __ATOMIC_RELEASE);
        if (--c0_nevicted == 0) __atomic_fetch_and(&g_fnprof, ~2, __ATOMIC_SEQ_CST);
        core_drop(t);
    }
    for (;;) {
        int core = __atomic_load_n(&t->core, __ATOMIC_ACQUIRE);
        if (core < 0 || core > 3 || !(core_locks & (1u << core))) {  // (a core whose threads run in parallel)
            core_drop(t);
            break;
        }
        if (t->core0_held) {
            if (t->lock_core == core) break;
            core_drop(t);  // (moved to another core: that core's turn now)
        }
        if (!cq[core].holder && !cq[core].head && !g_rt_unwind) {
            uint64_t now = plat_now_ns();
            if (!core) {
                c0_stat.takes++;
                c0_stat_log(now);
            }
            t->core0_held = true;
            t->lock_core = core;
            cq[core].holder = t;
            cq[core].since = now;
            break;
        }
        // A removable queue lets SetThreadCoreMask move a waiter to another core without waiting for the current
        // owner to yield (that owner may itself be spinning for this worker).
        t->core0_next = NULL;
        if (!turn_prio) {
            if (cq[core].tail) cq[core].tail->core0_next = t;
            else cq[core].head = t;
            cq[core].tail = t;
        } else cq_insert(core, t);
        __atomic_fetch_add(&cq_nwaiters[core], 1, __ATOMIC_RELEASE);
        uint64_t t0 = plat_now_ns();
        while ((cq[core].holder || cq[core].head != t) && __atomic_load_n(&t->core, __ATOMIC_ACQUIRE) == core &&
               !g_rt_unwind)
            pthread_cond_wait(&c0_cv, &c0_m);
        uint64_t now = plat_now_ns(), w = now - t0;
        add_blocked_ns(t, w);
        if (!core) {
            c0_stat.takes++, c0_stat.waited += w;
            if (w > c0_stat.longest) c0_stat.longest = w;
            c0_stat_log(now);
        }
        KThread **p = &cq[core].head, *prev = NULL;
        while (*p != t) { prev = *p; p = &(*p)->core0_next; }
        *p = t->core0_next;
        if (cq[core].tail == t) cq[core].tail = prev;
        t->core0_next = NULL;
        __atomic_fetch_sub(&cq_nwaiters[core], 1, __ATOMIC_RELEASE);
        if (g_rt_unwind) {
            pthread_cond_broadcast(&c0_cv);
            break;
        }
        if (__atomic_load_n(&t->core, __ATOMIC_ACQUIRE) != core) {  // (moved meanwhile: the new core's turn)
            pthread_cond_broadcast(&c0_cv);
            continue;
        }
        t->core0_held = true;
        t->lock_core = core;
        cq[core].holder = t;
        cq[core].since = now;
        break;
    }
    pthread_mutex_unlock(&c0_m);
}

// Apply a pending migration or cooperative handoff at a guest safe point.
void kernel_preempt_point(void) {
    KThread *t = t_cur;
    if (!t) return;
    if (__atomic_load_n(&t->core0_evicted, __ATOMIC_ACQUIRE)) core0_acquire(t);
    // A waiter of higher priority (turn_prio): the turn goes to it, and this thread queues again behind it. Not inside a
    // host function the game called (hle_depth: the runtime's own locks may be held there).
    if (__atomic_load_n(&t->turn_yield, __ATOMIC_ACQUIRE) && !t->hle_depth) {
        pthread_mutex_lock(&c0_m);
        bool go = t->turn_yield && t->core0_held;
        if (go) yield_stat.given++, core_drop(t);  // (core_drop clears the request too)
        else yield_clear(t);
        pthread_mutex_unlock(&c0_m);
        if (go) core0_acquire(t);
    }
}

static void core0_release(KThread *t) {
    if (!t) return;
    if (!t->core0_held && !__atomic_load_n(&t->core0_evicted, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&t->turn_yield, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&c0_m);
    if (t->core0_evicted) {
        __atomic_store_n(&t->core0_evicted, false, __ATOMIC_RELEASE);
        if (--c0_nevicted == 0) __atomic_fetch_and(&g_fnprof, ~2, __ATOMIC_SEQ_CST);
    }
    core_drop(t);
    pthread_mutex_unlock(&c0_m);
}

// The SVCs a thread blocks in on the Switch (the core goes to another of its threads meanwhile)
static bool svc_blocks(uint32_t imm) {
    switch (imm) {
    case 0x0A: case 0x0B: case 0x18: case 0x1A: case 0x1C: case 0x21: case 0x22: case 0x34: case 0x43: return true;
    default: return false;
    }
}

// The host's own long waits on a guest thread (the GPU, the render thread): core 0 goes to its other threads meanwhile
// (the wait counts as blocked, as a kernel wait: the frame pacer measures the presenting thread's own work)
// Nested pairs count: only the outermost hands core 0 on and takes it back (vulkan/async.c's waits run inside
// objects.c's GPU waits - taking core 0 back at the inner end would hold it through the rest of the outer wait).
static __thread uint64_t g_tls_blocking_t0;
static __thread int g_tls_blocking_depth;
// With LARECOMP_CORE_LOCKS past core 0, a wait that ends inside a host function (native.c native_hle_c) takes the
// core's turn back only when that function returns to the game's code: the host code may still hold its own locks
// there (the first try, 2026-11-20: a core-1 thread back from push's queue-full wait waited for core 1's turn while
// holding a lock that core 1's holder, t87 in an NVN call, waited for - the game stopped at frame 59). The lifted
// game reaches host functions through rt_dispatch, not native_hle_c (dispatch.c hle_counted wraps those calls;
// the second try, without it, stopped at frame 60 the same way: t82 back from push with p_lock, t87 in
// vk_async_call waiting for p_lock while holding core 1's turn).
// Both are in the KThread (Cpu.thread), not in TLS: native_hle_c runs them for every call into the runtime, and a
// __thread access in a dlopened library goes through the dynamic TLS resolver - three a call, ~6-8% of the game's
// threads (simpleperf, POCO F7 Ultra, 1.9.0, 2026-11-30). A thread without a KThread has no turn to take back.
bool kernel_turns_past_core0(void) {
    if (!__atomic_load_n(&c0_ready, __ATOMIC_ACQUIRE)) pthread_once(&c0_once, core0_init);
    return __atomic_load_n(&g_core_turns_past0, __ATOMIC_RELAXED);
}
__attribute__((visibility("hidden"))) void kernel_hle_enter(Cpu *c) {
    if (!__atomic_load_n(&g_core_turns_past0, __ATOMIC_RELAXED) && !__atomic_load_n(&turn_prio, __ATOMIC_RELAXED)) return;
    KThread *t = c ? c->thread : t_cur;
    if (t) t->hle_depth++;
}
__attribute__((visibility("hidden"))) void kernel_hle_leave(Cpu *c) {
    if (!__atomic_load_n(&g_core_turns_past0, __ATOMIC_RELAXED) && !__atomic_load_n(&turn_prio, __ATOMIC_RELAXED)) return;
    KThread *t = c ? c->thread : t_cur;
    if (!t || --t->hle_depth > 0) return;
    if (t->turn_owed) t->turn_owed = false, core0_acquire(t);
    // (back in the game's code: a safe point for a waiter of higher priority too - Native mode's only one besides
    // the blocking SVCs)
    if (__atomic_load_n(&t->turn_yield, __ATOMIC_ACQUIRE)) kernel_preempt_point();
}
void kernel_blocking_begin(void) {
    KThread *t = t_cur;
    int *bd = t ? &t->blocking_depth : &g_tls_blocking_depth;
    if ((*bd)++) return;
    uint64_t *bt0 = t ? &t->blocking_t0 : &g_tls_blocking_t0;
    *bt0 = plat_now_ns();
    core0_release(t);
}
void kernel_blocking_end(void) {
    KThread *t = t_cur;
    int *bd = t ? &t->blocking_depth : &g_tls_blocking_depth;
    if (*bd <= 0 || --(*bd)) return;
    if (t && t->hle_depth > 0 && __atomic_load_n(&g_core_turns_past0, __ATOMIC_RELAXED))
        t->turn_owed = true;
    else
        core0_acquire(t);
    uint64_t *bt0 = t ? &t->blocking_t0 : &g_tls_blocking_t0;
    if (*bt0) add_blocked_ns(t, plat_now_ns() - *bt0);
    *bt0 = 0;
}

// ---- for the freeze watchdog (vulkan/watchdog.c): who has core 0, and where it is.
// The first 0.4.7 logs of #401 (Mali-G1, native mode): every thread waiting, a 100 ms sleep 10 s old, and the main
// thread "running" with core 0 - in no SVC and no marked host wait. Whether it spins in the game's code or sits in a
// host call nobody marked is what the fix depends on, so the watchdog asks: SIGUSR2 to the holder, whose handler
// keeps where it was (pc, lr, and the frame-pointer chain), read back by the watchdog. Async-signal-safe: plain
// stores into a static record, no locks, no allocation. No lock on the watchdog's side either (racy reads: a stale
// value is only a worse diagnostic).
#include <signal.h>
#include <ucontext.h>
#define C0_FRAMES 16
static struct { volatile uint64_t seq; uint64_t pc, lr, sp, fp, frames[C0_FRAMES]; int nframes; } c0_where;
static void c0_where_handler(int sig, siginfo_t *si, void *ctx) {
    (void)sig, (void)si;
    ucontext_t *uc = ctx;
    uint64_t sp = uc->uc_mcontext.sp, fp = uc->uc_mcontext.regs[29];
    c0_where.pc = uc->uc_mcontext.pc, c0_where.lr = uc->uc_mcontext.regs[30], c0_where.sp = sp, c0_where.fp = fp;
    int n = 0;
    // (the frame-pointer chain: [fp] = caller's fp, [fp+8] = return address; only inside this stack, upwards)
    for (uint64_t f = fp; n < C0_FRAMES && f >= sp && f < sp + (8u << 20) && !(f & 7); n++) {
        uint64_t next = ((const uint64_t *)(uintptr_t)f)[0], ret = ((const uint64_t *)(uintptr_t)f)[1];
        c0_where.frames[n] = ret;
        if (next <= f) { n++; break; }
        f = next;
    }
    c0_where.nframes = n;
    __atomic_add_fetch(&c0_where.seq, 1, __ATOMIC_RELEASE);
}

// Core 0's holder (id, for how long) and the threads queued for it; false when nobody holds it.
bool kernel_core0_info(uint64_t *id, uint64_t *held_ns, uint64_t *waiters, int max, int *nwaiters) {
    KThread *h = c0_holder;
    *nwaiters = 0;
    for (KThread *w = c0_head; w && *nwaiters < max; w = w->core0_next) waiters[(*nwaiters)++] = w->id;
    if (!h) return false;
    *id = h->id;
    uint64_t since = c0_since, now = plat_now_ns();
    *held_ns = now > since ? now - since : 0;
    return true;
}

// Where core 0's holder is right now (its host registers and frames); false if there is none or it didn't answer
// within ~200 ms (a thread stuck in the kernel with signals blocked).
static bool thread_where(KThread *h, uint64_t *pc, uint64_t *lr, uint64_t *frames, int max, int *nframes);
bool kernel_core0_where(uint64_t *pc, uint64_t *lr, uint64_t *frames, int max, int *nframes) {
    return thread_where(c0_holder, pc, lr, frames, max, nframes);
}

// The threads that run but stand still (in a host function, or holding a core's turn) and aren't core 0's holder
// (log_core0 shows that one): where each is, as for core 0's holder. LARECOMP_CORE_LOCKS=7 stopped the game with a
// core-1 thread in nvnTexturePoolRegisterTexture holding core 1 and another in nvnQueuePresentTexture, marked as
// waiting for room in an empty render queue: which host waits they sit in is what this shows. `fmt` names an address.
void kernel_log_stuck_stacks(void (*fmt)(char *out, size_t cap, uint64_t a)) {
    extern const char *hle_slot_name(uint64_t pc);
    for (KThread *t = g_threads; t; t = t->anext) {
        if (!t->started || t->finished || t == c0_holder) continue;
        uint32_t n = t->svc_now;
        bool in_host = hle_slot_name(t->cpu.pc) != NULL;
        if (n && !in_host) continue;  // (in an svc: the thread list says which)
        if (!in_host && !t->core0_held) continue;
        uint64_t pc = 0, lr = 0, fr[16];
        int nf = 0;
        if (!thread_where(t, &pc, &lr, fr, 16, &nf)) {
            LOG("[watchdog]   t%llu did not answer the signal\n", (unsigned long long)t->id);
            continue;
        }
        char a[200], b[200];
        fmt(a, sizeof a, pc), fmt(b, sizeof b, lr);
        LOG("[watchdog]   t%llu (host tid %d) is at pc %s, lr %s\n", (unsigned long long)t->id, (int)pthread_gettid_np(t->host),
            a, b);
        for (int i = 0; i < nf; i++) {
            fmt(a, sizeof a, fr[i]);
            LOG("[watchdog]     #%d %s\n", i, a);
        }
    }
}

static bool thread_where(KThread *h, uint64_t *pc, uint64_t *lr, uint64_t *frames, int max, int *nframes) {
    static bool installed;
    if (!installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = c0_where_handler;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGUSR2, &sa, NULL)) return false;
        installed = true;
    }
    if (!h) return false;
    uint64_t before = __atomic_load_n(&c0_where.seq, __ATOMIC_ACQUIRE);
    if (pthread_kill(h->host, SIGUSR2)) return false;
    for (int i = 0; i < 40 && __atomic_load_n(&c0_where.seq, __ATOMIC_ACQUIRE) == before; i++) {
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    if (__atomic_load_n(&c0_where.seq, __ATOMIC_ACQUIRE) == before) return false;
    *pc = c0_where.pc, *lr = c0_where.lr;
    int n = c0_where.nframes < max ? c0_where.nframes : max;
    for (int i = 0; i < n; i++) frames[i] = c0_where.frames[i];
    *nframes = n;
    return true;
}
#endif

static pthread_mutex_t g_main_thread_lock = PTHREAD_MUTEX_INITIALIZER;
static KThread *g_main_thread;

static void *thread_main(void *arg) {
    KThread *t = arg;
    t_cur = t;
    KThread *main_t = __atomic_load_n(&g_main_thread, __ATOMIC_ACQUIRE);
    if (t == main_t) plat_set_thread_name("hos-main");
    else plat_set_thread_name_fmt("hos-c%d-t%llu", t->core, (unsigned long long)t->id);
#ifdef __ANDROID__
    plat_thread_unpin();  // (not the presenting thread's fast cores: platform.h)
    __atomic_store_n(&t->host_tid, (int32_t)syscall(__NR_gettid), __ATOMIC_RELEASE);
#endif
    crash_handler_install();
    rt_set_fpcr(0);
#ifdef __ANDROID__
    if (!setjmp(t->unwind)) {
        core0_acquire(t);
        rt_unwind_point();
        guest_call(&t->cpu, t->entry);
    }
    core0_release(t);
    native_thread_end();
#else
    if (!setjmp(t->unwind)) guest_call(&t->cpu, t->entry);
#endif
    pthread_mutex_lock(&g_klock);
#ifdef __ANDROID__
    __atomic_store_n(&t->host_tid, 0, __ATOMIC_RELEASE);
    t->aff_promoted = false;
#endif
    t->finished = true;
    kernel_signal(&t->obj);
    pthread_mutex_unlock(&g_klock);
    t_cur = NULL;
    return NULL;
}

static KThread *thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core) {
    KThread *t = calloc(1, sizeof *t);
    kcond_init(&t->cond);
    t->obj.type = KOBJ_THREAD;
    t->entry = entry;
    t->prio = prio;
    t->core = core < 0 ? 0 : core;
    t->ideal_core = t->core;
    t->core_mask = 1ull << t->core;
    t->id = next_thread_id++;
    t->cpu.x[0] = arg;
    t->cpu.sp = stack_top & ~15ull;
    t->cpu.excl_addr = ~0ull;
    t->tlr = tls_next;
    tls_next += 0x200;
    t->cpu.tpidrro = t->tlr;
    t->cpu.thread = t;
    pthread_mutex_lock(&g_klock);
    t->anext = g_threads;
    g_threads = t;
    pthread_mutex_unlock(&g_klock);
    return t;
}

// Caller holds g_klock. Core ownership changes only at a guest safe point.
static uint32_t thread_set_core_mask(KThread *t, int ideal, uint64_t mask) {
    uint32_t result = R_OK;
    if (ideal == -2) { ideal = 0; mask = 1; }  // process default (GetInfo 20)
    if (ideal == -3) ideal = t->ideal_core;     // preserve preference
    if (ideal < -1 || ideal > 3 || (mask & ~0xFull)) result = R_INVALID_CORE;
    else if (!mask || (ideal >= 0 && !(mask & (1ull << ideal)))) result = R_INVALID_COMBINATION;
    int old_core = __atomic_load_n(&t->core, __ATOMIC_ACQUIRE), core = old_core;
    if (!result) {
        if (!(mask & (1ull << core))) core = ideal >= 0 ? ideal : __builtin_ctzll(mask);
        t->ideal_core = ideal;
        t->core_mask = mask;
#ifdef __ANDROID__
        pthread_mutex_lock(&c0_m);
#endif
        __atomic_store_n(&t->core, core, __ATOMIC_RELEASE);
#ifdef __ANDROID__
        if (core != old_core && t->started && c0_on && !t->core0_evicted) {
            __atomic_store_n(&t->core0_evicted, true, __ATOMIC_RELEASE);
            if (c0_nevicted++ == 0) __atomic_fetch_or(&g_fnprof, 2, __ATOMIC_SEQ_CST);
        }
        pthread_cond_broadcast(&c0_cv);
        pthread_mutex_unlock(&c0_m);
#endif
    }
    return result;
}

static void thread_start(KThread *t) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256ull << 20);  // guest recursion runs on the host stack
    pthread_mutex_lock(&g_klock);
    if (pthread_create(&t->host, &attr, thread_main, t) == 0) t->started = true;
    pthread_mutex_unlock(&g_klock);
    pthread_attr_destroy(&attr);
}

KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio) {
    uint64_t stack = STACK_BASE + STACK_SIZE - ((stack_size + 0xFFFF) & ~0xFFFFull);
    region_add(stack, stack_size, 0xB, 3);
    KThread *t = thread_new(entry, 0, stack + stack_size, prio, 0);
    t->handle = kernel_new_handle(&t->obj);
    return t;
}

void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    (void)g_main_thread_lock;
    __atomic_store_n(&g_main_thread, t, __ATOMIC_RELEASE);
    t->cpu.x[0] = x0; t->cpu.x[1] = x1; t->cpu.x[2] = x2; t->cpu.x[3] = x3; t->cpu.x[4] = x4;
    thread_start(t);  // the host main thread goes on to run the window event loop
}

uint32_t kernel_current_thread_handle(void) { return t_cur ? t_cur->handle : 0; }
Cpu *kernel_current_cpu(void) { return t_cur ? &t_cur->cpu : NULL; }
KThread *kernel_current_thread(void) { return t_cur; }

// ------------------------------------------------------------------ mutex / condvar (Horizon semantics)
// Mutex word: owner handle | WAITERS_BIT. Waiting threads sleep on the global cond and are handed ownership.

static uint32_t *u32p(uint64_t a) { return (uint32_t *)(uintptr_t)a; }

// Try to take mutex `m` for `tag`, or mark it contended. Returns true if acquired. Uses CAS so a
// concurrent user-space unlock (owner storing 0) is never overwritten.
static bool mutex_acquire_or_mark(uint64_t m, uint32_t tag) {
    for (;;) {
        uint32_t v = __atomic_load_n(u32p(m), __ATOMIC_SEQ_CST);
        if (v == 0) {
            if (__atomic_compare_exchange_n(u32p(m), &v, tag, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return true;
        } else {
            if ((v & WAITERS_BIT) ||
                __atomic_compare_exchange_n(u32p(m), &v, v | WAITERS_BIT, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return false;
        }
    }
}

// Pick a thread waiting on mutex `addr` and give it ownership. Caller holds g_klock.
static void mutex_release(uint64_t addr) {
#ifdef __ANDROID__
    if (t_cur) __atomic_store_n(&t_cur->turn_inh, 0, __ATOMIC_RELAXED);  // (turn_inherit's priority ends here)
#endif
    KThread *next = NULL;
    int count = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr) {
            if (!next || t->prio < next->prio) next = t;
            count++;
        }
    }
    if (!next) {
        __atomic_store_n(u32p(addr), 0, __ATOMIC_SEQ_CST);
        return;
    }
    __atomic_store_n(u32p(addr), next->handle | (count > 1 ? WAITERS_BIT : 0), __ATOMIC_SEQ_CST);
    next->wait_kind = WAIT_NONE;
    next->wait_result = R_OK;
    wake(next);
}

KThread *g_waitlist;

static void waitlist_add(KThread *t) { t->wnext = g_waitlist; g_waitlist = t; }
static void waitlist_remove(KThread *t) {
    for (KThread **p = &g_waitlist; *p; p = &(*p)->wnext)
        if (*p == t) { *p = t->wnext; return; }
}

// Block until wait_kind is cleared by a waker, timeout, or cancel. Caller holds g_klock.
static uint32_t block_current(int64_t timeout_ns) {
    KThread *t = t_cur;
    struct timespec ts;
    if (timeout_ns >= 0) deadline(&ts, timeout_ns);
    waitlist_add(t);
#ifdef __ANDROID__
    int kind0 = t->wait_kind;
    {   // LARECOMP_KWAIT_SPIN_US=<us>: a short wait first without sleeping (the kernel lock let go meanwhile) - the
        // main thread hands work to its job workers and waits for their results many times a frame, each wake-up a
        // futex and maybe a sleeping core brought back. A/B in one run (LARECOMP_AB=<n>:kspin), 1.9.0 with FSR 1 +
        // FXAA (GPU-bound near 20 ms): 50 us +4%, +1.4%, +0.4% in three runs, 150 us nothing. Off by default: with the
        // default settings the frame sits at the 60 fps cap with the GPU as the limit, where a spin is only CPU heat.
        static long spin_ns = -1;
        if (spin_ns < 0) { const char *e = getenv("LARECOMP_KWAIT_SPIN_US"); spin_ns = (e ? atol(e) : 0) * 1000; }
        extern int vk_ab(const char *what);
        if (spin_ns > 0 && (timeout_ns < 0 || timeout_ns > spin_ns) && vk_ab("kspin") != 0) {
            pthread_mutex_unlock(&g_klock);
            for (uint64_t end = plat_now_ns() + (uint64_t)spin_ns; plat_now_ns() < end;) {
                if (__atomic_load_n(&t->wait_kind, __ATOMIC_ACQUIRE) != kind0 || g_rt_unwind) break;
                __asm__ volatile("yield");
            }
            pthread_mutex_lock(&g_klock);
        }
    }
#endif
    while (t->wait_kind != WAIT_NONE) {
        if (g_rt_unwind) {  // reboot: give up the wait (the thread unwinds when its svc returns)
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_CANCELLED;
            break;
        }
        // (no CancelSynchronization here: on Horizon it ends only a WaitSynchronization - svc_wait_synchronization's own
        // loop - and otherwise stays pending for the thread's next one. Taken here it ended mutex, condition-variable
        // and arbiter waits too: ArbitrateLock's caller then went on as if it held the lock (peanuts-native
        // hle_thread.c applies it to WaitSynchronization only, as here now))
        if (!kwait(timeout_ns, &ts)) {
#ifdef __ANDROID__
            // the wait ended while the timeout fired: a waker got there first (woken: wait_kind is NONE and the
            // loop ends with its result - a condition variable's thread may own the mutex by now) or moved it on
            // (a condition variable's thread signalled, now waiting for its mutex: no timeout for that part)
            if (t->wait_kind != kind0) {
                timeout_ns = -1;
                continue;
            }
#endif
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_TIMEOUT;
            break;
        }
    }
    waitlist_remove(t);
    return t->wait_result;
}

static uint32_t svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    pthread_mutex_lock(&g_klock);
    uint32_t v = __atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (v != (owner | WAITERS_BIT)) {
        pthread_mutex_unlock(&g_klock);
        return R_OK;
    }
    KThread *t = t_cur;
#ifdef __ANDROID__
    KObject *o = handle_get(owner);
    if (o && o->type == KOBJ_THREAD && (KThread *)o != t) turn_inherit((KThread *)o, eprio(t));
#endif
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag = tag;
    uint32_t r = block_current(-1);
    pthread_mutex_unlock(&g_klock);
    return r == R_CANCELLED ? R_OK : r;
}

static uint32_t svc_arbitrate_unlock(uint64_t addr) {
    pthread_mutex_lock(&g_klock);
    mutex_release(addr);
    pthread_mutex_unlock(&g_klock);
    return R_OK;
}

static uint32_t svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    pthread_mutex_lock(&g_klock);
    KThread *t = t_cur;
#ifdef __ANDROID__
    // the key says "waiters" before the mutex goes: once it's released, a thread that takes it, changes the state
    // and checks the key must see this waiter (else it skips the signal and the wakeup is lost)
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);
#endif
    mutex_release(mutex);
    t->wait_kind = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = tag;
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);
    uint32_t r = block_current(timeout);
    // A wait that timed out returns without the mutex in BOTW 1.8.2's SDK, as on the console: user mode takes it
    // again (InternalConditionVariableImplByHorizon::TimedWait calls Enter on 0xea01). Taken here too, the thread then
    // waited for the mutex it held, and every thread after it (SavageWindRecomp). The older SDKs run as before.
    if (r != R_OK && !(r == R_TIMEOUT && g_game_version >= 182)) {
        // timed out / cancelled: still must reacquire the mutex
        if (!mutex_acquire_or_mark(mutex, tag)) {
            t->wait_kind = WAIT_MUTEX;
            t->wait_addr = mutex;
            block_current(-1);
        }
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

static void svc_signal_process_wide_key(uint64_t key, int32_t count) {
    pthread_mutex_lock(&g_klock);
    int woken = 0;
    bool any_left = false;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        woken++;
        // the woken thread must reacquire its mutex
        uint64_t m = best->wait_mutex;
        best->wait_result = R_OK;
        if (mutex_acquire_or_mark(m, best->wait_tag)) {
            best->wait_kind = WAIT_NONE;
            wake(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
        }
    }
    for (KThread *t = g_waitlist; t; t = t->wnext)
        if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key) any_left = true;
    if (!any_left) __atomic_store_n(u32p(key), 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_klock);
}

// ------------------------------------------------------------------ address arbiter
enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

static uint32_t svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    pthread_mutex_lock(&g_klock);
    int32_t cur = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    bool wait;
    if (type == ARB_WAIT_LESS) wait = cur < value;
    else if (type == ARB_DEC_WAIT_LESS) {
        wait = cur < value;
#ifdef __ANDROID__
        while (wait && !__atomic_compare_exchange_n(u32p(addr), (uint32_t *)&cur, (uint32_t)(cur - 1), false,
                                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            wait = cur < value;  // (cur reloaded by the failed exchange)
#else
        if (wait) __atomic_store_n(u32p(addr), (uint32_t)(cur - 1), __ATOMIC_SEQ_CST);
#endif
    } else if (type == ARB_WAIT_EQ) wait = cur == value;
    else { pthread_mutex_unlock(&g_klock); return R_INVALID_ENUM; }
    if (!wait) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    if (timeout == 0) { pthread_mutex_unlock(&g_klock); return R_TIMEOUT; }
    t_cur->wait_kind = WAIT_ARBITER;
    t_cur->wait_addr = addr;
    uint32_t r = block_current(timeout);
    pthread_mutex_unlock(&g_klock);
    return r;
}

static int arbiter_wake(uint64_t addr, int32_t count) {
    int woken = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (count > 0 && woken >= count) break;
        if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) {
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_OK;
            wake(t);
            woken++;
        }
    }
    return woken;
}

static uint32_t svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    pthread_mutex_lock(&g_klock);
    uint32_t r = R_OK;
    int32_t cur = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
#ifdef __ANDROID__
        uint32_t expect = (uint32_t)value;
        if (!__atomic_compare_exchange_n(u32p(addr), &expect, (uint32_t)value + 1, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST)) r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
#else
        if (cur != value) r = R_INVALID_STATE;
        else { __atomic_store_n(u32p(addr), (uint32_t)(cur + 1), __ATOMIC_SEQ_CST); arbiter_wake(addr, count); }
#endif
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
#ifdef __ANDROID__
        uint32_t expect = (uint32_t)value;
        if (!__atomic_compare_exchange_n(u32p(addr), &expect, (uint32_t)nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
#else
        if (cur != value) r = R_INVALID_STATE;
        else { __atomic_store_n(u32p(addr), (uint32_t)nv, __ATOMIC_SEQ_CST); arbiter_wake(addr, count); }
#endif
    } else {
        r = R_INVALID_ENUM;
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ wait synchronization

static uint32_t svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *index) {
    pthread_mutex_lock(&g_klock);
    struct timespec ts;
    if (timeout > 0) deadline(&ts, timeout);
    KThread *t = t_cur;
    uint32_t *hs = (uint32_t *)(uintptr_t)handles_ptr;
    uint32_t r;
    if (ENV("LARECOMP_VSYNC_BT")) {  // (debug) who waits for the display's vsync event: the game's frame loop
        extern uint32_t vi_vsync_handle(void);
        static int shown;
        for (int i = 0; i < count && shown < 2; i++)
            if (hs[i] && hs[i] == vi_vsync_handle()) {
                shown++;
                LOG("[vsync-bt] wait on vsync (%d handles, timeout %lld) lr %llx:\n", count, (long long)timeout,
                    (unsigned long long)(t ? t->cpu.x[30] : 0));
                plat_print_backtrace();
            }
    }
    for (;;) {
        for (int i = 0; i < count; i++) {
            KObject *o = handle_get(hs[i]);
            if (!o) { r = R_INVALID_HANDLE; goto out; }
            if (o->signaled) { *index = i; r = R_OK; goto out; }
        }
        if (t->cancel) { t->cancel = false; r = R_CANCELLED; goto out; }
        if (g_rt_unwind) { r = R_CANCELLED; goto out; }
        if (timeout == 0) { r = R_TIMEOUT; goto out; }
        t->sync_nobjs = count < 8 ? count : 8;
        t->sync_overflow = count > 8;
        for (int i = 0; i < t->sync_nobjs; i++) t->sync_objs[i] = handle_get(hs[i]);
        t->in_sync_wait = true;
        t->snext = g_syncwaiters;
        g_syncwaiters = t;
        bool ok = kwait(timeout < 0 ? -1 : timeout, &ts);
        for (KThread **p = &g_syncwaiters; *p; p = &(*p)->snext)
            if (*p == t) { *p = t->snext; break; }
        t->in_sync_wait = false;
        t->sync_nobjs = 0;
        t->sync_overflow = false;
        if (!ok) { r = R_TIMEOUT; goto out; }
    }
out:
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ debug output
static void debug_string(uint64_t p, uint64_t len) {
    fprintf(stderr, "[guest] %.*s", (int)len, (const char *)(uintptr_t)p);
    if (len && ((const char *)(uintptr_t)p)[len - 1] != '\n') fputc('\n', stderr);
}

// ------------------------------------------------------------------ SVC dispatch
static int trace_svc = -1;

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc);

static _Atomic uint64_t svc_wait_ns[32][0x80], svc_calls[32][0x80];
static int prof_svc = -1;

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc);

// The game's threads: those in one svc for longer than svc_ns, with its arguments, caller and what they wait on, and
// where each of the others is (its guest lr; core 0's holder on Android). No lock (a stuck thread may hold g_klock):
// the list only grows during a boot. Also from the freeze watchdog (vulkan/watchdog.c), once no frame finishes.
void kernel_log_threads(uint64_t svc_ns) {
    uint64_t now = plat_now_ns();
    LOG("[watchdog] threads:\n");
    for (KThread *t = g_threads; t; t = t->anext) {
        if (t->finished) continue;
        uint32_t n = t->svc_now;
#ifdef __ANDROID__
        char c0[24] = "";
        if (t->core0_held) snprintf(c0, sizeof c0, ", holds core %d", t->lock_core);
#else
        const char *c0 = "";
#endif
        if (n && t->svc_since && now - t->svc_since > svc_ns)
            LOG("[watchdog]  t%llu prio %d core %d: svc %02x for %.1f s (%llx, %llx, %llx, %llx) from %llx; wait kind %d addr %llx%s\n",
                (unsigned long long)t->id, t->prio, __atomic_load_n(&t->core, __ATOMIC_RELAXED), n - 1,
                (now - t->svc_since) / 1e9, (unsigned long long)t->svc_args[0], (unsigned long long)t->svc_args[1],
                (unsigned long long)t->svc_args[2], (unsigned long long)t->svc_args[3],
                (unsigned long long)t->svc_lr, (int)t->wait_kind, (unsigned long long)t->wait_addr, c0);
        else {
            extern const char *hle_slot_name(uint64_t pc);  // (dispatch.c: a host function's fake address)
            const char *fn = hle_slot_name(t->cpu.pc);
            LOG("[watchdog]  t%llu prio %d core %d: running%s, pc %llx%s%s lr %llx%s\n", (unsigned long long)t->id, t->prio,
                __atomic_load_n(&t->core, __ATOMIC_RELAXED), n ? " (short svc)" : "", (unsigned long long)t->cpu.pc,
                fn ? " in " : "", fn ? fn : "", (unsigned long long)t->cpu.x[30], c0);
        }
    }
}

// LARECOMP_WATCHDOG=<seconds>: every that many seconds, kernel_log_threads - for hangs.
static void *watchdog_main(void *arg) {
    uint64_t every = (uint64_t)(uintptr_t)arg;
    for (;;) {
        sleep((unsigned)every);
        kernel_log_threads(every * 1000000000ull);
    }
    return NULL;
}

static void watchdog_start(void) {
    static int started;
    const char *e = getenv("LARECOMP_WATCHDOG");
    if (started || !e || atoi(e) <= 0) return;
    started = 1;
    pthread_t th;
    pthread_create(&th, NULL, watchdog_main, (void *)(uintptr_t)atoi(e));
    pthread_detach(th);
}

// LARECOMP_TEST_CRASH=<seconds> (a test of the crash report, dispatch.c rt_fatal_trace): that long after start, the
// next two of the game's threads to make an SVC write to address 0 - a fault with a guest context, as a crash in the
// game's code would be, and two at once as in issue #24 (the report gate).
static void test_crash(void) {
    static int64_t at = -1;
    static int n;
    if (at < 0) {
        const char *e = getenv("LARECOMP_TEST_CRASH");
        at = e && atoi(e) > 0 ? (int64_t)(plat_now_ns() + (uint64_t)atoi(e) * 1000000000ull) : 0;
    }
    if (!at || plat_now_ns() < (uint64_t)at || __atomic_fetch_add(&n, 1, __ATOMIC_SEQ_CST) >= 2) return;
    LOG("[kernel] LARECOMP_TEST_CRASH: a write to address 0 on t%llu\n", (unsigned long long)(t_cur ? t_cur->id : 0));
    *(volatile uint32_t *)(uintptr_t)0 = 0;
}

#ifdef __ANDROID__
static int svc_ab_yield(void) {
    extern __attribute__((weak)) int vk_ab(const char *what);
    return vk_ab ? vk_ab("yield") : -1;
}

static bool svc_host_yield_skipped(bool c0) {
    static int host_yield = -1;
    if (host_yield < 0) {
        const char *e = getenv("LARECOMP_HOST_YIELD");
        host_yield = e ? atoi(e) : 0;
    }
    int ab = svc_ab_yield();
    return ab >= 0 ? ab == 1 : host_yield == 0 || (host_yield == 2 && !c0);
}
#endif

void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    rt_unwind_point();
    test_crash();
    KThread *me = (c && c->thread) ? (KThread *)c->thread : t_cur;
#ifdef __ANDROID__
    if (imm == 0x0B && (int64_t)c->x[0] <= 0 && me) {
        if (prof_svc < 0) prof_svc = ENV("LARECOMP_PROF_SVC") != NULL;
        if (trace_svc < 0) trace_svc = getenv("LARECOMP_TRACE_SVC") != NULL;
        static int no_fast_yield = -1;
        if (no_fast_yield < 0) no_fast_yield = ENV("LARECOMP_NO_FAST_YIELD") != NULL;
        if (!prof_svc && !trace_svc && !no_fast_yield &&
            __atomic_load_n(&c0_ready, __ATOMIC_ACQUIRE) && !g_rt_unwind) {
            int k = __atomic_load_n(&me->core, __ATOMIC_ACQUIRE);
            if (!__atomic_load_n(&me->core0_evicted, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&me->turn_yield, __ATOMIC_ACQUIRE) &&
                svc_host_yield_skipped(k == 0)) {
                bool locked = c0_on && k >= 0 && k <= 3 && (core_locks & (1u << k));
                if (locked
                        ? (me->core0_held && me->lock_core == k &&
                           __atomic_load_n(&cq_nwaiters[k], __ATOMIC_ACQUIRE) == 0)
                        : !me->core0_held) {
                    return;
                }
            }
        }
    }
    bool blocks = svc_blocks(imm);
    if (me) {
        me->svc_since = blocks ? plat_now_ns() : 0;
        for (int i = 0; i < 4; i++) me->svc_args[i] = c->x[i];
        me->svc_lr = c->x[30];
        me->svc_now = imm + 1;
    }
    kernel_preempt_point();
    if (blocks) core0_release(me);
    svc_entry(c, imm, pc);
    if (blocks) core0_acquire(me);
    kernel_preempt_point();
#else
    if (me) {
        me->svc_since = plat_now_ns();
        for (int i = 0; i < 4; i++) me->svc_args[i] = c->x[i];
        me->svc_lr = c->x[30];
        me->svc_now = imm + 1;
    }
    svc_entry(c, imm, pc);
#endif
    if (me) me->svc_now = 0;
    rt_unwind_point();
}

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc) {
    if (prof_svc < 0) prof_svc = ENV("LARECOMP_PROF_SVC") != NULL;
    if (prof_svc && imm < 0x80) {
        uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], lr = c->x[30];
        uint32_t h0 = imm == 0x18 && a2 ? *(uint32_t *)(uintptr_t)a1 : 0;
        uint64_t t0 = plat_now_ns();
        svc_impl(c, imm, pc);
        uint64_t dt = plat_now_ns() - t0;
        static _Atomic int nslow;
        static long watch_tid = -2, watch_tid2 = -1;  // LARECOMP_PROF_SVC_TID=<id>[+<id>]: those threads' every SVC
        if (watch_tid == -2) {
            const char *e = ENV("LARECOMP_PROF_SVC_TID");
            watch_tid = e ? strtol(e, (char **)&e, 10) : -1;
            if (e && *e == '+') watch_tid2 = atol(e + 1);
        }
        static uint64_t from = ~0ull;  // LARECOMP_PROF_SVC_FROM=<s>: the watched threads from that many seconds in
        if (from == ~0ull) from = t0 + (ENV("LARECOMP_PROF_SVC_FROM") ? (uint64_t)atol(ENV("LARECOMP_PROF_SVC_FROM")) * 1000000000ull : 0);
        bool watched = t_cur && ((long)t_cur->id == watch_tid || (long)t_cur->id == watch_tid2) && t0 >= from;
        static uint64_t watch_key = ~0ull;  // LARECOMP_PROF_SVC_KEY=<hex>: who signals that condition variable key
        if (watch_key == ~0ull) watch_key = ENV("LARECOMP_PROF_SVC_KEY") ? strtoull(ENV("LARECOMP_PROF_SVC_KEY"), NULL, 16) : 0;
        bool sig = watch_key && imm == 0x1d && a0 == watch_key;
        if ((watched || sig || (watch_tid < 0 && !watch_key && dt > 10000000 && imm != 0x0b && imm != 0x1c)) && nslow < 20000) {
            nslow++;
            uint64_t st[4] = {0}, fp = c->x[29];  // (callers: the frame pointer chain, 4 deep)
            for (int k = 0; k < 4 && fp >= GUEST_LO && fp < GUEST_HI && !(fp & 7); k++) {
                st[k] = *(const uint64_t *)(uintptr_t)(fp + 8);
                fp = *(const uint64_t *)(uintptr_t)fp;
            }
            LOG("[slow] t%llu/%x svc%02x %.3fms at %.3f a=%llx,%llx,%llx,%llx h0=%x lr=%llx up=%llx,%llx,%llx,%llx\n",
                (unsigned long long)(t_cur ? t_cur->id : 0), t_cur ? t_cur->handle : 0, imm, dt / 1e6, t0 / 1e6, (unsigned long long)a0, (unsigned long long)a1,
                (unsigned long long)a2, (unsigned long long)a3, h0, (unsigned long long)lr, (unsigned long long)st[0],
                (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3]);
        }
        unsigned tid = t_cur ? (unsigned)(t_cur->id & 31) : 31;
        svc_wait_ns[tid][imm] += dt;
        svc_calls[tid][imm]++;
        static _Atomic uint64_t last;
        uint64_t now = plat_now_ns();
        if (now - last > 2000000000ull) {
            last = now;
            for (int t = 0; t < 32; t++) {
                int any = 0;
                for (int i = 0; i < 0x80; i++)
                    if (svc_calls[t][i]) {
                        if (!any) { LOG("[svcprof] t%d", t); any = 1; }
                        LOG(" %02x:%llu/%llums", i, (unsigned long long)svc_calls[t][i], (unsigned long long)(svc_wait_ns[t][i] / 1000000));
                        svc_calls[t][i] = 0; svc_wait_ns[t][i] = 0;
                    }
                if (any) LOG("\n");
            }
        }
        return;
    }
    if (trace_svc < 0) trace_svc = getenv("LARECOMP_TRACE_SVC") != NULL;
    if (!trace_svc) return svc_impl(c, imm, pc);
    uint64_t in[4] = {c->x[0], c->x[1], c->x[2], c->x[3]};
    svc_impl(c, imm, pc);
    LOG("[svc] %02x(%llx, %llx, %llx, %llx) -> %llx %llx %llx  @%llx\n", imm, in[0], in[1], in[2], in[3], c->x[0],
        c->x[1], c->x[2], pc);
}

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc) {
    uint64_t *x = c->x;
    switch (imm) {
    case 0x01: {  // SetHeapSize
        uint64_t size = x[1];
        if (size > HEAP_MAX) { x[0] = R_OUT_OF_RESOURCE; break; }
        heap_size = size;
        region_remove(HEAP_BASE);
        if (size) region_add(HEAP_BASE, size, 5, 3);
#ifdef __ANDROID__
        {   // the heap as GPU memory where the driver allows it (nvn/vulkan/exec.c vk_heap_place), before the game writes it
            extern bool vk_heap_place(uint64_t size);
            LOG("[kernel] SetHeapSize %llu MB\n", (unsigned long long)(size >> 20));
            vk_heap_place(size);
        }
#endif
        x[0] = R_OK;
        x[1] = HEAP_BASE;
        break;
    }
    case 0x02: case 0x03: x[0] = R_OK; break;  // SetMemoryPermission / SetMemoryAttribute
    case 0x04:  // MapMemory(dst, src, size): src is inaccessible while mapped, so copying is equivalent
        // (an address outside the guest window, as a null stack from an allocation the game didn't check (issue #31),
        // is the kernel's InvalidAddress, not a copy from it)
        if (!guest_range_ok(x[0], x[2]) || !guest_range_ok(x[1], x[2])) {
            LOG("[kernel] MapMemory dst=%llx src=%llx size=%llx: outside the guest's memory\n",
                (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2]);
            x[0] = R_INVALID_ADDRESS;
            break;
        }
        memcpy((void *)x[0], (void *)x[1], x[2]);
        region_add(x[0], x[2], 0xB, 3);
        x[0] = R_OK;
        break;
    case 0x05:  // UnmapMemory(dst, src, size): copy back
        if (!guest_range_ok(x[0], x[2]) || !guest_range_ok(x[1], x[2])) {
            LOG("[kernel] UnmapMemory dst=%llx src=%llx size=%llx: outside the guest's memory\n",
                (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2]);
            x[0] = R_INVALID_ADDRESS;
            break;
        }
        memcpy((void *)x[1], (void *)x[0], x[2]);
        region_remove(x[0]);
        x[0] = R_OK;
        break;
    case 0x06:  // QueryMemory(out_info, _, addr)
        query_memory(x[2], x[0]);
        x[0] = R_OK;
        x[1] = 0;
        break;
    case 0x07: LOG("ExitProcess\n"); exit(0);
    case 0x08: {  // CreateThread(_, entry, arg, stack_top, prio, core)
        int core = (int32_t)x[5];
        if (core != -2 && (core < 0 || core > 3)) { x[0] = R_INVALID_CORE; break; }
        KThread *t = thread_new(x[1], x[2], x[3], (int)x[4], (int)(int32_t)x[5]);
        t->handle = kernel_new_handle(&t->obj);
#ifdef __ANDROID__
        LOG("[kernel] CreateThread entry=%llx arg=%llx stack=%llx prio=%d core=%d -> %x (by %x)\n", x[1], x[2], x[3],
            (int)x[4], (int)(int32_t)x[5], t->handle, t_cur ? t_cur->handle : 0);
#else
        LOG("[kernel] CreateThread entry=%llx stack=%llx prio=%d -> %x\n", x[1], x[3], (int)x[4], t->handle);
#endif
        x[0] = R_OK;
        x[1] = t->handle;
        break;
    }
    case 0x09: {  // StartThread
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) { x[0] = R_INVALID_HANDLE; break; }
        thread_start((KThread *)o);
        x[0] = R_OK;
        break;
    }
    case 0x0A: longjmp(t_cur->unwind, 1);  // ExitThread: back to thread_main, which signals the thread object
    case 0x0B: {  // SleepThread (in slices of at most 50 ms: a reboot doesn't wait out a long sleep)
        int64_t ns = (int64_t)x[0];
        if (ns <= 0) {
            // A yield returns at once, without the host's: the game's job workers spin on yields, and a host sched_yield
            // took ~30 us - each look at the job queue came that much later (TOTKRecompAndroid, 2026-10-31: +6% fps,
            // +14% with core 0's too, whose yield still hands the core on: its queue, svc_blocks).
            // LARECOMP_HOST_YIELD=1: the host's yield as before; =2: skipped off core 0 only. LARECOMP_AB=<n>:yield.
#ifdef __ANDROID__
            bool c0 = t_cur && __atomic_load_n(&t_cur->core, __ATOMIC_ACQUIRE) == 0;
            if (svc_host_yield_skipped(c0)) break;
#endif
            sched_yield();
            break;
        }
        for (uint64_t end = plat_now_ns() + (uint64_t)ns, now; !g_rt_unwind && (now = plat_now_ns()) < end;) {
            uint64_t d = end - now < 50000000 ? end - now : 50000000;
            struct timespec ts = {(time_t)(d / 1000000000), (long)(d % 1000000000)};
            nanosleep(&ts, NULL);
            add_blocked_ns(t_cur, plat_now_ns() - now);
        }
        break;
    }
    case 0x0C: {  // GetThreadPriority(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? (uint64_t)((KThread *)o)->prio : 0;
        break;
    }
    case 0x0D: {  // SetThreadPriority
        KObject *o = handle_get((uint32_t)x[0]);
        if (o) ((KThread *)o)->prio = (int)x[1];
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(_, _, handle)
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[2]);
        bool valid = o && o->type == KOBJ_THREAD;
        x[0] = valid ? R_OK : R_INVALID_HANDLE;
        x[1] = valid ? (uint64_t)(int64_t)((KThread *)o)->ideal_core : 0;
        x[2] = valid ? ((KThread *)o)->core_mask : 0;
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x0F: {  // SetThreadCoreMask(handle, ideal_core, affinity_mask)
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) {
            pthread_mutex_unlock(&g_klock);
            x[0] = R_INVALID_HANDLE;
            break;
        }
        KThread *t = (KThread *)o;
        int old_core = __atomic_load_n(&t->core, __ATOMIC_ACQUIRE);
        uint32_t result = thread_set_core_mask(t, (int32_t)x[1], x[2]);
        if (ENV("LARECOMP_LOG_AFFINITY"))
            LOG("[kernel] SetThreadCoreMask handle=%x core=%d mask=%llx by t%llu lr=%llx -> t%llu core %d->%d result=%x\n",
                (unsigned)x[0], (int)(int32_t)x[1], (unsigned long long)x[2],
                (unsigned long long)t_cur->id, (unsigned long long)c->x[30], (unsigned long long)t->id,
                old_core, __atomic_load_n(&t->core, __ATOMIC_ACQUIRE), result);
        pthread_mutex_unlock(&g_klock);
        x[0] = result;
        break;
    }
    case 0x10: x[0] = __atomic_load_n(&t_cur->core, __ATOMIC_ACQUIRE); break;  // GetCurrentProcessorNumber
    case 0x11: case 0x12: case 0x17: {  // SignalEvent / ClearEvent / ResetSignal
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o) x[0] = R_INVALID_HANDLE;
        else {
            KObject *ev = o->type == KOBJ_EVENT ? o : NULL;
            if (!ev) x[0] = R_INVALID_HANDLE;
            else {
                if (imm == 0x11) kernel_signal(ev);
                else if (imm == 0x17 && !ev->signaled) { x[0] = R_INVALID_STATE; pthread_mutex_unlock(&g_klock); break; }
                else ev->signaled = false;
                x[0] = R_OK;
            }
        }
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_SHMEM) { x[0] = R_INVALID_HANDLE; break; }
        KSharedMem *s = (KSharedMem *)o;
        memset((void *)x[1], 0, x[2]);
        s->guest_addr = x[1];  // HLE services write straight into the guest's mapping
        region_add(x[1], x[2], 6, 3);
        if (s->on_map) s->on_map(s);
        x[0] = R_OK;
        break;
    }
    case 0x14: region_remove(x[1]); x[0] = R_OK; break;  // UnmapSharedMemory
    case 0x15: {  // CreateTransferMemory(_, addr, size, perm)
        KTransferMem *t = calloc(1, sizeof *t);
        t->obj.type = KOBJ_TMEM;
        t->addr = x[1];
        t->size = x[2];
        x[0] = R_OK;
        x[1] = kernel_new_handle(&t->obj);
        break;
    }
    case 0x16:  // CloseHandle
        pthread_mutex_lock(&g_klock);
        handle_close((uint32_t)x[0]);
        pthread_mutex_unlock(&g_klock);
        x[0] = R_OK;
        break;
    case 0x18: {  // WaitSynchronization(_, handles, count, timeout)
        int32_t idx = -1;
        x[0] = svc_wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &idx);
        x[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (o && o->type == KOBJ_THREAD) {
            ((KThread *)o)->cancel = true;
            wake((KThread *)o);
            x[0] = R_OK;
        } else x[0] = R_INVALID_HANDLE;
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x1A: x[0] = svc_arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]); break;
    case 0x1B: x[0] = svc_arbitrate_unlock(x[0]); break;
    case 0x1C: x[0] = svc_wait_process_wide_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: svc_signal_process_wide_key(x[0], (int32_t)x[1]); x[0] = R_OK; break;
    case 0x1E: x[0] = rt_ticks(); break;
    case 0x1F: {  // ConnectToNamedPort(_, name)
        uint32_t h = ipc_connect_named_port((const char *)(uintptr_t)x[1]);
        x[0] = h ? R_OK : R_NOT_FOUND;
        x[1] = h;
        break;
    }
    case 0x21: x[0] = ipc_handle_request(c, (uint32_t)x[0]); break;  // SendSyncRequest
    case 0x22: {  // SendSyncRequestWithUserBuffer(buf, size, handle)
        uint64_t saved = c->tpidrro;
        c->tpidrro = x[0];
        x[0] = ipc_handle_request(c, (uint32_t)x[2]);
        c->tpidrro = saved;
        break;
    }
    case 0x24: x[0] = R_OK; x[1] = 0x81; break;  // GetProcessId
    case 0x25: {  // GetThreadId(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? ((KThread *)o)->id : 0;
        break;
    }
    case 0x26:  // Break
        if (x[0] & 0x80000000u) { LOG("[kernel] Break notification %llx\n", x[0]); x[0] = R_OK; break; }
        {   // what failed: the 4-byte info is the Result an abort carries; the callers by the frame pointers
            if (x[2] == 4 && x[1] >= GUEST_LO && x[1] + 4 <= GUEST_HI)
                LOG("[kernel] svcBreak: result %#x (module %u, description %u)\n", *u32p(x[1]), *u32p(x[1]) & 0x1FF,
                    (*u32p(x[1]) >> 9) & 0x1FFF);
            LOG("[kernel] svcBreak: lr %llx, callers", (unsigned long long)x[30]);
            uint64_t fp = x[29];
            for (int i = 0; i < 12 && fp >= GUEST_LO && fp + 16 <= GUEST_HI; i++, fp = *(uint64_t *)(uintptr_t)fp)
                LOG(" %llx", (unsigned long long)*(uint64_t *)(uintptr_t)(fp + 8));
            LOG("\n");
        }
        FATAL("svcBreak(reason=%llx, info=%llx, size=%llx) at %llx\n", x[0], x[1], x[2], pc);
    case 0x27: debug_string(x[0], x[1]); x[0] = R_OK; break;
    case 0x29: {  // GetInfo(_, id0, handle, id1)
        uint32_t id0 = (uint32_t)x[1];
        uint64_t v = 0;
        uint32_t r = R_OK;
        switch (id0) {
        case 0: {  // core mask (the NPDM says cores 0-2, 0x7; 0x7 changed none of BOTW's heap budgets).
                   // LARECOMP_CORE_MASK=<hex> (test)
            static uint64_t m;
            if (!m) m = getenv("LARECOMP_CORE_MASK") ? strtoull(getenv("LARECOMP_CORE_MASK"), NULL, 16) : 0xF;
            v = m;
            break;
        }
        case 1: v = 0xFFFFFFFFFFFFFFFFull; break;
        case 2: v = ALIAS_BASE; break;
        case 3: v = ALIAS_SIZE; break;
        case 4: v = HEAP_BASE; break;
        case 5: v = HEAP_MAX; break;
        case 6: case 21: {  // application memory (3.2 GB, as on hardware); LARECOMP_TOTAL_MEM=<hex bytes> (test)
            static uint64_t tot = 0;
            if (!tot) tot = getenv("LARECOMP_TOTAL_MEM") ? strtoull(getenv("LARECOMP_TOTAL_MEM"), NULL, 16) : 0xCD500000ull;
            v = tot;
            static int nlog;
            if (nlog++ < 8) LOG("[kernel] GetInfo total memory -> %#llx\n", (unsigned long long)v);
            break;
        }
        case 7: case 22: {  // used: the heap + the rest (code, data, stacks); LARECOMP_USED_EXTRA=<hex bytes> (test)
            static uint64_t extra = ~0ull;
            if (extra == ~0ull) extra = getenv("LARECOMP_USED_EXTRA") ? strtoull(getenv("LARECOMP_USED_EXTRA"), NULL, 16) : 0x4000000;
            v = heap_size + extra;
            static int nlog;
            if (nlog++ < 8) LOG("[kernel] GetInfo used memory -> %#llx (heap %#llx)\n", (unsigned long long)v, (unsigned long long)heap_size);
            break;
        }
        case 8: v = 0; break;
        case 9: v = 0; break;
        case 11: v = ((uint64_t)arc4random() << 32) | arc4random(); break;
        case 12: v = GUEST_LO; break;
        case 13: v = GUEST_HI - GUEST_LO; break;
        case 14: v = STACK_BASE; break;
        case 15: v = STACK_SIZE; break;
        case 16: case 17: v = 0; break;
        case 18: v = 0x01007EF00011E000ull; break;  // program id (BOTW)
        // UserExceptionContextAddress: a zeroed page at the top of the TLS region (BOTW 1.8.2's SDK passes it to
        // SetDyingMessageRegion, which needs it non-null - SavageWindRecomp); AliasRegionExtraSize (HOS 18+): none
        case 20: v = TLS_BASE + TLS_SIZE - 0x1000; break;
        case 28: v = 0; break;
        default: r = R_INVALID_ENUM; LOG("[kernel] GetInfo unknown id %u/%llu\n", id0, x[3]);
        }
        x[0] = r;
        x[1] = v;
        break;
    }
    case 0x2C:  // MapPhysicalMemory(addr, size)
        memset((void *)x[0], 0, x[1]);
        region_add(x[0], x[1], 0x7, 3);
        x[0] = R_OK;
        break;
    case 0x2D:  // UnmapPhysicalMemory
        region_remove(x[0]);
        x[0] = R_OK;
        break;
    case 0x34: x[0] = svc_wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: x[0] = svc_signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    case 0x45: {  // CreateEvent -> w1 writable, w2 readable
        KObject *ev = calloc(1, sizeof *ev);
        ev->type = KOBJ_EVENT;
        x[0] = R_OK;
        x[1] = kernel_new_handle(ev);
        x[2] = kernel_new_handle(ev);
        if (ENV("LARECOMP_PROF_SVC")) LOG("[evt] guest w=%llx r=%llx lr=%llx\n", (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[30]);
        break;
    }
    default:
        FATAL("unimplemented svc 0x%x at %llx (x0=%llx x1=%llx x2=%llx)\n", imm, pc, x[0], x[1], x[2]);
    }
}

// Reboot, step 1: stop every guest thread (see rt_unwind_point) and join it. `idle` keeps the window responsive.
void kernel_stop_threads(void (*idle)(void)) {
    g_rt_unwind = 1;
    uint64_t t0 = plat_now_ns(), logged = t0;
    for (;;) {
        int live = 0;
        pthread_mutex_lock(&g_klock);
        for (KThread *t = g_threads; t; t = t->anext)
            if (t->started && !t->finished) { live++; wake(t); }
        pthread_once(&g_nothread_once, nothread_cond_init);
        pthread_cond_broadcast(&g_nothread_cond);
        pthread_mutex_unlock(&g_klock);
#ifdef __ANDROID__
        pthread_mutex_lock(&c0_m);
        pthread_cond_broadcast(&c0_cv);
        pthread_mutex_unlock(&c0_m);
#endif
        if (!live) break;
        uint64_t now = plat_now_ns();
        if (now - logged > 3000000000ull) {  // (a thread that never reaches a safe point: who and where)
            logged = now;
            LOG("[reboot] still waiting for %d guest threads after %llums:\n", live, (unsigned long long)((now - t0) / 1000000));
            for (KThread *t = g_threads; t; t = t->anext)
                if (t->started && !t->finished)
                    LOG("[reboot]   thread %llu (entry %llx) pc %llx lr %llx wait %d sync %d\n", (unsigned long long)t->id,
                        (unsigned long long)t->entry, (unsigned long long)t->cpu.pc, (unsigned long long)t->cpu.x[30],
                        t->wait_kind, t->in_sync_wait);
        }
        if (idle) idle();
        usleep(2000);
    }
    int n = 0;
    for (KThread *t = g_threads; t; t = t->anext)
        if (t->started) { pthread_join(t->host, NULL); n++; }
    LOG("[reboot] %d guest threads stopped in %llums\n", n, (unsigned long long)((plat_now_ns() - t0) / 1000000));
}

// Reboot, step 2 (threads stopped): a fresh kernel. Kernel objects are leaked rather than freed: host statics
// can still point at some (vi.c's vsync event, signalled by its host timer thread).
#ifdef __ANDROID__
static uint64_t g_aff_last_ns;
static uint32_t g_aff_last_hash;
static int32_t g_aff_self_pinned_tid;
static int g_aff_self_pinned_mode;
static int g_aff_last_mode;

static void kernel_aff_demote_guests_locked(void) {
    for (KThread *t = g_threads; t; t = t->anext) {
        if (!t->aff_promoted) continue;
        int32_t tid = __atomic_load_n(&t->host_tid, __ATOMIC_ACQUIRE);
        if (tid > 0 && !t->finished) plat_thread_pin_role(tid, PLAT_CPU_ROLE_ALL);
        t->aff_promoted = false;
    }
}

static uint32_t g_aff_last_epoch;

void kernel_affinity_tick(void) {
    int mode = plat_cpu_affinity_mode();
    if (mode == 0 && g_aff_last_mode == 0) return;
    if (mode == 0 || (mode == 3 && g_aff_last_mode != 0 && g_aff_last_mode != 3)) {
        pthread_mutex_lock(&g_klock);
        kernel_aff_demote_guests_locked();
        pthread_mutex_unlock(&g_klock);
        if (mode == 0 && g_aff_self_pinned_tid > 0 && g_aff_self_pinned_mode != 0)
            plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
        if (mode == 0) {
            g_aff_self_pinned_tid = 0;
            g_aff_self_pinned_mode = 0;
        }
        plat_adpf_set_guest_tids(NULL, 0);
        g_aff_last_hash = 0;
        g_aff_last_ns = 0;
        g_aff_last_mode = mode;
        if (mode == 0) return;
    }
    g_aff_last_mode = mode;
    uint32_t epoch = plat_cpu_affinity_epoch();
    if (epoch != g_aff_last_epoch) {
        g_aff_last_epoch = epoch;
        g_aff_self_pinned_tid = 0;
        g_aff_self_pinned_mode = 0;
        g_aff_last_ns = 0;
        g_aff_last_hash = 0;
        pthread_mutex_lock(&g_klock);
        for (KThread *t = g_threads; t; t = t->anext) t->aff_promoted = false;
        pthread_mutex_unlock(&g_klock);
    }

    uint64_t now = plat_now_ns();
    if (g_aff_last_ns && now - g_aff_last_ns < 1000000000ull) return;
    uint64_t dt_ns = g_aff_last_ns ? (now - g_aff_last_ns) : 0;
    g_aff_last_ns = now;

    int32_t self_tid = (int32_t)syscall(__NR_gettid);
    if (self_tid > 0 && (self_tid != g_aff_self_pinned_tid || mode != g_aff_self_pinned_mode)) {
        if (plat_thread_pin_role(0, PLAT_CPU_ROLE_PRESENT)) {
            g_aff_self_pinned_tid = self_tid;
            g_aff_self_pinned_mode = mode;
        } else if (mode == 3) {
            if (g_aff_self_pinned_mode != 0)
                plat_thread_pin_role(0, PLAT_CPU_ROLE_ALL);
            g_aff_self_pinned_tid = self_tid;
            g_aff_self_pinned_mode = mode;
        }
    }
    if (mode == 3) return;  // render+present & workers only: keep guest threads unpinned on 0-7

    int32_t hot_tids[3] = {0};
    double hot_pct[3] = {0};
    int nhot = 0;

    pthread_mutex_lock(&g_klock);
    if (dt_ns == 0) {
        for (KThread *t = g_threads; t; t = t->anext) {
            int32_t tid = __atomic_load_n(&t->host_tid, __ATOMIC_ACQUIRE);
            if (!t->started || t->finished || tid <= 0) continue;
            clockid_t cid;
            struct timespec ts;
            if (pthread_getcpuclockid(t->host, &cid) == 0 && clock_gettime(cid, &ts) == 0)
                t->aff_cpu_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        }
        pthread_mutex_unlock(&g_klock);
        return;
    }

    KThread *top[3] = {NULL, NULL, NULL};
    int32_t top_tid[3] = {0, 0, 0};
    uint64_t top_score[3] = {0, 0, 0};
    double top_pct[3] = {0, 0, 0};
    uint64_t min_delta = dt_ns / 20;  // >= 5% of 1 core
    for (KThread *t = g_threads; t; t = t->anext) {
        int32_t tid = __atomic_load_n(&t->host_tid, __ATOMIC_ACQUIRE);
        if (!t->started || t->finished || tid <= 0 || tid == self_tid) continue;
        clockid_t cid;
        struct timespec ts;
        if (pthread_getcpuclockid(t->host, &cid) != 0 || clock_gettime(cid, &ts) != 0) continue;
        uint64_t cur_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        uint64_t delta = cur_ns >= t->aff_cpu_ns ? cur_ns - t->aff_cpu_ns : 0;
        t->aff_cpu_ns = cur_ns;
        if (delta < min_delta) continue;
        // 15% hysteresis bonus for already-promoted threads to prevent churn between close contenders
        uint64_t score = t->aff_promoted ? (delta + delta * 15 / 100) : delta;
        double pct = 100.0 * (double)delta / (double)dt_ns;
        for (int i = 0; i < 3; i++) {
            if (score > top_score[i]) {
                for (int j = 2; j > i; j--) {
                    top[j] = top[j - 1];
                    top_tid[j] = top_tid[j - 1];
                    top_score[j] = top_score[j - 1];
                    top_pct[j] = top_pct[j - 1];
                }
                top[i] = t;
                top_tid[i] = tid;
                top_score[i] = score;
                top_pct[i] = pct;
                break;
            }
        }
    }

    KThread *main_t = __atomic_load_n(&g_main_thread, __ATOMIC_ACQUIRE);
    bool isolate_render = (mode == PLAT_CPU_AFFINITY_X925_SOLO);
    for (KThread *t = g_threads; t; t = t->anext) {
        int32_t tid = __atomic_load_n(&t->host_tid, __ATOMIC_ACQUIRE);
        if (!t->started || t->finished || tid <= 0 || tid == self_tid) continue;
        bool want = (t == top[0] || t == top[1] || t == top[2] ||
                     (isolate_render && t == main_t));
        if (want && !t->aff_promoted) {
            if (plat_thread_pin_role(tid, PLAT_CPU_ROLE_GUEST_HOT)) t->aff_promoted = true;
        } else if (!want && t->aff_promoted) {
            int demote_role = isolate_render ? PLAT_CPU_ROLE_AUX : PLAT_CPU_ROLE_ALL;
            if (plat_thread_pin_role(tid, demote_role)) t->aff_promoted = false;
        }
    }
    for (int i = 0; i < 3; i++) {
        if (top[i] && top[i]->aff_promoted && top_tid[i] > 0) {
            hot_tids[nhot] = top_tid[i];
            hot_pct[nhot] = top_pct[i];
            nhot++;
        }
    }
    pthread_mutex_unlock(&g_klock);

    // Canonical ascending sort by TID for clean logging & change tracking
    for (int i = 1; i < nhot; i++) {
        int32_t kt = hot_tids[i];
        double kp = hot_pct[i];
        int j = i - 1;
        while (j >= 0 && hot_tids[j] > kt) {
            hot_tids[j + 1] = hot_tids[j];
            hot_pct[j + 1] = hot_pct[j];
            j--;
        }
        hot_tids[j + 1] = kt;
        hot_pct[j + 1] = kp;
    }

    if (plat_adpf_guests_enabled()) plat_adpf_set_guest_tids(hot_tids, nhot);
    uint32_t h = (uint32_t)nhot;
    for (int i = 0; i < nhot; i++) h = h * 1315423911u ^ (uint32_t)hot_tids[i];
    if (h != g_aff_last_hash) {
        g_aff_last_hash = h;
        LOG("[affinity] hot guest tids=%d [%d,%d,%d] (top cpu%%: %.1f, %.1f, %.1f)\n",
            nhot, hot_tids[0], hot_tids[1], hot_tids[2], hot_pct[0], hot_pct[1], hot_pct[2]);
    }
}
#endif

void kernel_reset(void) {
    pthread_mutex_lock(&g_klock);
#ifdef __ANDROID__
    g_aff_last_ns = 0;
    g_aff_last_hash = 0;
    g_aff_self_pinned_tid = 0;
    g_aff_self_pinned_mode = 0;
    g_aff_last_mode = 0;
    plat_adpf_set_guest_tids(NULL, 0);
    pthread_mutex_lock(&c0_m);
    memset(cq, 0, sizeof cq);
    for (int i = 0; i < 4; i++) __atomic_store_n(&cq_nwaiters[i], 0, __ATOMIC_RELAXED);
    c0_nevicted = 0, c0_nyield = 0;
    __atomic_fetch_and(&g_fnprof, ~6, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&c0_m);
#endif
    for (KThread *t = g_threads, *next; t; t = next) {
        next = t->anext;
        pthread_cond_destroy(&t->cond);
#ifdef __ANDROID__
        free(t->dcache);
#endif
        free(t);
    }
    g_threads = NULL;
    g_waitlist = NULL;
    g_syncwaiters = NULL;
    memset(handles, 0, sizeof handles);
    nregions = 0;
    heap_size = 0;
    tls_next = TLS_BASE;
    next_thread_id = 0x50;
    g_rt_unwind = 0;
    pthread_mutex_unlock(&g_klock);
}

void kernel_init(void) {
    watchdog_start();
#ifdef __ANDROID__
    pthread_once(&c0_once, core0_init);
    tls_next = TLS_BASE;
#endif
    // Reserve the heap, alias, stack, and TLS regions.
    region_add(TLS_BASE, TLS_SIZE, 0xC, 3);
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        region_add(m->base + m->text_off, m->ro_off - m->text_off, 3, 5);
        region_add(m->base + m->ro_off, m->data_off - m->ro_off, 3, 1);
        region_add(m->base + m->data_off, m->size - m->data_off, 4, 3);
    }
}

KEvent *kernel_create_event_pair(uint32_t *w, uint32_t *r) {
    KObject *ev = calloc(1, sizeof *ev);
    ev->type = KOBJ_EVENT;
    *w = kernel_new_handle(ev);
    *r = kernel_new_handle(ev);
    if (ENV("LARECOMP_PROF_SVC")) { const char *s = plat_symbol((uint64_t)(uintptr_t)__builtin_return_address(0), NULL); LOG("[evt] hle w=%x r=%x from %s\n", *w, *r, s ? s : "?"); }
    return ev;
}

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    KSharedMem *s = calloc(1, sizeof *s);
    s->obj.type = KOBJ_SHMEM;
    s->size = size;
    s->on_map = on_map;
    *handle = kernel_new_handle(&s->obj);
    return s;
}
