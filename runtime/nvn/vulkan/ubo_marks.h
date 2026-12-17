// Marks of the 256-byte blocks the game rewrites inside its command lists (nvnCommandBufferUpdateUniformBuffer), for
// exec.c's constant buffers read in place (ubo_direct) and patched per draw (cbwin): an open-addressing table that is
// never emptied during a run. It stops taking new blocks at 3/4 of its slots and from then on every block counts as
// marked (copied per draw, the default anyway). Before that stop (until 15/12/2026) a full table made each new block's
// mark walk every slot, on the game's recording thread at every update, and probes grew long well before it was full -
// SwitchUNative's TOTK lost frames the longer a session ran from a full table of that kind (its shader class note).
// No GPU here: tools/test_ubo_marks.c.
#ifndef UBO_MARKS_H
#define UBO_MARKS_H
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    _Atomic uint64_t *blk;   // block index + 1; 0 empty
    _Atomic uint32_t *span;  // beside each block, the bytes of it the updates wrote: first | end << 16 (their union)
    uint32_t slots;          // a power of two
    uint32_t shift;          // 64 - log2(slots)
    _Atomic uint32_t used;   // slots taken
    _Atomic uint32_t full;   // set at 3/4: no more blocks; any block not in the table counts as marked
    _Atomic uint32_t gen;    // bumped when a block or its span grows (cbwin_rows' memo)
} UboMarks;

static inline uint32_t ubo_marks_cap(const UboMarks *m) { return m->slots / 4 * 3; }
static inline uint32_t ubo_marks_home(const UboMarks *m, uint64_t blk) {
    return (uint32_t)(blk * 0x9E3779B97F4A7C15ull >> m->shift) & (m->slots - 1);
}

// Its slot; -1 when not marked; -2 when not in the table but the table is full (counts as marked, with no span)
static inline int ubo_marks_slot(UboMarks *m, uint64_t blk) {
    for (uint32_t i = ubo_marks_home(m, blk), n = 0; n < m->slots; i = (i + 1) & (m->slots - 1), n++) {
        uint64_t v = atomic_load_explicit(&m->blk[i], memory_order_acquire);
        if (!v) return atomic_load_explicit(&m->full, memory_order_acquire) ? -2 : -1;
        if (v == blk + 1) return (int)i;
    }
    return -2;
}
static inline bool ubo_marks_has(UboMarks *m, uint64_t blk) { return ubo_marks_slot(m, blk) != -1; }

// Marks [addr, addr + size). Returns true when this call took the last slot below the stop (the table is full now).
static inline bool ubo_marks_add(UboMarks *m, uint64_t addr, uint64_t size) {
    bool filled = false;
    for (uint64_t blk = addr >> 8; size && blk <= (addr + size - 1) >> 8; blk++) {
        uint64_t lo = addr > blk << 8 ? addr - (blk << 8) : 0, hi = addr + size - (blk << 8);
        if (hi > 256) hi = 256;
        for (uint32_t i = ubo_marks_home(m, blk), n = 0; n < m->slots; i = (i + 1) & (m->slots - 1), n++) {
            uint64_t v = atomic_load_explicit(&m->blk[i], memory_order_acquire);
            if (v && v != blk + 1) continue;  // (another block's slot)
            if (!v) {
                if (atomic_load_explicit(&m->full, memory_order_acquire)) break;  // (full: counts as marked)
                uint64_t z = 0;
                if (!atomic_compare_exchange_strong(&m->blk[i], &z, blk + 1)) {
                    if (z != blk + 1) continue;  // (another thread took it for another block)
                } else if (atomic_fetch_add(&m->used, 1) + 1 >= ubo_marks_cap(m)) {
                    if (!atomic_exchange(&m->full, 1)) filled = true;
                }
            }
            uint32_t s = atomic_load_explicit(&m->span[i], memory_order_acquire), t;
            do {
                uint32_t a = s ? s & 0xFFFF : (uint32_t)lo, b = s ? s >> 16 : (uint32_t)hi;
                if (lo < a) a = (uint32_t)lo;
                if (hi > b) b = (uint32_t)hi;
                t = a | b << 16;
                if (t == s) break;
            } while (!atomic_compare_exchange_weak(&m->span[i], &s, t));
            if (t != s) atomic_fetch_add(&m->gen, 1);
            break;
        }
    }
    return filled;
}
#endif
