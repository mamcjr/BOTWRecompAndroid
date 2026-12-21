#!/usr/bin/env python3
"""Source-level regression checks for pipeline-prewarm background flush lifetime."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/pipeline_prewarm.inc").read_text()
storage_start = source.index("static bool prewarm_ensure_storage(void)")
storage_end = source.index("\nstatic void prewarm_clear_records", storage_start)
storage = source[storage_start:storage_end]
flush_start = source.index("void vk_prewarm_flush_now(void)")
flush_end = source.index("\n// The render owner.", flush_start)
flush = source[flush_start:flush_end]

checks = {
    "replacement allocation happens before taking the save lock": storage.index("PwRecord *next = calloc(cap, sizeof *next);") < storage.index("pthread_mutex_lock(&pw_save_lock);"),
    "replacement is abandoned safely when allocation fails": "if (!next) return false;" in storage,
    "old records are copied while the save lock is held": storage.index("pthread_mutex_lock(&pw_save_lock);") < storage.index("memcpy(next, pw_records") < storage.index("pthread_mutex_unlock(&pw_save_lock);"),
    "old allocation is released only after publishing replacement under lock": storage.index("pw_records = next;") < storage.index("free(old);") < storage.index("pthread_mutex_unlock(&pw_save_lock);"),
    "background flush locks before reading the shared pointer": flush.index("pthread_mutex_lock(&pw_save_lock);") < flush.index("if (!pw_records"),
    "empty or already-saved flush unlocks before returning": "pthread_mutex_unlock(&pw_save_lock);\n        return;" in flush,
    "background file write remains inside the lock": flush.index("pthread_mutex_lock(&pw_save_lock);") < flush.index("pw_write_file(pw_records, n)") < flush.rindex("pthread_mutex_unlock(&pw_save_lock);"),
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} pipeline prewarm lifetime source checks passed")
