// The game's job queue (1.9.0 main+0xef62dc, 1.8.2 +0xde2c8c; x21 the queue): a thread takes a batch of items under the
// queue's spin lock (+0x1c). While the queue's flag (+0x98) is set and its cursor (+0x94) is at 0 or below, the first
// item is for the thread of core 0: the others (cores 1 and 2, the game's two workers) release the lock and take it
// again, at full speed, until that thread has taken it. On the Switch that poll costs nothing. Here the two workers'
// lock passes take the lock's cache line from the main thread, whose item it is (cherry-native measured 30-210 ms CPU
// frames every 1-10 s in Zora's Domain on a Mac, with the three threads in this loop: README.md of
// dm/games/01007EF00011E000, dm/tools/patch_nso.py "Spin waits"; GPL-3, the finding only).
//
// rt_jobq_pass runs at the loop's back-edge (`cbz w14, <the lock pass>`, w14 = 0: the pass took nothing): Native mode
// through a fix (native.c), Recompiled mode through a patch (tools/patches.py). After an empty pass the worker waits for
// the loop's own exit condition (the flag clear or the cursor past 0) with plain loads, the lock left alone, then makes
// its pass under the lock as before: only timing changes. The first 2 ms it polls (the yield hint), then sched_yield,
// past 8 ms short sleeps; past the poll its core goes to its other threads meanwhile (Switch-style core turns), as the
// Switch's scheduler would give it to a thread of higher priority, and its turn comes back before the lock pass.
//
// LARECOMP_JOBQ_WAIT=0: not installed (Native) / the game's loop as it is (Recompiled); 2: only counting the empty
// passes and how long the workers sat in the loop (the "[jobq]" log line, every 10 s, also in mode 1); 3: as 1, the
// core's turn kept.
//
// POCO F7 Ultra, Native, built-in benchmark in Zora's Domain at 30 fps, 2 x 45 s, 2 launches each (13/12): without it
// 1% low 18.0-21.8 fps, 13-26 frames over 40 ms and 2-9 over 50 ms a window, longest 62-70 ms; with it 1% low 29.0-29.2,
// 0-1 over 40 ms, none over 50, longest 41 ms. The waits are short (50-165 a 10 s, longest 0.2-4 ms, none over 8 ms):
// what cost the frames was the workers' lock traffic, and mode 2 (no wait, only the trip through the gate between the
// passes) already removes most of it (1% low 29.4-29.7). The overlay's 1% Low, free run with the camera turning: median
// 16.8 -> 20.1 fps. 1.8.2: the same function (same words around the site), not measured.
#include <errno.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../cpu.h"
#include "../rt.h"

void kernel_blocking_begin(void), kernel_blocking_end(void);  // kernel.c
bool kernel_turns_past_core0(void);
uint64_t plat_now_ns(void);

int rt_jobq_mode(void) {
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("LARECOMP_JOBQ_WAIT");
        m = 1;
        if (e && *e) {
            errno = 0;
            char *end = NULL;
            long value = strtol(e, &end, 10);
            if (errno == ERANGE || end == e || *end || value < 0 || value > 3) {
                LOG("[jobq] invalid LARECOMP_JOBQ_WAIT (expected 0..3); using 1\n");
            } else m = (int)value;
        }
    }
    return m;
}

static inline void spin_hint(void) {
#if defined(__aarch64__)
    __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

static struct { uint64_t start, passes, waits, total_ns, longest_ns, over8, over30; } stat;  // (relaxed atomics)
static __thread uint64_t since;  // (this thread's first empty pass of the loop it is in; 0: none)

// The pass took its items (w14 != 0): out of the loop. Counts the wait it ended; every 10 s, the "[jobq]" line.
static void took(uint64_t now) {
    if (since) {
        uint64_t d = now - since, l = __atomic_load_n(&stat.longest_ns, __ATOMIC_RELAXED);
        since = 0;
        __atomic_add_fetch(&stat.waits, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stat.total_ns, d, __ATOMIC_RELAXED);
        if (d > 8000000) __atomic_add_fetch(&stat.over8, 1, __ATOMIC_RELAXED);
        if (d > 30000000) __atomic_add_fetch(&stat.over30, 1, __ATOMIC_RELAXED);
        while (d > l && !__atomic_compare_exchange_n(&stat.longest_ns, &l, d, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }
    uint64_t s = __atomic_load_n(&stat.start, __ATOMIC_RELAXED);
    if (!s) __atomic_compare_exchange_n(&stat.start, &s, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    else if (now - s >= 10000000000ull && __atomic_compare_exchange_n(&stat.start, &s, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        uint64_t w = __atomic_exchange_n(&stat.waits, 0, __ATOMIC_RELAXED), p = __atomic_exchange_n(&stat.passes, 0, __ATOMIC_RELAXED);
        uint64_t t = __atomic_exchange_n(&stat.total_ns, 0, __ATOMIC_RELAXED), lo = __atomic_exchange_n(&stat.longest_ns, 0, __ATOMIC_RELAXED);
        uint64_t o8 = __atomic_exchange_n(&stat.over8, 0, __ATOMIC_RELAXED), o30 = __atomic_exchange_n(&stat.over30, 0, __ATOMIC_RELAXED);
        LOG("[jobq] last %.0f s (%s): %llu waits for core 0's item, %llu empty passes, %.1f ms in all, longest %.2f ms, "
            "%llu over 8 ms, %llu over 30 ms\n", (now - s) / 1e9, rt_jobq_mode() == 2 ? "the game's loop, counted" : "waiting without the lock",
            (unsigned long long)w, (unsigned long long)p, t / 1e6, lo / 1e6, (unsigned long long)o8, (unsigned long long)o30);
    }
}

// At the back-edge, w14 as the pass left it. Returns with the loop's exit condition met (or at once in mode 2).
void rt_jobq_pass(Cpu *c) {
    int mode = rt_jobq_mode();
    if (!mode) return;
    if ((uint32_t)c->x[14]) { took(plat_now_ns()); return; }
    // Empty passes can be extremely frequent. Keep the first timestamp for this wait and
    // avoid a clock syscall on every subsequent pass; the timed backoff below samples it
    // only when deciding whether to yield or sleep.
    if (!since) since = plat_now_ns();
    __atomic_add_fetch(&stat.passes, 1, __ATOMIC_RELAXED);
    if (mode == 2) return;
    // The queue is a guest pointer supplied by translated game code. Validate both fields
    // together before forming either host pointer (GUEST_HI is exclusive).
    uint64_t queue = (uint64_t)c->x[21];
    if (queue < GUEST_LO || queue > GUEST_HI || 0x99 > GUEST_HI - queue) return;
    const volatile uint8_t *flag = (const volatile uint8_t *)(uintptr_t)(queue + 0x98);
    const volatile int32_t *cursor = (const volatile int32_t *)(uintptr_t)(queue + 0x94);
    bool released = false;
    for (unsigned i = 1; *flag && *cursor <= 0 && !g_rt_unwind; i++) {
        if (i & 63) { spin_hint(); continue; }
        uint64_t d = plat_now_ns() - since;
        if (d < 2000000) continue;
        if (!released && mode != 3 && kernel_turns_past_core0()) kernel_blocking_begin(), released = true;
        if (d < 8000000) sched_yield();
        else { struct timespec ts = {0, 50000}; nanosleep(&ts, NULL); }
    }
    if (released) kernel_blocking_end();
}
