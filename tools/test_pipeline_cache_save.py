"""Fault-inject the production pipeline-cache save function; compile for Android.
Usage: python tools/test_pipeline_cache_save.py <NDK llvm bin directory>
Run android/out/test_pipeline_cache_save through adb (no game files required).
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'runtime/nvn/vulkan/device.c').read_text()
start = source.index('static size_t pcache_save_limit(void)')
function = source[start:source.index('// ================================================================== swapchain', start)]
prefix = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn/vulkan/device_compat.h"
static struct { VkDevice dev; VkPipelineCache pcache; } g_vk;
static int queries, allocations, opens, fail_alloc, incomplete, fail_write, can_open, renames, removes;
static size_t cache_size, grows, written;
bool vk_low_ram(void) { return false; }
bool vk_low_ram_auto(long *total_mb) { *total_mb = 11000; return false; }
static void *test_malloc(size_t n) { allocations++; return fail_alloc ? NULL : malloc(n); }
static FILE *test_open(const char *a, const char *b) { (void)a; (void)b; opens++; return can_open ? tmpfile() : NULL; }
static size_t test_write(const void *p, size_t a, size_t n, FILE *f) { (void)p; (void)a; (void)f; written = n; return fail_write ? n / 2 : n; }
static int test_rename(const char *a, const char *b) { (void)a; (void)b; renames++; return 0; }
static int test_remove(const char *a) { (void)a; removes++; return 0; }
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
#define rename test_rename
#define remove test_remove
#define PCACHE_FILE "cache/test.bin"
#define mkdir test_mkdir
#define LOG(...) ((void)0)
'''
suffix = r'''
static void reset(void) {
    queries = allocations = opens = fail_alloc = incomplete = fail_write = can_open = renames = removes = 0;
    cache_size = 64, grows = written = 0;
    g_vk.pcache = (VkPipelineCache)(uintptr_t)1;
}
int main(void) {
    reset(); g_vk.pcache = VK_NULL_HANDLE; vk_pipeline_cache_save(); assert(!queries && !allocations && !opens);
    reset(); fail_alloc = 1; vk_pipeline_cache_save(); assert(queries == 1 && allocations == 1 && !opens);
    reset(); cache_size = VK_BACKEND_PIPELINE_CACHE_MAX + 1; vk_pipeline_cache_save(); assert(queries == 1 && !allocations && !opens);
    reset(); incomplete = 1; vk_pipeline_cache_save(); assert(queries == 2 && allocations == 1 && !opens);
    reset(); vk_pipeline_cache_save(); assert(queries == 2 && allocations == 1 && opens == 1);
    reset(); can_open = 1; cache_size = 70u << 20; assert(pcache_save() == 70u << 20 && written == 70u << 20 && renames == 1);  // (past 0.9.2's 64 MB)
    reset(); can_open = 1; cache_size = 70u << 20; grows = 3u << 20; assert(pcache_save() == 73u << 20 && renames == 1);  // (grew between the calls)
    reset(); can_open = fail_write = 1; assert(!pcache_save() && !renames && removes == 1);  // (storage full: the old file stays)
    const size_t mb = 1024 * 1024;
    assert(vk_backend_cache_save_limit(NULL, true, 3700) == 64 * mb && vk_backend_cache_save_limit(NULL, false, 5500) == 128 * mb);
    assert(vk_backend_cache_save_limit("", false, 7400) == 192 * mb && vk_backend_cache_save_limit(NULL, false, 0) == 192 * mb);
    assert(vk_backend_cache_save_limit("20", false, 11000) == 20 * mb && vk_backend_cache_save_limit("0", false, 11000) == 192 * mb);
    assert(vk_backend_cache_save_limit("99999999999", true, 3700) == VK_BACKEND_PIPELINE_CACHE_MAX);
    puts("PASS: disabled cache, OOM, size limit, growing cache, valid snapshot, past 64 MB, full storage and the limit by RAM");
    return 0;
}
'''
out = root / 'android/out'
out.mkdir(parents=True, exist_ok=True)
cfile = out / 'test_pipeline_cache_save.c'
cfile.write_text(prefix + function + suffix)
clang = Path(sys.argv[1]) / ('clang.exe' if sys.platform == 'win32' else 'clang')
subprocess.run([str(clang), '--target=aarch64-linux-android30',
                '-O1', '-Iruntime', '-Iandroid/deps/out/include', str(cfile),
                '-o', str(out / 'test_pipeline_cache_save')], cwd=root, check=True)
