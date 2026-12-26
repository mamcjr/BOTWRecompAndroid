"""Fault-inject the production pipeline-cache save function; compile for Android or run on WSL.
Usage: python tools/test_pipeline_cache_save.py <NDK llvm bin directory>
       python tools/test_pipeline_cache_save.py --wsl
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'runtime/nvn/vulkan/device.c').read_text()
start = source.index('void vk_pipeline_cache_save(void)')
function = source[start:source.index('// ================================================================== swapchain', start)]
prefix = r'''
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <pthread.h>
#endif
#include "nvn/vulkan/device_compat.h"
static const char *g_test_pcache_file = "cache/vk_pipelines-testdrv-fp0.bin";
#define PCACHE_FILE g_test_pcache_file
static struct { VkDevice dev; VkPipelineCache pcache; } g_vk;
static int queries, allocations, opens, writes, flushes, fsyncs, closes, renames, removes_tmp, removes_dst, removes_legacy;
static int fail_alloc, fail_open, fail_fwrite, fail_fflush, fail_fsync, incomplete;
static size_t cache_size;
static char last_open_tmp[192];
static bool valid_tmp_path(const char *p) {
    char pfx[192];
    int n = snprintf(pfx, sizeof pfx, "%s.tmp.", g_test_pcache_file);
    if (n <= 0 || strncmp(p, pfx, (size_t)n) != 0) return false;
    const char *d = p + n;
    if (!*d) return false;
    for (; *d; d++) if (*d < '0' || *d > '9') return false;
    return true;
}
static FILE *const FAKE_FILE = (FILE *)(uintptr_t)0x12340;
static void *test_malloc(size_t n) { allocations++; return fail_alloc ? NULL : malloc(n); }
static FILE *test_open(const char *a, const char *b) {
    (void)b;
    opens++;
    assert(valid_tmp_path(a));
    assert(strlen(a) < sizeof last_open_tmp);
    strcpy(last_open_tmp, a);
    if (fail_open) { errno = EACCES; return NULL; }
    return FAKE_FILE;
}
static size_t test_fwrite(const void *p, size_t sz, size_t nm, FILE *f) {
    (void)p; (void)sz;
    assert(f == FAKE_FILE);
    writes++;
    if (fail_fwrite) { errno = ENOSPC; return nm > 0 ? nm - 1 : 0; }
    return nm;
}
static int test_ferror(FILE *f) { assert(f == FAKE_FILE); return 0; }
static int test_fflush(FILE *f) { assert(f == FAKE_FILE); flushes++; if (fail_fflush) { errno = EIO; return -1; } return 0; }
static int test_fileno(FILE *f) { assert(f == FAKE_FILE); return 99; }
static int test_fsync(int fd) { assert(fd == 99); fsyncs++; if (fail_fsync) { errno = EIO; return -1; } return 0; }
static int test_fclose(FILE *f) { assert(f == FAKE_FILE); closes++; return 0; }
static int test_rename(const char *oldp, const char *newp) {
    assert(strcmp(oldp, last_open_tmp) == 0);
    assert(strcmp(newp, g_test_pcache_file) == 0);
    renames++;
    return 0;
}
static int test_remove(const char *p) {
    if (strcmp(p, last_open_tmp) == 0) removes_tmp++;
    else if (strcmp(p, g_test_pcache_file) == 0) {
        if (strcmp(p, "cache/vk_pipelines.bin") == 0) removes_legacy++;
        removes_dst++;
    } else if (strcmp(p, "cache/vk_pipelines.bin") == 0) removes_legacy++;
    return 0;
}
static int test_mkdir(const char *a, int b) { (void)a; (void)b; return 0; }
static VkResult test_get(VkDevice d, VkPipelineCache c, size_t *n, void *p) {
    (void)d; (void)c; queries++;
    if (!p) { *n = cache_size; return VK_SUCCESS; }
    if (incomplete) { *n = cache_size + 64; return VK_INCOMPLETE; }
    memset(p, 0, *n); return VK_SUCCESS;
}
#define vkGetPipelineCacheData test_get
#define malloc test_malloc
#define fopen test_open
#define fwrite test_fwrite
#define ferror test_ferror
#define fflush test_fflush
#define fileno test_fileno
#define fsync test_fsync
#define fclose test_fclose
#define rename test_rename
#define remove test_remove
#define mkdir test_mkdir
#define LOG(...) ((void)0)
'''
suffix = r'''
static void reset(void) {
    queries = allocations = opens = writes = flushes = fsyncs = closes = renames = removes_tmp = removes_dst = removes_legacy = 0;
    fail_alloc = fail_open = fail_fwrite = fail_fflush = fail_fsync = incomplete = 0;
    cache_size = 64;
    g_vk.pcache = (VkPipelineCache)(uintptr_t)1;
}
int main(void) {
    unsetenv("LARECOMP_PIPELINE_CACHE_MAX_MB");
    assert(vk_backend_pipeline_cache_limit() == (192u * 1024u * 1024u));
    reset(); g_vk.pcache = VK_NULL_HANDLE; vk_pipeline_cache_save(); assert(!queries && !allocations && !opens);
    reset(); fail_alloc = 1; vk_pipeline_cache_save(); assert(queries == 1 && allocations == 1 && !opens);
    reset(); cache_size = VK_BACKEND_PIPELINE_CACHE_MAX + 1; vk_pipeline_cache_save(); assert(queries == 1 && !allocations && !opens);
    reset(); incomplete = 1; vk_pipeline_cache_save(); assert(queries == 2 && allocations == 1 && !opens);

    reset(); fail_open = 1;
    assert(!vk_pipeline_cache_save_checked(NULL) && queries == 2 && allocations == 1 && opens == 1 &&
           renames == 0 && removes_tmp == 0 && removes_dst == 0 && removes_legacy == 0);

    size_t wrote = 0;
    reset(); cache_size = 96u * 1024u * 1024u;
    assert(vk_pipeline_cache_save_checked(&wrote) && wrote == cache_size && queries == 2 && allocations == 1 &&
           opens == 1 && writes == 1 && flushes == 1 && fsyncs == 1 && closes == 1 && renames == 1 &&
           removes_tmp == 0 && removes_dst == 0);
#ifdef __ANDROID__
    assert(removes_legacy == 1);  // per-driver save cleans legacy single cache/vk_pipelines.bin only AFTER rename
#else
    assert(removes_legacy == 0);
#endif

    // Verify no premature remove(dst) and tmp cleanup on fwrite / fflush / fsync failure
    reset(); fail_fwrite = 1; wrote = 123;
    assert(!vk_pipeline_cache_save_checked(&wrote) && wrote == 0 && writes == 1 && removes_tmp == 1 &&
           renames == 0 && removes_dst == 0 && removes_legacy == 0 && fsyncs == 0);

    reset(); fail_fflush = 1;
    assert(!vk_pipeline_cache_save_checked(NULL) && flushes == 1 && removes_tmp == 1 &&
           renames == 0 && removes_dst == 0 && removes_legacy == 0 && fsyncs == 0);

    reset(); fail_fsync = 1;
    assert(!vk_pipeline_cache_save_checked(NULL) && flushes == 1 && fsyncs == 1 && removes_tmp == 1 &&
           renames == 0 && removes_dst == 0 && removes_legacy == 0);

    // Same path as legacy fallback ("cache/vk_pipelines.bin"): must NOT remove(dst) after rename on POSIX!
    g_test_pcache_file = "cache/vk_pipelines.bin";
    reset(); cache_size = 96u * 1024u * 1024u; wrote = 0;
    assert(vk_pipeline_cache_save_checked(&wrote) && wrote == cache_size && renames == 1 && removes_legacy == 0 && removes_dst == 0);
    g_test_pcache_file = "cache/vk_pipelines-testdrv-fp0.bin";

    setenv("LARECOMP_PIPELINE_CACHE_MAX_MB", "80", 1);
    assert(vk_backend_pipeline_cache_limit() == (80u * 1024u * 1024u));
    reset(); cache_size = 81u * 1024u * 1024u;
    assert(!vk_pipeline_cache_save_checked(NULL) && queries == 1 && !allocations && !opens);
    setenv("LARECOMP_PIPELINE_CACHE_MAX_MB", "96", 1);
    reset(); cache_size = 96u * 1024u * 1024u; wrote = 0;
    assert(vk_pipeline_cache_save_checked(&wrote) && wrote == cache_size && renames == 1);
    unsetenv("LARECOMP_PIPELINE_CACHE_MAX_MB");

    puts("PASS: disabled cache, OOM, 192 MiB limit, per-driver atomic fsync+rename, I/O error recovery, env cap");
    return 0;
}
'''
out = root / 'android/out'
out.mkdir(parents=True, exist_ok=True)
cfile = out / 'test_pipeline_cache_save.c'
cfile.write_text(prefix + function + suffix)
if len(sys.argv) >= 2 and sys.argv[1] == '--wsl':
    inc1 = f"/mnt/{(root / 'runtime').as_posix()[0].lower()}/{(root / 'runtime').as_posix()[3:]}"
    inc2 = f"/mnt/{(root / 'android/deps/out/include').as_posix()[0].lower()}/{(root / 'android/deps/out/include').as_posix()[3:]}"
    c_wsl = f"/mnt/{cfile.as_posix()[0].lower()}/{cfile.as_posix()[3:]}"
    cmd = f"gcc -std=c11 -O1 -Wall -Wextra -Werror -I{inc1} -I{inc2} {c_wsl} -o /tmp/test_pipeline_cache_save && /tmp/test_pipeline_cache_save"
    subprocess.run(['wsl', 'bash', '-c', cmd], check=True)
else:
    clang = Path(sys.argv[1]) / 'clang.exe'
    if not clang.exists():
        clang = Path(sys.argv[1]) / 'clang'
    subprocess.run([str(clang), '--target=aarch64-linux-android30',
                    '-O1', '-Iruntime', '-Iandroid/deps/out/include', str(cfile),
                    '-o', str(out / 'test_pipeline_cache_save')], cwd=root, check=True)
