#!/usr/bin/env python3
"""Source-level checks for safe parsing of Vulkan memory tuning overrides."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/exec.c").read_text()
start = source.index("static bool env_u64(")
end = source.index("#define CBWIN_SPAN_TYPE", start)
parser = source[start:end]
warm_start = source.index("static uint32_t warm_mem_floor_mb(void)")
warm_end = source.index("static bool warm_lane_busy(void)", warm_start)
warm = source[warm_start:warm_end]
vc_start = source.index("static uint64_t vc_budget(void)")
vc_end = source.index("#define VC_BUDGET", vc_start)
vc = source[vc_start:vc_end]

checks = {
    "uses checked unsigned conversion": "strtoull(e, &end, 10)" in parser,
    "rejects signed input": "*e == '-' || *e == '+'" in parser,
    "rejects overflow": "errno == ERANGE" in parser,
    "rejects trailing characters": "if (*end || (!allow_zero && !parsed))" in parser,
    "supports explicit zero only when requested": "(!allow_zero && !parsed)" in parser,
    "warm-memory override has a finite ceiling": "parsed <= 65536u" in warm,
    "compute warmup cap uses checked parser": 'env_u64("LARECOMP_CS_WARM_MAX", &cap_override, true)' in source,
    "compute warmup cap has a finite ceiling": "cap_override <= 1000000u" in source,
    "invalid warm-memory override falls back to default": ": 1280u;" in warm,
    "buffer-cache override is checked": 'env_u64("LARECOMP_VC_BUDGET_MB", &override_mb, false)' in vc,
    "buffer-cache override is capped before shifting": "if (override_mb > 16384u) override_mb = 16384u;" in vc and "b = override_mb << 20;" in vc,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} memory override source checks passed")
