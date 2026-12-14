// Synthetic Maxwell programs, no game data.
#include "shader.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t mov(uint32_t x) { return 0x0100000000070001ull | ((uint64_t)x << 20); }
static uint64_t ldc(int base, int offset, int words, int dst) {
    return 0xef94003000070000ull | ((uint64_t)(words - 1) << 48) |
           ((uint64_t)offset << 20) | (base << 8) | dst;
}
static const uint64_t done = 0xe30000000007000full;
static void check(const char *flag, uint64_t a, uint64_t b, uint64_t c, uint64_t d, unsigned size) {
    setenv("LARECOMP_CB_REACH", flag, 1);
    uint64_t blob[24] = {[17] = a, b, c, [21] = d, done};
    ShaderKey k = {.glsl = true};
    ShaderInfo *s = maxwell_translate_bounded((const uint8_t *)blob, sizeof blob, 0, STAGE_VERTEX, &k);
    assert(s && s->msl);
    if (s->cbuf_size[3] != size) fprintf(stderr, "expected %u, got %u\n", size, s->cbuf_size[3]);
    assert(s->cbuf_size[3] == size && !!(s->cbuf_dynamic & 8) == (size == 65536));
    char array[32];
    snprintf(array, sizeof array, "cb3[%u]", size / 16);
    assert(strstr(s->msl, array));
    maxwell_free(s);
}

int main(void) {
    uint64_t read = ldc(1, 0, 1, 2);
    assert(!mw_cb_reach_on(STAGE_FRAGMENT, "1") && !mw_cb_reach_on(STAGE_VERTEX, NULL));
    check("0", mov(320), read, done, done, 65536);
    check("10", mov(320), read, done, done, 65536);
    check("1", mov(320), read, done, done, 512);
    check("1", mov(252), ldc(1, 0, 2, 2), done, done, 512);
    check("1", mov(252), ldc(1, 0, 2, 1), done, done, 65536);
    check("1", mov(128), read, ldc(255, 4096, 1, 4), done, 4352);
    check("1", mov(65536), read, done, done, 65536);
    check("1", mov(65532), ldc(1, 8, 1, 2), done, done, 65536);
    check("1", mov(32) & ~0x70000ull, read, done, done, 65536);
    check("1", read, done, done, done, 65536);
    check("1", mov(0), ldc(255, 16, 1, 1), read, done, 65536);
    check("1", mov(320), read, ldc(3, 0, 1, 4), done, 65536); // a known bound plus an unknown index
    check("1", mov(256), 0xe24000000100000full, mov(48), read, 512); // @p0 BRA to word 5
    check("1", mov(48), 0xe24000000100000full, mov(256), read, 512);
    check("1", mov(0), 0x1c00000010070101ull, read, done, 512);
    for (unsigned i = 0; i <= 65532; i += 252)
        check("1", mov(i), read, done, done, (i + 256) & ~255u);
    puts("CB3 reach PASS");
}
