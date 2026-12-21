#!/usr/bin/env python3
"""Regression checks for low-overhead Vulkan wait-time accounting."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
needle = "uint64_t elapsed = SDL_GetTicksNS() - t0;"
start = source.index(needle)
end = source.index("\n}", start)
body = source[start:end]

checks = {
    "wait path samples the host clock once": body.count("SDL_GetTicksNS()") == 1,
    "benchmark receives the shared elapsed sample": "bench_record(BP_GPU_WAIT_NS, elapsed)" in body,
    "cumulative wait uses the shared elapsed sample": "cum_wait += elapsed;" in body,
    "wait attribution uses the shared elapsed sample": "wait_account(elapsed);" in body,
    "Android timing trace uses the shared elapsed sample": "vk_timing_trace_wait(VK_TIMING_TIMELINE, elapsed);" in body,
    "no second clock read is hidden in accounting": "SDL_GetTicksNS() -" not in body.replace(needle, ""),
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{sum(checks.values())}/{len(checks)} source assertions passed")
raise SystemExit(not all(checks.values()))
