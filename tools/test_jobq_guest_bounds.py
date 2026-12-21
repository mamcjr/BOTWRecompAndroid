#!/usr/bin/env python3
"""Source-level regression checks for game job-queue wait safety."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/hle/jobq.c").read_text(encoding="utf-8")

checks = {
    "job queue mode uses checked strtol":
        "long value = strtol(e, &end, 10);" in source,
    "job queue mode rejects conversion overflow":
        "errno == ERANGE" in source,
    "job queue mode rejects trailing characters":
        "end == e || *end" in source,
    "job queue mode is restricted to documented values":
        "value < 0 || value > 3" in source,
    "invalid job queue mode falls back to default mode one":
        "invalid LARECOMP_JOBQ_WAIT (expected 0..3); using 1" in source,
    "queue guest pointer is checked before either field pointer":
        source.index("if (queue < GUEST_LO || queue > GUEST_HI || 0x99 > GUEST_HI - queue) return;")
        < source.index("queue + 0x98")
        and source.index("if (queue < GUEST_LO || queue > GUEST_HI || 0x99 > GUEST_HI - queue) return;")
        < source.index("queue + 0x94"),
    "queue guard covers cursor and flag fields":
        "0x99 > GUEST_HI - queue" in source,
    "guest upper bound is treated as exclusive":
        "queue > GUEST_HI || 0x99 > GUEST_HI - queue" in source,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)

if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
