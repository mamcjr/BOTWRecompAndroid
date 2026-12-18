"""Compile the production command-copy helper with a source-recycling callback.
Usage: python tools/test_command_snapshot.py <NDK llvm bin directory>
Run android/out/test_command_snapshot through adb, once with LARECOMP_COPY_SCRATCH=0 and once with 1.
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'runtime/nvn/cmdbuf.c').read_text()
start = source.index('#define COPY_SCRATCH_MIN ')
helper = source[start:source.index('// CallCommands too:', start)]
prefix = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t x[32]; } Cpu;
typedef struct {
    uint8_t *src, *dst;
    unsigned count, written;
    bool nested;
} NvnCmdBuf;
typedef struct { uint32_t op, size; uint64_t x[7]; float f[4]; uint8_t extra[]; } CmdRec;
enum { CMD_END, CMD_JUMP, CMD_CALL, CMD_BARRIER, CMD_TEST, CMD_COUNT };
#define FATAL(...) abort()
#define LOG(...) ((void)0)
#define ENV(...) 0
#define RT_ON_RESET(fn) static void fn(void)
enum { BLOCK = 65536 };
static void large_copy(unsigned count, bool nested);
static void hist_report(uint64_t h) { (void)h; }
static CmdRec first[22], continuation[6], later[12], output[64];
static unsigned recorded;
static CmdRec *rec(Cpu *c, NvnCmdBuf *cb, uint32_t op, uint32_t extra) {
    (void)c;
    if (cb->src) {
        assert(op == CMD_TEST && extra + sizeof(CmdRec) == BLOCK && cb->written < cb->count);
        if (!cb->written) {
            memset(cb->src, 0xa5, cb->count * BLOCK);
            if (cb->nested) large_copy(3, false);
        }
        return (CmdRec *)(cb->dst + cb->written++ * BLOCK);
    }
    assert(op == CMD_TEST && extra == 0);
    if (!recorded) {
        // Allocation callback reuses both this handle and a later handle's source memory.
        memset(first, 0xa5, sizeof first);
        memset(continuation, 0xa5, sizeof continuation);
        memset(later, 0xa5, sizeof later);
    }
    assert(recorded < 64);
    return &output[recorded++];
}
'''
suffix = r'''
static void large_copy(unsigned count, bool nested) {
    Cpu c = {0};
    size_t size = count * BLOCK;
    uint8_t *src = calloc(1, size + sizeof(CmdRec)), *dst = malloc(size), *expected = malloc(size);
    assert(src && dst && expected);
    for (unsigned i = 0; i < count; ++i) {
        CmdRec *r = (CmdRec *)(src + i * BLOCK);
        memset(r, i + (nested ? 1 : 99), BLOCK);
        r->op = CMD_TEST;
        r->size = BLOCK;
    }
    memcpy(expected, src, size);
    NvnCmdBuf cb = {src, dst, count, 0, nested};
    uint64_t handle = (uintptr_t)src;
    copy_lists(&c, &cb, 1, &handle);
    assert(cb.written == count && !memcmp(dst, expected, size));
    free(expected); free(dst); free(src);
}

static void item(CmdRec *r, unsigned value) {
    *r = (CmdRec){.op=CMD_TEST, .size=sizeof(CmdRec)}; r->x[0]=value;
}
int main(void) {
    Cpu c = {0}; NvnCmdBuf cb = {0};
    first[0] = (CmdRec){.op=CMD_BARRIER, .size=sizeof(CmdRec)};
    for (unsigned i=0;i<20;i++) item(&first[i+1],i);
    first[21] = (CmdRec){.op=CMD_JUMP, .size=sizeof(CmdRec)};
    first[21].x[0]=(uintptr_t)continuation;
    for (unsigned i=0;i<5;i++) item(&continuation[i],20+i);
    continuation[5].op=CMD_END;
    later[0] = (CmdRec){.op=CMD_BARRIER, .size=sizeof(CmdRec)};
    for (unsigned i=0;i<10;i++) item(&later[i+1],100+i);
    later[11].op=CMD_END;
    uint64_t handles[]={(uintptr_t)first,(uintptr_t)later};
    copy_lists(&c,&cb,2,handles);
    assert(recorded==35);
    for (unsigned i=0;i<35;i++) {
        assert(output[i].op==CMD_TEST && output[i].size==sizeof(CmdRec));
        assert(output[i].x[0]==(i<25?i:100+i-25));
    }
    copy_lists(&c,&cb,0,NULL); assert(recorded==35);
    const char *flag = getenv("LARECOMP_COPY_SCRATCH");
    bool enabled = flag && !strcmp(flag, "1");
    large_copy(1, false);
    assert(!copy_scratch);
    large_copy(COPY_SCRATCH_MAX / BLOCK, true);
    uint8_t *first_buffer = copy_scratch;
    assert(!!first_buffer == enabled);
    large_copy(7, true);
    large_copy(COPY_SCRATCH_MAX / BLOCK + 1, false);
    assert(copy_scratch == first_buffer);
    if (enabled) {
        assert(copy_acquire() == first_buffer);
        assert(!copy_acquire());  // the slot is occupied
    }
    copy_scratch_reset();  // teardown after an unwound call
    assert(!copy_scratch);
    large_copy(2, false);
    assert(!!copy_scratch == enabled);
    copy_scratch_reset();
    puts("PASS: source recycling, lists, jumps, barriers, empty input, reuse, nesting, overflow and reset");
    return 0;
}
'''
out = root / 'android/out'
out.mkdir(parents=True, exist_ok=True)
cfile = out / 'test_command_snapshot.c'
cfile.write_text(prefix + helper + suffix)
compiler = Path(sys.argv[1]) / 'clang.exe'
if not compiler.exists():
    compiler = compiler.with_name('clang')
subprocess.run([str(compiler), '--target=aarch64-linux-android30',
                '-O1', str(cfile), '-o', str(out / 'test_command_snapshot')], cwd=root, check=True)
