#!/usr/bin/env python3
"""Static regression checks for failure-safe, serialized Vulkan pipeline-cache snapshots."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("static bool vk_pipeline_cache_save_impl(void)")
end = source.index("// ================================================================== swapchain", start)
fn = source[start:end]
wrapper_start = source.index("static bool vk_pipeline_cache_save_serialized(void)")
wrapper_end = source.index("void vk_pipeline_cache_save(void)", wrapper_start)
wrapper = source[wrapper_start:wrapper_end]

checks = {
    "bounded cache-growth retries": "attempt < 3" in fn,
    "boolean implementation has no void returns": "return;" not in fn,
    "oversize cache reports failure": "capacity > VK_BACKEND_PIPELINE_CACHE_MAX" in fn and
        "return false;" in fn,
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
            r"#ifdef __ANDROID__\\s+vk_pipeline_cache_host_lock\\(\\);\\s+#endif\\s+"
            r"(?:VkResult\\s+\\w+\\s*=\\s*)?vkCreate(?:Graphics|Compute)Pipelines"
            r"\\(g_vk\\.dev,\\s*g_vk\\.pcache,[^;]*;\\s+#ifdef __ANDROID__\\s+"
            r"vk_pipeline_cache_host_unlock\\(\\);\\s+#endif",
            (root / "runtime/nvn/vulkan/exec.c").read_text(), re.S)) == 5,
    "cache host-lock API is declared only for Android":
        "#ifdef __ANDROID__\\nvoid vk_pipeline_cache_host_lock(void);\\nvoid vk_pipeline_cache_host_unlock(void);\\n#endif" in
        (root / "runtime/nvn/vulkan/vk.h").read_text(),
    "cache host-lock API uses the same mutex as snapshots":
        "void vk_pipeline_cache_host_lock(void) { pthread_mutex_lock(&g_pcache_save_lock); }" in source and
        "void vk_pipeline_cache_host_unlock(void) { pthread_mutex_unlock(&g_pcache_save_lock); }" in source,
    "autosaver size query uses the same lock": "if (!vk_pipeline_cache_size_serialized(&sz)) return;" in source and
        "static bool vk_pipeline_cache_size_serialized(size_t *size)" in source,
    "cache size query is serialized": source.count("void vk_pipeline_cache_save(void)") == 1 and
        "pthread_mutex_lock(&g_pcache_save_lock)" in source[
            source.index("static bool vk_pipeline_cache_size_serialized(size_t *size)"):
            source.index("static bool vk_pipeline_cache_save_serialized(void)")],
    "pipeline-cache lock is released before disk I/O":
        fn.index("pthread_mutex_unlock(&g_pcache_save_lock);\\n\\n    if (!got_data") < fn.index('fopen(tmp, "wb")'),
    "disk writer uses a distinct mutex":
        "static pthread_mutex_t g_pcache_file_lock = PTHREAD_MUTEX_INITIALIZER;" in source and
        "pthread_mutex_lock(&g_pcache_file_lock)" in wrapper,
    "autosaver only advances its saved watermark after a committed snapshot":
        "if (!vk_pipeline_cache_save_serialized()) return;\n    pcs_saved = sz;" in source,
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} pipeline-cache snapshot checks passed")
