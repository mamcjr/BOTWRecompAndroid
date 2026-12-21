#!/usr/bin/env python3
"""Regression checks for avoiding redundant keyboard input recomputation."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/hle/input.c").read_text(encoding="utf-8")
start = source.index("case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:")
end = source.index("\n        break;", start)
body = source[start:end]

checks = {
    "key state is compared before it is written": body.index("keys_down[e->key.scancode] != down") < body.index("keys_down[e->key.scancode] = down"),
    "keyboard recomputation only occurs after a state transition": body.index("keys_down[e->key.scancode] != down") < body.index("recompute_keyboard();"),
    "scancode bounds remain checked": "e->key.scancode < SDL_SCANCODE_COUNT" in body,
    "F9 debug-frame request remains on non-repeat key-down": "e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F9 && !e->key.repeat" in body,
}
for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
print(f"{sum(checks.values())}/{len(checks)} source assertions passed")
raise SystemExit(not all(checks.values()))
