// The uniform update marks (runtime/nvn/vulkan/ubo_marks.h): lookups, spans, and the stop at 3/4 that keeps a mark from
// walking the whole table, without a GPU.
//   tools/test_android_runtime.ps1 (on a phone), or on a host:
//   cc -std=gnu11 -Wall -Wextra -Iruntime/nvn/vulkan tools/test_ubo_marks.c -o test_ubo_marks && ./test_ubo_marks
#include <stdio.h>
#include <string.h>
#include "../runtime/nvn/vulkan/ubo_marks.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { SLOTS = 64 };
static _Atomic uint64_t blk[SLOTS];
static _Atomic uint32_t span[SLOTS];
static UboMarks m = {.blk = blk, .span = span, .slots = SLOTS, .shift = 58};

static void reset(void) {
    memset((void *)blk, 0, sizeof blk), memset((void *)span, 0, sizeof span);
    atomic_store(&m.used, 0), atomic_store(&m.full, 0), atomic_store(&m.gen, 0);
}
static uint32_t span_of(uint64_t b) { int i = ubo_marks_slot(&m, b); return i >= 0 ? atomic_load(&span[i]) : 0; }
// the longest walk a lookup of a block not in the table takes now
static uint32_t longest_miss(void) {
    uint32_t worst = 0;
    for (uint32_t h = 0; h < SLOTS; h++) {
        uint32_t n = 0;
        for (uint32_t i = h; atomic_load(&blk[i]) && n < SLOTS; i = (i + 1) & (SLOTS - 1)) n++;
        if (n > worst) worst = n;
    }
    return worst;
}

int main(void) {
    reset();
    CHECK(ubo_marks_cap(&m) == 48, "cap %u", ubo_marks_cap(&m));
    CHECK(ubo_marks_slot(&m, 5) == -1, "empty: not marked");
    // one update inside a block: its span
    ubo_marks_add(&m, 0x1000 + 0x40, 0x30);
    CHECK(ubo_marks_has(&m, 0x10), "block 0x10 marked");
    CHECK(span_of(0x10) == (0x40u | 0x70u << 16), "span %#x", span_of(0x10));
    CHECK(!ubo_marks_has(&m, 0x11), "the next block is not");
    // a second update widens the span; the same one again changes nothing
    uint32_t g0 = atomic_load(&m.gen);
    ubo_marks_add(&m, 0x1000 + 0x10, 0x10);
    CHECK(span_of(0x10) == (0x10u | 0x70u << 16), "span widened %#x", span_of(0x10));
    CHECK(atomic_load(&m.gen) == g0 + 1, "gen bumped once");
    ubo_marks_add(&m, 0x1000 + 0x10, 0x10);
    CHECK(atomic_load(&m.gen) == g0 + 1, "same update: gen unchanged");
    CHECK(atomic_load(&m.used) == 1, "one block used");
    // an update across four blocks (0x20f0..0x2310)
    ubo_marks_add(&m, 0x20f0, 0x220);
    CHECK(span_of(0x20) == (0xf0u | 0x100u << 16) && span_of(0x21) == (0u | 0x100u << 16) && span_of(0x22) == (0u | 0x100u << 16) &&
          span_of(0x23) == (0u | 0x10u << 16), "four blocks %#x %#x %#x %#x", span_of(0x20), span_of(0x21), span_of(0x22), span_of(0x23));
    CHECK(atomic_load(&m.used) == 5, "five blocks used (%u)", atomic_load(&m.used));
    // fill up: it stops at 3/4
    int filled_at = -1;
    for (uint64_t b = 0x100; b < 0x100 + 200; b++)
        if (ubo_marks_add(&m, b << 8, 16) && filled_at < 0) filled_at = (int)atomic_load(&m.used);
    CHECK(filled_at == 48, "full at %d", filled_at);
    CHECK(atomic_load(&m.used) == 48 && atomic_load(&m.full) == 1, "used %u full %u", atomic_load(&m.used), atomic_load(&m.full));
    CHECK(longest_miss() <= SLOTS - 16, "a miss walks at most the taken slots (%u)", longest_miss());
    // full: every block counts as marked; the marked ones keep their spans and still widen
    CHECK(ubo_marks_slot(&m, 0x7777) == -2 && ubo_marks_has(&m, 0x7777), "unmarked block after full: counts as marked");
    CHECK(span_of(0x10) == (0x10u | 0x70u << 16), "old span kept");
    ubo_marks_add(&m, 0x1000, 0x100);
    CHECK(span_of(0x10) == (0x0u | 0x100u << 16), "old block still widens %#x", span_of(0x10));
    CHECK(!ubo_marks_add(&m, 0x99900, 16) && atomic_load(&m.used) == 48, "no new block once full");
    // every block marked before the stop is found
    int missing = 0;
    for (uint64_t b = 0x100; b < 0x100 + 43; b++) missing += ubo_marks_slot(&m, b) < 0;  // (43 new ones fill it from 5)
    CHECK(!missing, "%d marked blocks not found", missing);
    // a reset (a reboot) empties it
    reset();
    CHECK(ubo_marks_slot(&m, 0x10) == -1 && !atomic_load(&m.full), "reset");
    // size 0 marks nothing
    ubo_marks_add(&m, 0x5000, 0);
    CHECK(atomic_load(&m.used) == 0, "size 0");
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
