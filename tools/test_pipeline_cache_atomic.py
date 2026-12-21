#!/usr/bin/env python3
"""Static regression checks for safe, low-contention Vulkan pipeline-cache snapshots."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/device.c").read_text()
exec_source = (root / "runtime/nvn/vulkan/exec.c").read_text()
header = (root / "runtime/nvn/vulkan/vk.h").read_text()
start = source.index("static bool vk_pipeline_cache_save_impl(void)")
end = source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)", start)
fn = source[start:end]
wrapper_start = source.index("static bool vk_pipeline_cache_save_serialized(void)")
wrapper_end = source.index("void vk_pipeline_cache_save(void)", wrapper_start)
wrapper = source[wrapper_start:wrapper_end]

checks = {
    "bounded cache-growth retries": "attempt < 3" in fn,
    "boolean implementation has no void returns": "return;" not in fn,
    "oversize cache is rejected": "capacity > VK_BACKEND_PIPELINE_CACHE_MAX" in fn,
    "incomplete result triggers fresh size query": "result != VK_INCOMPLETE" in fn and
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
    "all Android graphics and compute pipeline-cache calls are serialized":
        len(re.findall(
            r"#ifdef __ANDROID__\s+vk_pipeline_cache_host_lock\(\);\s+#endif\s+"
            r"(?:VkResult\s+\w+\s*=\s*)?vkCreate(?:Graphics|Compute)Pipelines"
            r"\(g_vk\.dev,\s*g_vk\.pcache,[^;]*;\s+#ifdef __ANDROID__\s+"
            r"vk_pipeline_cache_host_unlock\(\);\s+#endif",
            exec_source, re.S)) == 5 and
        len(re.findall(r"vkCreate(?:Graphics|Compute)Pipelines\(g_vk\.dev,\s*g_vk\.pcache", exec_source)) == 5,
    "cache host-lock API is declared only for Android":
        "#ifdef __ANDROID__\nvoid vk_pipeline_cache_host_lock(void);\nvoid vk_pipeline_cache_host_unlock(void);\n#endif" in header,
    "cache host-lock API uses the shared cache mutex":
        "void vk_pipeline_cache_host_lock(void) { pthread_mutex_lock(&g_pcache_save_lock); }" in source and
        "void vk_pipeline_cache_host_unlock(void) { pthread_mutex_unlock(&g_pcache_save_lock); }" in source,
    "cache mutex macros are portable off Android":
        "#define PCACHE_HOST_LOCK() ((void)0)" in source and
        "#define PCACHE_HOST_UNLOCK() ((void)0)" in source,
    "cache memory allocation is outside the host lock":
        fn.index("void *next = realloc(data, capacity);") <
        fn.index("PCACHE_HOST_LOCK();\\n        sz = capacity;"),
    "driver data query is protected by host lock":
        fn.index("PCACHE_HOST_LOCK();\\n        sz = capacity;") <
        fn.index("vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data)") <
        fn.index("PCACHE_HOST_UNLOCK();\\n\\n        if (result"),
    "cache lock is released before file I/O":
        fn.rfind("PCACHE_HOST_UNLOCK();", 0, fn.index("if (!got_data || !sz || sz > capacity)")) <
        fn.index('fopen(tmp, "wb")'),
    "size query is protected by cache mutex":
        "pthread_mutex_lock(&g_pcache_save_lock)" in source[
            source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)"):
            source.index("static bool vk_pipeline_cache_save_serialized(void)")],
    "autosaver only advances watermark after committed snapshot":
        "if (!vk_pipeline_cache_save_serialized()) return;\n    pcs_saved = sz;" in source,
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} pipeline-cache snapshot checks passed")
