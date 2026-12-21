#!/usr/bin/env python3
"""Regression checks for low-overhead Vulkan wait-time accounting."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
start = source.index("bool already_done = seq_thread_on() && atomic_load(&done_cached) >= seq;")
end = source.index("\n#ifdef __ANDROID__\n    if (vk_timing_trace_on())", start)
body = source[start:end]

checks = {
    "completed waits are detected before starting the clock":
        body.index("bool already_done") < body.index("uint64_t t0"),
    "completed waits skip the start clock read":
        "uint64_t t0 = already_done ? 0 : SDL_GetTicksNS();" in body,
    "completed waits skip the end clock read":
        "uint64_t elapsed = already_done ? 0 : SDL_GetTicksNS() - t0;" in body,
    "benchmark receives the shared elapsed sample": "bench_record(BP_GPU_WAIT_NS, elapsed)" in body,
    "cumulative wait uses the shared elapsed sample": "cum_wait += elapsed;" in body,
    "wait attribution uses the shared elapsed sample": "wait_account(elapsed);" in body,
    "no extra clock reads occur in accounting":
        body.count("SDL_GetTicksNS()") == 2,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{sum(checks.values())}/{len(checks)} source assertions passed")
raise SystemExit(not all(checks.values()))
