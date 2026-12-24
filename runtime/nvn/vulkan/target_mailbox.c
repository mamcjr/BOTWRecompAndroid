#include "target_mailbox.h"
#include <assert.h>
#include <math.h>

int ar_target_init(ARTargetMailbox *m, void (*retain)(void *), void (*release)(void *)) {
    assert(m && retain && release);
    m->published = (ARTarget){0};
    m->high_water = 0;
    m->retain = retain;
    m->release = release;
    return pthread_mutex_init(&m->lock, NULL);
}

void ar_target_destroy(ARTargetMailbox *m) {
    ar_target_release(m, &m->published);
    pthread_mutex_destroy(&m->lock);
}

bool ar_target_publish(ARTargetMailbox *m, ARTarget next) {
    if (!next.window || !next.generation || next.width <= 0 || next.height <= 0) {
        ar_target_release(m, &next);
        return false;
    }
    if (!isfinite(next.refresh_hz) || next.refresh_hz <= 0) next.refresh_hz = 0;
    pthread_mutex_lock(&m->lock);
    const bool accepted = next.generation > m->high_water;
    if (accepted) {
        ARTarget old = m->published;
        m->published = next;
        m->high_water = next.generation;
        next = old;
    }
    pthread_mutex_unlock(&m->lock);
    ar_target_release(m, &next);
    return accepted;
}

bool ar_target_revoke(ARTargetMailbox *m, uint64_t generation) {
    if (!generation) return false;
    ARTarget old = {0};
    pthread_mutex_lock(&m->lock);
    if (generation >= m->high_water) {
        m->high_water = generation;
        old = m->published;
        m->published = (ARTarget){0};
    }
    pthread_mutex_unlock(&m->lock);
    const bool removed = old.window != NULL;
    ar_target_release(m, &old);
    return removed;
}

ARTarget ar_target_snapshot(ARTargetMailbox *m) {
    pthread_mutex_lock(&m->lock);
    ARTarget snapshot = m->published;
    if (snapshot.window) m->retain(snapshot.window);
    pthread_mutex_unlock(&m->lock);
    return snapshot;
}

void ar_target_release(ARTargetMailbox *m, ARTarget *target) {
    void *window = target->window;
    *target = (ARTarget){0};
    if (window) m->release(window);
}

bool ar_target_current(ARTargetMailbox *m, uint64_t generation) {
    pthread_mutex_lock(&m->lock);
    const bool current = generation && m->published.generation == generation;
    pthread_mutex_unlock(&m->lock);
    return current;
}
