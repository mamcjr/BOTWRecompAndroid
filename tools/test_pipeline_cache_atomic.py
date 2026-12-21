#!/usr/bin/env python3
"""Static regression checks for safe, low-contention Vulkan pipeline-cache snapshots."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/device.c").read_text()
exec_source = (root / "runtime/nvn/vulkan/exec.c").read_text()
header = (root / "runtime/nvn/vulkan/vk.h").read_text()
load_start = source.index('    FILE *fp = fopen(PCACHE_FILE, "rb");')
load_end = source.index("    VkPipelineCacheCreateInfo pc =", load_start)
loader = source[load_start:load_end]
create_start = source.index("    VkPipelineCacheCreateInfo pc =", load_start)
create_end = source.index("    g_pcache_loaded_bytes = sz;", create_start)
create = source[create_start:create_end]
start = source.index("static bool vk_pipeline_cache_save_impl(void)")
end = source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)", start)
fn = source[start:end]
wrapper_start = source.index("static bool vk_pipeline_cache_save_serialized(void)")
wrapper_end = source.index("void vk_pipeline_cache_save(void)", wrapper_start)
wrapper = source[wrapper_start:wrapper_end]

checks = {
    "bounded cache-growth retries": "attempt < 3" in fn,
    "cache load is bounded on every platform": "length <= (long)VK_BACKEND_PIPELINE_CACHE_MAX" in loader and
        "vk_backend_cache_compatible(data, (size_t)length, &g_vk.props)" in loader,
    "cache size cap is checked before allocation": loader.index("length <= (long)VK_BACKEND_PIPELINE_CACHE_MAX") <
        loader.index("data = malloc((size_t)length)"),
    "cache data is not accepted after a short read": "fread(data, 1, (size_t)length, fp) == (size_t)length" in loader and
        "if (!sz)" in loader and "data = NULL;" in loader,
    "cache file handle is closed after every load attempt": "fclose(fp);" in loader,
    "cache load validates file seek and length": "fseek(fp, 0, SEEK_END) == 0" in loader and
        "fseek(fp, 0, SEEK_SET) == 0" in loader and "length >= 32" in loader,
    "cache load handles allocation and short-read failures": "data && fread(data, 1, (size_t)length, fp) == (size_t)length" in loader and
        "free(data);" in loader and "data = NULL;" in loader,
    "cache loader is not Android-only": "#ifdef __ANDROID__" not in loader and
        "#else" not in loader,
    "rejected cache does not seed autosave watermark": "pc.initialDataSize = 0;\n        sz = 0;" in create and
        "g_pcache_loaded_bytes = sz;" in source,
    "rejected cache retry clears initial data": "pc.pInitialData = NULL;" in create and
        "pc.initialDataSize = 0;" in create and
        "cache_create_result != VK_SUCCESS" in create,
    "empty cache retry is explicit": "VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));" in create,
    "boolean implementation has no void returns": "return;" not in fn,
    "oversize cache is rejected": "capacity > VK_BACKEND_PIPELINE_CACHE_MAX" in fn,
    "incomplete result triggers fresh size query":
        "if (result == VK_INCOMPLETE)" in fn and
        "vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &required, NULL)" in fn,
    "retry size remains capped": "required > VK_BACKEND_PIPELINE_CACHE_MAX" in fn and
        "capacity > VK_BACKEND_PIPELINE_CACHE_MAX / 2" in fn and
        "? VK_BACKEND_PIPELINE_CACHE_MAX" in fn,
    "allocation failure frees prior buffer": "if (!next) {\n            free(data);" in fn,
    "failed snapshot cannot open temp file": fn.index("if (!got_data || !sz || sz > capacity)") <
        fn.index('fopen(tmp, "wb")'),
    "temp-file open failure is handled": "if (!f) {" in fn and
        "cannot open temporary cache file" in fn,
    "write failure prevents commit": "bool ok = fwrite(data, 1, sz, f) == sz;" in fn,
    "flush precedes close": fn.index("fflush(f)") < fn.index("fclose(f)"),
    "close failure prevents commit": "if (fclose(f) != 0) ok = false;" in fn,
    "atomic same-directory replacement": "ok && rename(tmp, PCACHE_FILE) == 0" in fn,
    "old cache is retained until replacement": fn.index("rename(tmp, PCACHE_FILE)") <
        fn.index('remove("cache/vk_pipelines.bin")'),
    "failed commit removes temp file": "remove(tmp);" in fn,
    "failed commit is reported": "could not commit cache snapshot" in fn,
    "Android save file writes are serialized": "pthread_mutex_lock(&g_pcache_file_lock)" in wrapper and
        "pthread_mutex_unlock(&g_pcache_file_lock)" in wrapper,
    "pipeline cache is not marked externally synchronized":
        "VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT" not in source,
    "pipeline creation remains internally synchronized and concurrent":
        len(re.findall(r"vkCreate(?:Graphics|Compute)Pipelines\(g_vk\.dev,\s*g_vk\.pcache", exec_source)) == 5 and
        "vk_pipeline_cache_host_lock()" not in exec_source and
        "vk_pipeline_cache_host_unlock()" not in exec_source,
    "cache-query mutex macros are portable off Android":
        "#define PCACHE_QUERY_LOCK() ((void)0)" in source and
        "#define PCACHE_QUERY_UNLOCK() ((void)0)" in source,
    "cache memory allocation is outside the host lock":
        fn.index("void *next = realloc(data, capacity);") <
        fn.index("PCACHE_QUERY_LOCK();\n        sz = capacity;"),
    "driver data query is protected by query lock":
        fn.index("PCACHE_QUERY_LOCK();\n        sz = capacity;") <
        fn.index("vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data)") <
        fn.index("PCACHE_QUERY_UNLOCK();\n\n        if (result"),
    "cache lock is released before file I/O":
        fn.rfind("PCACHE_QUERY_UNLOCK();", 0, fn.index("if (!got_data || !sz || sz > capacity)")) <
        fn.index('fopen(tmp, "wb")'),
    "size query is protected by query mutex":
        "PCACHE_QUERY_LOCK();" in source[
            source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)"):
            source.index("static bool vk_pipeline_cache_save_serialized(void)")] and
        "PCACHE_QUERY_UNLOCK();" in source[
            source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)"):
            source.index("static bool vk_pipeline_cache_save_serialized(void)")],
    "autosaver only advances watermark after committed snapshot":
        "if (!vk_pipeline_cache_save_serialized()) return;\n    pcs_saved = sz;" in source,
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} pipeline-cache snapshot checks passed")
