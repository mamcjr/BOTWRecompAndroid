#!/usr/bin/env python3
"""Source-level checks for menu input queue coalescing."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/ui/menu.mm").read_text(encoding="utf-8")
start = source.index("static void push(const QEvent &e)")
end = source.index("\nbool menu_is_open", start)
push = source[start:end]

checks = {
    "queue lock protects coalescing and insertion": push.index("pthread_mutex_lock(&q_lock)") < push.index("q_events.back()") < push.index("q_events.push_back(e)") < push.index("pthread_mutex_unlock(&q_lock)"),
    "only adjacent mouse positions are coalesced": "e.kind == QEvent::MOUSE_POS && last.kind == QEvent::MOUSE_POS" in push,
    "mouse source type must match": "last.touch == e.touch" in push,
    "latest mouse position replaces stale sample": "last = e;" in push,
    "only same-key adjacent analog samples are coalesced": "e.kind == QEvent::ANALOG && last.kind == QEvent::ANALOG && last.key == e.key" in push,
    "wheel deltas are accumulated": "last.x += e.x;" in push and "last.y += e.y;" in push,
    "coalescing does not scan across intervening events": "QEvent &last = q_events.back();" in push,
    "non-coalesced events retain normal queue insertion": "q_events.push_back(e);" in push,
    "all coalescing paths release the mutex": push.count("pthread_mutex_unlock(&q_lock);") == 4,
    "drain still processes events in queue order": "for (const QEvent &q : ev)" in source,
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} source checks passed")
