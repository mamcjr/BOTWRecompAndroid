#!/usr/bin/env python3
"""Validate the Android Arabic launcher translation table against the English keys."""
import json
import re
from pathlib import Path

PAIR = re.compile(r'\{"((?:\\\\.|[^"\\\\])*)",\s*"((?:\\\\.|[^"\\\\])*)"\},', re.S)
PLACEHOLDER = re.compile(r'%(?:\d+\$)?[-+#0 \'\d]*(?:\.\d+)?[hljztL]*[diuoxXfFeEgGaAcspn%]')

def pairs(path):
    raw = path.read_text(encoding="utf-8")
    return [(json.loads('"' + a + '"'), json.loads('"' + b + '"')) for a, b in PAIR.findall(raw)]

root = Path(__file__).resolve().parents[1]
english_keys = {key for key, _ in pairs(root / "runtime/ui/i18n_es.inc")}
arabic = pairs(root / "runtime/ui/i18n_ar.inc")
keys = [key for key, _ in arabic]
assert len(keys) == len(set(keys)), "duplicate Arabic translation keys"
missing = sorted(set(keys) - english_keys)
assert not missing, "Arabic keys absent from the English source table: " + repr(missing)

bad = []
for key, value in arabic:
    if sorted(PLACEHOLDER.findall(key)) != sorted(PLACEHOLDER.findall(value)):
        bad.append(key)
assert not bad, "printf placeholder mismatch: " + repr(bad)

assert any("\u0627" <= ch <= "\u064a" for _, value in arabic for ch in value), "Arabic text missing"
print(f"Arabic launcher translations: {len(arabic)} entries; keys and format placeholders valid.")
