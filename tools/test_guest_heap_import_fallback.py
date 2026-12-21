#!/usr/bin/env python3
"""Source regression checks for the optional Vulkan guest-heap host import."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")

import_start = source.index("static bool gmem_import(uint64_t size)")
import_end = source.index("\nstatic uint64_t gmem_tried", import_start)
import_body = source[import_start:import_end]

info_start = source.index("static VkDescriptorBufferInfo gmem_info(void)")
info_end = source.index("\n// Compute dispatches that use global memory", info_start)
info_body = source[info_start:info_end]

heap_start = source.index("bool vk_heap_place(uint64_t size)")
heap_end = source.index("\\n#undef NOT_PLACED", heap_start)
heap_body = source[heap_start:heap_end]

bind_check = "if (vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS)"
bind_start = import_body.index(bind_check)
bind_end = import_body.index("\n    }", bind_start) + len("\n    }")
bind_failure = import_body[bind_start:bind_end]

checks = {
    "buffer bind failure is checked":
        bind_check in import_body,
    "failed bind destroys only the temporary buffer":
        "vkDestroyBuffer(g_vk.dev, buf, NULL);" in bind_failure,
    "failed bind frees the temporary allocation":
        "vkFreeMemory(g_vk.dev, mem, NULL);" in bind_failure,
    "failed bind returns without publishing the import":
        "return false;" in bind_failure
        and import_body.index("gmem_buf = buf;") > bind_end,
    "successful import publishes buffer and memory together":
        import_body.index("gmem_buf = buf;") < import_body.index("gmem_mem = mem;"),
    "failed optional import disables repeat attempts":
        "if (!off && want > gmem_size && !gmem_import(want))" in info_body
        and "off = 1;" in info_body,
    "unavailable import uses the existing zero-buffer fallback":
        "static uint32_t zero[1024];" in info_body
        and "vk_transient_copy(zero, sizeof zero, 256)" in info_body,
    "guest heap alignment rounding rejects uint64 overflow before addition":
        "size > UINT64_MAX - (align - 1)" in heap_body
        and heap_body.index("size > UINT64_MAX - (align - 1)") < heap_body.index("size = (size + align - 1)"),
    "alignment overflow diagnostic uses a real newline escape":
        'requested size overflows alignment (%llu / %llu)\\\\n' not in heap_body
        and 'requested size overflows alignment (%llu / %llu)\\n' in heap_body,
}

failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
