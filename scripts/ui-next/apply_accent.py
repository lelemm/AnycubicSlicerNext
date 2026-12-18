#!/usr/bin/env python3
"""Replace OrcaSlicer's teal accent with the blue accent of our web pages, in one source tree.
usage: python3 scripts/ui-next/apply_accent.py <repository root> [--dry-run]
Idempotent. Run again after every upstream merge (new upstream code brings new teal literals).
Icons (SVG) are NOT edited: BitmapCache recolours them at load time (see the accent block there), so that
upstream's 500 icons stay untouched and merge cleanly.
Our web pages define the accent in CSS: --brand #0B6BFF (light) / #4C94FF (dark), hover #0957D6 / #2F7BF5,
soft #E8F1FF / #152B4F."""
import os, re, sys

tree = os.path.abspath(sys.argv[1]); dry = "--dry-run" in sys.argv
HEX = [  # Orca (light, or the dark-mode value in the colour maps)   -> ours
    ("009688", "0B6BFF"), ("009687", "0B6BFF"),          # accent
    ("26A69A", "0957D6"),                                 # accent hover (light)
    ("00675B", "4C94FF"),                                 # dark-mode accent
    ("008172", "2F7BF5"),                                 # dark-mode hover
    ("4DB6AC", "4C94FF"),                                 # lighter teal used as dark accent in our own code
    ("52C7B8", "7FB0FF"),                                 # light accent tint
    ("BFE1DE", "C2DAFF"), ("223C3C", "1B355C"),          # accent at 25 % (light / dark)
    ("E5F0EE", "E8F1FF"), ("283232", "232C3B"),          # accent at 10 % (light / dark)
]
RGB = [  # integer and float RGB forms
    (r"\b0, ?150, ?136\b", "11, 107, 255"), (r"\b0, ?156, ?136\b", "11, 107, 255"),
    (r"\b0, ?137, ?123\b", "9, 87, 214"),  (r"\b38, ?166, ?154\b", "9, 87, 214"),
]
FLOAT = [  # "0.0f, 150.f / 255.0f, 136.0f / 255" and friends: rewrite the three channels
    (r"0\.0?f?(\s*/\s*255\.?\d*f?)?\s*,\s*150\.?0?f?\s*/\s*255\.?0?f?\s*,\s*136\.?0?f?\s*/\s*255\.?0?f?",
     "11.f / 255.f, 107.f / 255.f, 255.f / 255.f"),
    (r"0\.f?\s*,\s*156\s*/\s*255\.f\s*,\s*136\s*/\s*255\.f", "11.f / 255.f, 107.f / 255.f, 255.f / 255.f"),
    (r"0\.f\s*,\s*103\s*/\s*255\.f\s*,\s*91\s*/\s*255\.f", "76.f / 255.f, 148.f / 255.f, 255.f / 255.f"),
    (r"38\s*/\s*255\.f\s*,\s*166\s*/\s*255\.f\s*,\s*154\s*/\s*255\.f", "9.f / 255.f, 87.f / 255.f, 214.f / 255.f"),
    (r"\b0\.00?f\s*,\s*0\.59f\s*,\s*0\.53f", "0.04f, 0.42f, 1.00f"),                       # ImVec4(0.00f, 0.59f, 0.53f, …)
    (r"\b0\.0f\s*,\s*0\.66f\s*,\s*0\.60f", "0.04f, 0.34f, 0.84f"),                          # hover
    (r"\b0\s*/\s*255\.0\s*,\s*150\s*/\s*255\.0\s*,\s*136\s*/\s*255\.0", "11 / 255.0, 107 / 255.0, 255 / 255.0"),
]
SKIP_FILES = {"src/slic3r/GUI/BitmapCache.cpp"}   # its keys must keep matching the teal inside the SVG files
SKIP_DIRS = ("resources/web/homepage", "resources/web/workbench", "resources/web/guide/swiper")

def targets():
    for base, exts in (("src/slic3r", (".cpp", ".hpp", ".h")), ("src/libslic3r", ("Color.hpp", "Color.cpp")),
                       ("resources/web", (".css", ".html", ".js"))):
        for root, _, files in os.walk(os.path.join(tree, base)):
            rel_root = os.path.relpath(root, tree)
            if rel_root.startswith(SKIP_DIRS): continue
            for f in files:
                if not f.endswith(exts) or f.endswith((".min.js", ".test.js")): continue
                p = os.path.join(root, f)
                if os.path.relpath(p, tree) in SKIP_FILES: continue
                yield p

changed = 0
for p in targets():
    try: s = open(p, encoding="utf-8").read()
    except UnicodeDecodeError: continue
    o = s
    for a, b in HEX:
        s = re.sub("#" + a, "#" + b, s, flags=re.I)
        s = re.sub(r"0x" + a + r"\b", "0x" + b, s, flags=re.I)
    if p.endswith((".cpp", ".hpp", ".h")):
        for a, b in RGB: s = re.sub(a, b, s)
        for a, b in FLOAT: s = re.sub(a, b, s)
    else:
        s = re.sub(r"rgba?\(\s*0\s*,\s*150\s*,\s*136", lambda m: m.group(0).split("(")[0] + "(11, 107, 255", s)
    if s != o:
        changed += 1
        print("changed", os.path.relpath(p, tree))
        if not dry: open(p, "w", encoding="utf-8").write(s)
print(changed, "files", "(dry run)" if dry else "")
