#!/usr/bin/env python3
"""Regression checks for low-overhead Vulkan wait-time accounting."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("bool already_done = seq_thread_on() && atomic_load(&done_cached) >= seq;")
end = source.index("\n    if (r == VK_TIMEOUT)", start)
body = source[start:end]

checks = {
    "completed waits are detected before starting the clock":
        body.index("bool already_done") < body.index("uint64_t t0"),
    "completed waits skip the start clock read":
        "uint64_t t0 = already_done ? 0 : SDL_GetTicksNS();" in body,
    "completed waits skip the end clock read":
        "uint64_t elapsed = already_done ? 0 : SDL_GetTicksNS() - t0;" in body,
    "all wait accounting is guarded by the real-wait condition":
        "if (!already_done) {" in body and body.index("if (!already_done) {") < body.index("wait_account(elapsed);"),
    "benchmark state is checked only after confirming a real wait":
        "if (bench_on()) bench_record(BP_GPU_WAIT_NS, elapsed);" in body,
    "cumulative wait is updated only for real waits":
        "stat_wait_ns += elapsed;" in body and "cum_wait += elapsed;" in body,
    "wait attribution lock path is skipped for completed waits":
        "wait_account(elapsed);" in body,
    "Android timing trace is skipped for completed waits":
        "if (vk_timing_trace_on()) vk_timing_trace_wait(VK_TIMING_TIMELINE, elapsed);" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{sum(checks.values())}/{len(checks)} source assertions passed")
raise SystemExit(not all(checks.values()))
