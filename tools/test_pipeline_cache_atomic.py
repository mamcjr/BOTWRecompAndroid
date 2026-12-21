#!/usr/bin/env python3
"""Static regression checks for failure-safe Vulkan pipeline-cache replacement."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "runtime/nvn/vulkan/device.c").read_text()
start = source.index("void vk_pipeline_cache_save(void)")
end = source.index("// ================================================================== swapchain", start)
fn = source[start:end]

checks = {
    "flush before close": fn.index("fflush(f)") < fn.index("fclose(f)"),
    "close failure prevents commit": "if (fclose(f) != 0) ok = false;" in fn,
    "write failure prevents commit": "bool ok = fwrite(data, 1, sz, f) == sz;" in fn,
    "atomic same-directory replacement": "ok && rename(tmp, PCACHE_FILE) == 0" in fn,
    "old cache is not unlinked before replacement": fn.index("rename(tmp, PCACHE_FILE)") < fn.index('remove("cache/vk_pipelines.bin")'),
    "temporary file removed after failed commit": "remove(tmp);" in fn,
    "failure is reported": "[vk-cache] save skipped: could not commit cache snapshot\\n" in fn,
    "cache growth retries are bounded": "attempt < 3" in fn,
    "incomplete snapshot refreshes required size": "result != VK_INCOMPLETE" in fn and
        "vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &required, NULL)" in fn,
    "retry allocation remains under cache limit": "required > VK_BACKEND_PIPELINE_CACHE_MAX" in fn and
        "capacity = VK_BACKEND_PIPELINE_CACHE_MAX" in fn,
    "failed snapshot never reaches file creation": fn.index("if (!got_data || !sz || sz > capacity)") < fn.index('fopen(tmp, "wb")'),
    "allocation failure frees prior buffer": "if (!next) {\\n            free(data);" in fn,
}
for label, passed in checks.items():
    if not passed:
        raise SystemExit(f"FAIL: {label}")
print(f"{len(checks)} pipeline-cache atomic-save checks passed")
