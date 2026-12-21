#!/usr/bin/env python3
"""Source assertions for concurrent, bounded Vulkan texture diagnostic dumps."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.index("static pthread_once_t dump_tex_once")
end = source.index("static uint64_t full_hash_budget", start)
config = source[start:end]
upload_start = source.index("pthread_once(&dump_tex_once, dump_tex_init)")
upload_end = source.index("if (b->tp > 0 && layer == 0)", upload_start)
upload = source[upload_start:upload_end]
checks = {
    "dump configuration is initialized once": "PTHREAD_ONCE_INIT" in config and "pthread_once(&dump_tex_once, dump_tex_init)" in upload,
    "dimensions use checked strtol": config.count("strtol(") == 3 and config.count("errno == ERANGE") == 3,
    "dimensions are positive and fit int": config.count("w <= 0 || w > INT_MAX") == 1 and "h <= 0 || h > INT_MAX" in config and "d <= 0 || d > INT_MAX" in config,
    "shape separators are validated": config.count("*end != 'x'") == 2 and "*end != ','" in config,
    "prefix is bounded and nonempty": "n >= sizeof dump_tex_prefix" in config and "if (!n" in config,
    "dump slot reservation is mutex protected": "pthread_mutex_lock(&dump_tex_lock)" in upload and "pthread_mutex_unlock(&dump_tex_lock)" in upload,
    "dump count is capped at eight": "if (dump_tex_count < 8) dump_index = dump_tex_count++" in upload,
    "file writes occur after releasing reservation lock": upload.index("pthread_mutex_unlock(&dump_tex_lock)") < upload.index('fopen(p, "wb")'),
    "old unsynchronized local dump counters are absent": "static int dw = -1, dh, dd, ndump" not in source,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
