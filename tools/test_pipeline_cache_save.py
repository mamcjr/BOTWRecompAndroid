"""Fault-inject the production pipeline-cache save function; compile for Android or run on WSL.
Usage: python tools/test_pipeline_cache_save.py <NDK llvm bin directory>
       python tools/test_pipeline_cache_save.py --wsl
Run android/out/test_pipeline_cache_save through adb (no game files required).
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'runtime/nvn/vulkan/device.c').read_text()
start = source.index('static size_t pcache_save_limit(void) {')
function = source[start:source.index('// ================================================================== swapchain', start)]
prefix = r'''
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "nvn/vulkan/device_compat.h"
static struct { VkDevice dev; VkPipelineCache pcache; } g_vk;
static int queries, allocations, opens, fail_alloc, incomplete, fail_write, can_open, renames, removes;
static int fail_flush, fail_sync, fail_close, fail_rename, syncs, closes, removes_file, removes_legacy;
static const char *cache_file = "cache/test.bin";
static size_t cache_size, grows, written;
bool vk_low_ram(void) { return false; }
bool vk_low_ram_auto(long *total_mb) { *total_mb = 11000; return false; }
static void *test_malloc(size_t n) { allocations++; return fail_alloc ? NULL : malloc(n); }
static FILE *test_open(const char *a, const char *b) { (void)a; (void)b; opens++; if (!can_open) errno = EACCES; return can_open ? tmpfile() : NULL; }
static size_t test_write(const void *p, size_t a, size_t n, FILE *f) { (void)p; (void)a; (void)f; written = n; return fail_write ? n / 2 : n; }
static int test_flush(FILE *f) { (void)f; return fail_flush ? (errno = ENOSPC, EOF) : 0; }
static int test_sync(int fd) { (void)fd; syncs++; return fail_sync ? (errno = EIO, -1) : 0; }
static int test_close(FILE *f) { closes++; int r = fclose(f); return fail_close ? (errno = ENOSPC, EOF) : r; }
static int test_rename(const char *a, const char *b) {  // (only a whole file, already on the storage, takes the old one's place)
    assert(syncs == 1 && closes == 1 && !strncmp(a, b, strlen(b)) && !strcmp(a + strlen(b), ".tmp") && !strcmp(b, cache_file));
    renames++; return fail_rename ? (errno = EACCES, -1) : 0;
}
static int test_remove(const char *a) {
    if (!strcmp(a, cache_file)) removes_file++;
    if (!strcmp(a, "cache/vk_pipelines.bin")) removes_legacy++;
    removes++; return 0;
}
static int test_mkdir(const char *a, int b) { (void)a; (void)b; return 0; }
static VkResult test_get(VkDevice d, VkPipelineCache c, size_t *n, void *p) {
    (void)d; (void)c; queries++;
    if (!p) { *n = cache_size; return VK_SUCCESS; }
    cache_size += grows;  // (pipelines made since the size was asked)
    if (incomplete || *n < cache_size) return VK_INCOMPLETE;
    *n = cache_size; memset(p, 0, *n); return VK_SUCCESS;
}
#define vkGetPipelineCacheData test_get
#define malloc test_malloc
#define fopen test_open
#define fwrite test_write
#define fflush test_flush
#define fsync test_sync
#define fclose test_close
#define rename test_rename
#define remove test_remove
#define PCACHE_FILE cache_file
#define mkdir test_mkdir
#define LOG(...) ((void)0)
'''
suffix = r'''
static void reset(void) {
    queries = allocations = opens = fail_alloc = incomplete = fail_write = can_open = renames = removes = 0;
    fail_flush = fail_sync = fail_close = fail_rename = syncs = closes = removes_file = removes_legacy = 0;
    cache_size = 64, grows = written = 0;
    g_vk.pcache = (VkPipelineCache)(uintptr_t)1;
}
int main(void) {
    reset(); g_vk.pcache = VK_NULL_HANDLE; vk_pipeline_cache_save(); assert(!queries && !allocations && !opens);
    reset(); fail_alloc = 1; vk_pipeline_cache_save(); assert(queries == 1 && allocations == 1 && !opens);
    reset(); cache_size = VK_BACKEND_PIPELINE_CACHE_MAX + 1; vk_pipeline_cache_save(); assert(queries == 1 && !allocations && !opens);
    reset(); incomplete = 1; vk_pipeline_cache_save(); assert(queries == 2 && allocations == 1 && !opens);
    reset(); vk_pipeline_cache_save(); assert(queries == 2 && allocations == 1 && opens == 1 && !renames && !removes);
    reset(); can_open = 1; cache_size = 70u << 20; assert(pcache_save() == 70u << 20 && written == 70u << 20 && renames == 1);  // (past 0.9.2's 64 MB)
    reset(); can_open = 1; cache_size = 70u << 20; grows = 3u << 20; assert(pcache_save() == 73u << 20 && renames == 1);  // (grew between the calls)
    // (whatever step fails, the old file stays and only the .tmp goes)
    int *fail[] = {&fail_write, &fail_flush, &fail_sync, &fail_close, &fail_rename};
    for (unsigned i = 0; i < sizeof fail / sizeof *fail; i++) {
        size_t wrote = 123;
        reset(); can_open = *fail[i] = 1;
        assert(!vk_pipeline_cache_save_checked(&wrote) && !wrote && closes == 1 && removes == 1 && !removes_file && !removes_legacy);
        assert(renames == (fail[i] == &fail_rename));
    }
    size_t wrote = 0;
    reset(); can_open = 1; cache_size = 96u << 20;
    assert(vk_pipeline_cache_save_checked(&wrote) && wrote == cache_size && syncs == 1 && renames == 1 && !removes_file);
#ifdef __ANDROID__
    assert(removes_legacy == 1);  // (the old single file goes, after the rename)
#endif
    cache_file = "cache/vk_pipelines.bin";  // (that one itself, as on the other systems: it stays)
    reset(); can_open = 1; assert(vk_pipeline_cache_save_checked(NULL) && renames == 1 && !removes);
    cache_file = "cache/test.bin";
    const size_t mb = 1024 * 1024;
    assert(vk_backend_cache_save_limit(NULL, true, 3700) == 64 * mb && vk_backend_cache_save_limit(NULL, false, 5500) == 128 * mb);
    assert(vk_backend_cache_save_limit("", false, 7400) == 192 * mb && vk_backend_cache_save_limit(NULL, false, 0) == 192 * mb);
    assert(vk_backend_cache_save_limit("20", false, 11000) == 20 * mb && vk_backend_cache_save_limit("0", false, 11000) == 192 * mb);
    assert(vk_backend_cache_save_limit("300", true, 3700) == 300 * mb && vk_backend_cache_save_limit("99999999999", true, 3700) == 512 * mb);
    assert(vk_backend_cache_read_limit(20 * mb) == 192 * mb && vk_backend_cache_read_limit(300 * mb) == 300 * mb);
    puts("PASS: disabled cache, OOM, size limit, growing cache, valid snapshot, past 64 MB, a failure at each step of the write and the limit by RAM");
    return 0;
}
'''
out = root / 'android/out'
out.mkdir(parents=True, exist_ok=True)
cfile = out / 'test_pipeline_cache_save.c'
cfile.write_text(prefix + function + suffix)
if len(sys.argv) >= 2 and sys.argv[1] == '--wsl':
    def wsl(path): return f"/mnt/{path.as_posix()[0].lower()}/{path.as_posix()[3:]}"
    cmd = (f"gcc -std=c11 -O1 -Wall -Wextra -Werror -pthread -I{wsl(root / 'runtime')} -I{wsl(root / 'android/deps/out/include')} "
           f"{wsl(cfile)} -o /tmp/test_pipeline_cache_save && /tmp/test_pipeline_cache_save")
    subprocess.run(['wsl', 'bash', '-c', cmd], check=True)
else:
    clang = Path(sys.argv[1]) / ('clang.exe' if sys.platform == 'win32' else 'clang')
    subprocess.run([str(clang), '--target=aarch64-linux-android30',
                    '-O1', '-Iruntime', '-Iandroid/deps/out/include', str(cfile),
                    '-o', str(out / 'test_pipeline_cache_save')], cwd=root, check=True)
