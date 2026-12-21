#!/usr/bin/env python3
"""Source assertions for shared Vulkan executor option caches and trace ring."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
def section(start, end):
    a = source.index(start)
    return source[a:source.index(end, a)]

helpers = section("static int env_present_cached", "// Parse numeric environment overrides")
device_trace = section("static char dl_ring[64][128];", "#ifdef __ANDROID__")
cq = section("static void cq_resolve(int i)", "void cq_resolve_done")
submit = section("uint64_t renderer_fence_seq(void)", "VkDescriptorSet vk_alloc_set")
state = section("static _Atomic int ss_on", "// ---- write-backs:")
writeback = section("static bool wb_on(void)", "static bool wb_eligible")
adpf = section("static double budget30;", "plat_frame_work_gpu(")
checks = {
    "presence cache uses acquire/release atomics": "atomic_load_explicit(cache, memory_order_acquire)" in helpers and "memory_order_acq_rel" in helpers,
    "GPU idle and counter logging caches are atomic": "static _Atomic int keep_idle" in cq and "static _Atomic int log" in cq and "env_present_cached" in cq,
    "device-loss trace preserves numeric levels": "static _Atomic int dl_on" in device_trace and "env_int_cached(&dl_on" in device_trace,
    "device-loss trace ring is mutex protected": "static pthread_mutex_t dl_lock" in device_trace and "pthread_mutex_lock(&dl_lock)" in device_trace and "pthread_mutex_unlock(&dl_lock)" in device_trace,
    "device-loss dump snapshots under lock": "char snapshot[64][128]" in device_trace and "memcpy(snapshot[i]" in device_trace,
    "timeline policy cache is atomic with default enabled": "static _Atomic int no_tl" in source and 'env_bool_cached(&no_tl, "LARECOMP_SEQ_NO_TIMELINE", 1)' in source,
    "fence and sync logging caches are atomic": "static _Atomic int fence_present" in submit and "static _Atomic int log" in submit and "env_present_cached" in submit,
    "state-filter option is initialized atomically": "static _Atomic int ss_on" in state and "env_bool_cached(&ss_on, " in state,
    "state-filter draw paths do not read an uninitialized cache": "if (ss_on &&" not in source and "ss_enabled()" in source,
    "write-back policy cache is atomic": "static _Atomic int on" in writeback and "env_present_cached(&on, " in writeback,
    "ADPF frame-budget override uses checked parsing": "strtod(e, &end)" in adpf and "errno != ERANGE" in adpf,
    "ADPF frame-budget override rejects invalid or unbounded values": "parsed >= 0.0 && parsed <= 1000.0" in adpf and "using the default frame budget" in adpf,
    "ADPF frame-budget default and atomic publication remain": "budget30 = 0;" in adpf and "atomic_store_explicit(&budget30_state, 2, memory_order_release)" in adpf,
}
failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{len(checks) - len(failed)}/{len(checks)} source assertions passed")
raise SystemExit(bool(failed))
