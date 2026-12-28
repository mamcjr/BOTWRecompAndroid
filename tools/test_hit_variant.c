// Host unit test of runtime/nvn/hit_variant.h: which program of a material's array is told to be the damage variant.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "nvn/hit_variant.h"

enum { N = 12, STEP = 0x100 };
static uint8_t guest[4][N * STEP] __attribute__((aligned(16)));  // (four materials' arrays of NVNprogram)
static uint8_t code[64][0x200];

static NvnProgram *set(NvnHitPrev last[2], uint64_t at, int vs, int fs) {  // (nvnProgramInitialize and SetShaders)
    NvnProgram *p = calloc(1, sizeof *p);
    SET_HOST(at, p);
    p->stages[0].code_addr = (uint64_t)(uintptr_t)code[vs];
    p->stages[1].code_addr = (uint64_t)(uintptr_t)code[fs];
    p->stage_mask = 3;
    nvn_note_hit_variant(last, p, at);
    return p;
}
static uint64_t at(int m, int i) { return (uint64_t)(uintptr_t)&guest[m][i * STEP]; }

int main(void) {
    for (int i = 0; i < 64; i++) memset(code[i], i + 1, sizeof code[i]);
    NvnHitPrev last[2] = {0};

    // A material as BOTW sets it: programs 3..11, then 0..2. 9 is the one drawn, 11 its damage variant (the same vertex shader).
    static const int order[N] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2};
    static const int vs[N] = {30, 31, 31, 1, 2, 3, 4, 5, 6, 7, 8, 7}, fs[N] = {40, 41, 41, 11, 12, 13, 14, 15, 16, 17, 18, 19};
    NvnProgram *p[N];
    for (int i = 0; i < N; i++) p[order[i]] = set(last, at(0, order[i]), vs[order[i]], fs[order[i]]);
    for (int i = 0; i < N; i++) assert(p[i]->hit_known == (i == 9) && p[i]->is_hit == (i == 11));
    assert(p[9]->hit[0].code_addr == p[11]->stages[0].code_addr && p[9]->hit[1].code_addr == p[11]->stages[1].code_addr);
    assert(p[9]->hit_check == nvn_hit_check(p[11]->stages));

    // The code replaced since: the check no longer matches.
    code[19][0x38] ^= 1;
    assert(p[9]->hit_check != nvn_hit_check(p[9]->hit));
    code[19][0x38] ^= 1;
    assert(p[9]->hit_check == nvn_hit_check(p[9]->hit));

    // The same shaders two apart: no variant. A gap in the array, or two arrays: not neighbours.
    memset(last, 0, sizeof last);
    NvnProgram *a = set(last, at(1, 0), 1, 11);
    set(last, at(1, 1), 2, 12);
    set(last, at(1, 2), 1, 11);
    assert(!a->hit_known);
    memset(last, 0, sizeof last);
    a = set(last, at(1, 0), 1, 11);
    set(last, at(1, 1), 2, 12);
    set(last, at(1, 3), 1, 13);
    assert(!a->hit_known);
    memset(last, 0, sizeof last);
    a = set(last, at(1, 10), 1, 11);
    set(last, at(1, 11), 2, 12);
    set(last, at(3, 0), 1, 13);
    assert(!a->hit_known);

    // The first one finalized meanwhile: left alone.
    memset(last, 0, sizeof last);
    a = set(last, at(2, 0), 1, 11);
    set(last, at(2, 1), 2, 12);
    SET_HOST(at(2, 0), 0);
    set(last, at(2, 2), 1, 13);
    assert(!a->hit_known);

    // A geometry stage: not a material's.
    memset(last, 0, sizeof last);
    a = set(last, at(2, 4), 1, 11);
    a->stage_mask = 7;
    set(last, at(2, 5), 2, 12);
    set(last, at(2, 6), 1, 13);
    assert(!a->hit_known);

    printf("PASS: test_hit_variant\n");
    return 0;
}
