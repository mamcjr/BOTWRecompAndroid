// Host unit test of runtime/nvn/vulkan/vk_compile_lock.h: one compile at a time, the best rank in line first (a queued one that
// a draw comes to wait for goes before all), the queued one in the driver hurried meanwhile, and one that doesn't come back holds the others only up
// to the limit.
//   cc -std=c11 -Iruntime tools/test_compile_lock.c -o /tmp/t -lpthread && /tmp/t
#undef NDEBUG
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#include "nvn/vulkan/vk_compile_lock.h"

static atomic_int hurried_tid, hurries;
static void hurry(int tid, bool on) { atomic_store(&hurried_tid, on ? tid : 0); if (on) atomic_fetch_add(&hurries, 1); }
static VkCompileLock l = VK_COMPILE_LOCK_INIT(10000000000ull, 0, 10000000000ull, hurry);
static int job[8];
static atomic_int inside, worst, order;
static int plain;  // (written only while inside: the thread sanitizer sees a lock that isn't one)

static int waiting(void) { int n = 0; for (int i = 0; i < VK_COMPILE_RANKS; i++) n += l.line[i]; return n; }

static void *many(void *a) {
    int me = (int)(intptr_t)a;
    for (int i = 0; i < 300; i++) {
        const void *j = (i + me) % 3 ? &job[me] : NULL;
        if (me == 0 && i % 7 == 0) vk_compile_want(&l, i % 2 ? &job[i % 8] : NULL);
        uint64_t n = vk_compile_enter(&l, j, me % 4 + 1, me + 1);
        int now = atomic_fetch_add(&inside, 1) + 1;
        if (now > atomic_load(&worst)) atomic_store(&worst, now);
        plain++;
        if (i % 50 == 0) usleep(200);
        atomic_fetch_sub(&inside, 1);
        vk_compile_leave(&l, n, j, me % 4 + 1, me + 1);
    }
    return NULL;
}

typedef struct { const void *job; int rank, got; } One;
static void *one(void *a) {
    One *o = a;
    uint64_t n = vk_compile_enter(&l, o->job, o->rank, 100);
    o->got = atomic_fetch_add(&order, 1);
    usleep(1000);
    vk_compile_leave(&l, n, o->job, o->rank, 100);
    return NULL;
}

int main(void) {
    pthread_t t[8];
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, many, (void *)(intptr_t)i);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    vk_compile_want(&l, NULL);
    assert(atomic_load(&worst) == 1 && plain == 8 * 300 && !l.running && !waiting() && !atomic_load(&hurried_tid));

    // Four queued are in line; a draw waits for a fifth, then for the third: they go first, and the one in the driver is hurried.
    atomic_store(&hurries, 0);
    uint64_t n = vk_compile_enter(&l, &job[7], VK_COMPILE_QUEUED, 7);
    One o[5] = {{&job[0], VK_COMPILE_AHEAD, 0}, {&job[1], VK_COMPILE_COMPUTE, 0}, {&job[2], VK_COMPILE_QUEUED, 0},
                {&job[3], VK_COMPILE_BODY, 0}, {NULL, VK_COMPILE_QUEUED, 0}};
    for (int i = 0; i < 4; i++) { pthread_create(&t[i], NULL, one, &o[i]); usleep(20000); }
    assert(atomic_load(&order) == 0 && !atomic_load(&hurries));
    pthread_create(&t[4], NULL, one, &o[4]);
    usleep(20000);
    assert(atomic_load(&hurried_tid) == 7 && atomic_load(&hurries) == 1);
    vk_compile_want(&l, &job[2]);
    usleep(20000);
    pthread_mutex_lock(&l.m);
    assert(atomic_load(&order) == 0 && l.line[VK_COMPILE_WAITED] == 2);
    pthread_mutex_unlock(&l.m);
    vk_compile_leave(&l, n, &job[7], VK_COMPILE_QUEUED, 7);
    for (int i = 0; i < 5; i++) pthread_join(t[i], NULL);
    assert(o[4].got + o[2].got == 1 && atomic_load(&order) == 5 && !atomic_load(&hurried_tid) && !waiting());
    assert(o[3].got == 2 && o[1].got == 3 && o[0].got == 4);
    vk_compile_want(&l, NULL);

    // After a waited one, a queued one holds off for the grace; another waited one doesn't.
    l.grace_ns = 200000000ull;
    n = vk_compile_enter(&l, NULL, VK_COMPILE_QUEUED, 1);
    vk_compile_leave(&l, n, NULL, VK_COMPILE_QUEUED, 1);
    uint64_t t0 = vk_compile_clock();
    n = vk_compile_enter(&l, NULL, VK_COMPILE_QUEUED, 1);
    vk_compile_leave(&l, n, NULL, VK_COMPILE_QUEUED, 1);
    assert(vk_compile_clock() - t0 < 100000000ull);
    n = vk_compile_enter(&l, &job[0], VK_COMPILE_QUEUED, 1);
    vk_compile_leave(&l, n, &job[0], VK_COMPILE_QUEUED, 1);
    assert(vk_compile_clock() - t0 >= 190000000ull);

    // A compute shader holds off longer, but only up to its patience.
    vk_compile_leave(&l, vk_compile_enter(&l, NULL, 0, 1), NULL, 0, 1);
    t0 = vk_compile_clock();
    vk_compile_leave(&l, vk_compile_enter(&l, &job[0], VK_COMPILE_COMPUTE, 1), &job[0], VK_COMPILE_COMPUTE, 1);
    assert(vk_compile_clock() - t0 >= 1990000000ull);
    l.patience_ns = 400000000ull;
    vk_compile_leave(&l, vk_compile_enter(&l, NULL, 0, 1), NULL, 0, 1);
    t0 = vk_compile_clock();
    vk_compile_leave(&l, vk_compile_enter(&l, &job[0], VK_COMPILE_COMPUTE, 1), &job[0], VK_COMPILE_COMPUTE, 1);
    assert(vk_compile_clock() - t0 >= 390000000ull && vk_compile_clock() - t0 < 900000000ull);

    // One that hangs: the next starts beside it after the limit, and the hung one's end frees nothing of the new one's.
    l.limit_ns = 400000000ull;
    uint64_t hung = vk_compile_enter(&l, &job[0], VK_COMPILE_QUEUED, 5);
    t0 = vk_compile_clock();
    uint64_t next = vk_compile_enter(&l, NULL, VK_COMPILE_QUEUED, 6);
    uint64_t dt = vk_compile_clock() - t0;
    assert(dt >= 350000000ull && dt < 3000000000ull && next != hung && !atomic_load(&hurried_tid));
    vk_compile_leave(&l, hung, &job[0], VK_COMPILE_QUEUED, 5);
    assert(l.running == next);
    vk_compile_leave(&l, next, NULL, VK_COMPILE_QUEUED, 6);
    assert(!l.running && !waiting());
    puts("test_compile_lock: ok");
    return 0;
}
