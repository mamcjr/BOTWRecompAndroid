#!/usr/bin/env python3
"""Regression checks for avoiding redundant Android virtual gamepad updates."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/hle/input.c").read_text(encoding="utf-8")

key_start = source.index("bool input_raw_pad_key(")
key_end = source.index("\n//", key_start)
key_body = source[key_start:key_end]
axis_start = source.index("void input_raw_pad_axes(")
axis_end = source.index("\n}", axis_start)
axis_body = source[axis_start:axis_end]

checks = {
    "button updates compare the next bitset before applying": "if (next != p->keys)" in key_body,
    "trigger updates compare the stored state before applying": "p->trig_key[trig] != down" in key_body,
    "button and trigger paths apply only after a change": key_body.count("raw_apply(p);") == 2,
    "axis snapshot compares values before virtual pad updates": "if (p->axis[a] != axes[a]) changed = true;" in axis_body,
    "hat state participates in change detection": "bool changed = p->hat != hat;" in axis_body,
    "axis path applies only when any state changed": "if (changed) raw_apply(p);" in axis_body and axis_body.count("raw_apply(p);") == 1,
    "raw input lock still covers state and virtual pad updates": axis_body.index("pthread_mutex_lock(&raw_lock)") < axis_body.index("raw_apply(p);") < axis_body.index("pthread_mutex_unlock(&raw_lock)"),
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{sum(checks.values())}/{len(checks)} source assertions passed")
raise SystemExit(not all(checks.values()))
