// Kernel object types shared by kernel.c and the IPC/service layer.
#pragma once
#include <setjmp.h>

#include "rt.h"

#ifdef __ANDROID__
#define STACK_BASE (GUEST_LO + 0x0200000000ull)  // (rt.h: the window moves on Android)
#else
#define STACK_BASE 0x7200000000ull
#endif
#define STACK_SIZE 0x0040000000ull

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
    bool signaled;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
    pthread_t host;
    uint64_t entry, tlr, id;
    uint32_t handle;
    int prio, core;        // core: current virtual core, accessed atomically
    int ideal_core;        // may be -1 (no preference); g_klock
    uint64_t core_mask;    // allowed virtual cores; g_klock
    bool cancel, in_sync_wait;
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint64_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    KObject *sync_objs[8]; // handles this thread waits on (g_klock; avoids wake-all thundering herd)
    int sync_nobjs;
    bool sync_overflow;
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    // in-place reboot (kernel_stop_threads): thread_main's setjmp point, where the thread unwinds to and ends
    jmp_buf unwind;
    bool started, finished;
    KThread *anext;        // every thread of this boot (g_klock)
    // the svc in progress (LARECOMP_WATCHDOG, kernel.c): number + 1 (0: none), since when, its arguments and caller
    volatile uint32_t svc_now;
    volatile uint64_t svc_since, svc_args[4], svc_lr;
    uint64_t blocked_ns;   // accumulated blocked time on this thread (avoids TLS lookup on hot path)
#ifdef __ANDROID__
    void *dcache;          // dispatch.c: this thread's guest -> host function cache (TLS is slow in a dlopened library)
    bool core0_held;       // kernel.c: this thread has its core's turn (core lock_core: the others of that core wait)
    bool core0_evicted;    // atomic request to reconcile core ownership at the next guest safe point
    int lock_core;         // (core0_held) whose turn it holds: 0, or 1-3 with LARECOMP_CORE_LOCKS
    KThread *core0_next;   // a core's runnable queue (c0_m)
    int hle_depth;         // kernel.c kernel_hle_enter: host functions the game has called and not returned from
    bool turn_owed;        // ... and a wait ended inside one: its core's turn is taken back on the way out
    int turn_inh;           // kernel.c turn_inherit: a priority taken from a thread waiting for this one's mutex (0: none)
    bool turn_yield;       // kernel.c: a thread of higher priority waits for this one's core (c0_m; read atomically)
    int blocking_depth;
    uint64_t blocking_t0;
    int32_t host_tid;      // Linux host tid for dynamic hot-thread affinity
    uint64_t aff_cpu_ns;   // previous thread CPU-clock sample for hot-thread ranking
    bool aff_promoted;     // currently pinned to PLAT_CPU_ROLE_GUEST_HOT
#endif
};

typedef struct KSharedMem {
    KObject obj;
    uint64_t size, guest_addr;  // guest_addr: where the guest mapped it (0 if not mapped)
    void (*on_map)(struct KSharedMem *s);  // HLE owner fills initial contents
    void *owner;
} KSharedMem;

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle);

typedef struct {
    KObject obj;
    uint64_t addr, size;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
KThread *kernel_current_thread(void);
uint64_t kernel_heap_size(void);  // bytes from HEAP_BASE set by SetHeapSize
uint64_t kernel_blocked_ns(void);
#ifdef __ANDROID__
extern bool g_core_turns_past0;
void kernel_affinity_tick(void);
#endif
