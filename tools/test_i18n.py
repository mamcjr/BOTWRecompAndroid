#!/usr/bin/env python3
"""The menus' translations are complete: python3 tools/test_i18n.py

runtime/ui/i18n_<lang>.inc: a menu text the code uses that is in one language's table, or that the code passes to tr()
or as a row's name, description or button, must be in every table (#892: 150 texts of the new menus were only in the
Portuguese and Indonesian ones). Also: no text twice in a table, and the same printf formats as the English.
res/values-<lang>/strings.xml: every string of res/values.
"""
import glob
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
UI = os.path.join(ROOT, "runtime", "ui")
APP = os.path.join(ROOT, "android", "botwrecompandroid", "app", "src", "main")
STR = r'"(?:[^"\\\n]|\\.)*"'
LITS = rf"{STR}(?:\s*{STR})*"  # adjacent literals are one
FORMAT = r"%(?:\d+\$)?[-+0#]*\d*(?:\.\d+)?(?:ll|l|h|z)?[a-zA-Z%]"
# The same in every language, and the desktop's own buttons (the app shows none of them)
SAME = {"amiibo", "GPU", "Lossless.dll", "1% Low"}
DESKTOP = {"Fullscreen", "Show in Finder", "Show in Explorer", "Open folder"}


def formats(s):  # (in their order; a %% may go anywhere)
    f = re.findall(FORMAT, s)
    return [x for x in f if x != "%%"], f.count("%%")


def read(path):
    return open(path, encoding="utf-8").read()


def text(lits):
    return "".join(s[1:-1] for s in re.findall(STR, lits))


def uncomment(src):
    keep = lambda m: m.group(0) if m.group(0)[0] in "\"'" else re.sub(r"[^\n]", " ", m.group(0))
    return re.sub(rf"{STR}|'(?:[^'\\\n]|\\.)+'|//[^\n]*|/\*.*?\*/", keep, src, flags=re.S)


def code_texts():
    """(every literal of the code, the ones given straight to tr() or to an option row)"""
    used, shown = set(), set()
    files = [f for e in ("c", "h", "m", "mm", "inc") for f in glob.glob(os.path.join(ROOT, "runtime", "**", "*." + e), recursive=True)]
    for f in files:
        if os.path.basename(f).startswith("i18n_"):
            continue
        src = uncomment(read(f))
        used.update(text(m) for m in re.findall(LITS, src))
        if os.path.dirname(f) == UI:
            shown.update(text(m) for m in re.findall(rf"\btr\(\s*({LITS})\s*\)", src))
            shown.update(text(m) for m in re.findall(rf"\b(?:opt_(?:page|section|toggle|choice|slider|int|button|action|info|text|empty)|"
                                                     rf"ui::(?:button|notice|toast|modal_title|modal_body))\(\s*({LITS})\s*[,)]", src))
    for f in glob.glob(os.path.join(APP, "java", "**", "*.java"), recursive=True):  # ("0|<why>": a failure's reason, by tr())
        for m in re.findall(rf"{STR}(?:\s*\+\s*{STR})*", uncomment(read(f))):
            used.add(re.sub(r"^\d\|", "", text(m)))
    used |= {re.sub(r"^\d\|", "", t) for t in used}
    used.update(line.split("|")[-1].strip() for line in read(os.path.join(ROOT, "assets", "benchmark", "scenes.txt")).splitlines())
    return used, {t for t in shown if re.search(r"[A-Za-z]{2}", t)} - SAME - DESKTOP


def main():
    bad = []
    tables = {}
    for f in sorted(glob.glob(os.path.join(UI, "i18n_*.inc"))):
        lang, rows = os.path.basename(f)[5:-4], {}
        for en, there in re.findall(rf"\{{\s*({LITS})\s*,\s*({LITS})\s*\}}", uncomment(read(f))):
            en, there = text(en), text(there)
            if en in rows:
                bad.append(f"{lang}: twice in the table: {en!r}")
            if formats(en) != formats(there):
                bad.append(f"{lang}: formats differ: {en!r} -> {there!r}")
            rows[en] = there
        tables[lang] = rows
    used, shown = code_texts()
    need = shown | {en for rows in tables.values() for en in rows if en in used}
    for lang, rows in tables.items():
        bad += [f"{lang}: not translated: {en!r}" for en in sorted(need - set(rows))]
    names = lambda f: dict(re.findall(r'<string name="([^"]+)"[^>]*>(.*?)</string>', read(f), re.S))
    base = names(os.path.join(APP, "res", "values", "strings.xml"))
    for f in sorted(glob.glob(os.path.join(APP, "res", "values-*", "strings.xml"))):
        lang, rows = os.path.basename(os.path.dirname(f)), names(f)
        for k, en in base.items():
            if k not in rows:
                bad.append(f"{lang}: not translated: {k}")
            elif formats(en) != formats(rows[k]):
                bad.append(f"{lang}: formats differ: {k}")
    print("\n".join(bad) if bad else f"test_i18n: {len(need)} texts in {len(tables)} languages, all there")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
