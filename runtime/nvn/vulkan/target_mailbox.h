#ifndef BOTW_AR_TARGET_MAILBOX_H
#define BOTW_AR_TARGET_MAILBOX_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t generation;
    void *window;
    int width, height;
    float refresh_hz;
    uint64_t request; // live output request serial, independent of Surface generation
} ARTarget;

typedef struct {
    pthread_mutex_t lock;
    ARTarget published;
    uint64_t high_water;
    void (*retain)(void *);
    void (*release)(void *);
} ARTargetMailbox;

// Window callbacks retain/release the platform handle (ANativeWindow). Retain must be nonblocking
// and must not call the mailbox. Destroy only after stopping publisher/consumer threads.
int ar_target_init(ARTargetMailbox *m, void (*retain)(void *), void (*release)(void *));
void ar_target_destroy(ARTargetMailbox *m);
// Takes ownership of one ref, including if the publish is stale or invalid.
bool ar_target_publish(ARTargetMailbox *m, ARTarget next);
// Records loss even if the matching publication has not yet happened.
bool ar_target_revoke(ARTargetMailbox *m, uint64_t generation);
// A successful snapshot owns one ref. Renderer uses it past unlock and releases after its WSI lifetime.
ARTarget ar_target_snapshot(ARTargetMailbox *m);
void ar_target_release(ARTargetMailbox *m, ARTarget *target);
// A pre-present check only. UI must also recheck its generation when a posted ack is delivered.
bool ar_target_current(ARTargetMailbox *m, uint64_t generation);
#endif
