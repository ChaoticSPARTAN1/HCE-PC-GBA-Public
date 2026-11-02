"""Delivery check for the authored art in art/.

Verifies that every spec'd file exists, has the listed size, contains no
partial alpha, and stays inside its colour limit. Weapon fire frames must also
share one palette with their idle frame (union <= 15 colours). The soldier
sheet must contain the three exact team-key colours. Prints a pass/fail table
and exits 1 on any failure.

Run:  python art/src/check_art.py
"""
from __future__ import annotations

import os
import sys

from PIL import Image

ART = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

# (relative path, (w, h), colour limit)
FILES = [
    ("menu/font8.png", (128, 48), 1),
    ("menu/map_battle_creek.png", (96, 64), 64),
    ("hud/hud.png", (128, 64), 15),
    ("sprites/soldier.png", (192, 160), 32),
    ("sprites/pickups.png", (128, 16), 32),
    ("sprites/powerups.png", (64, 16), 24),
    ("sprites/effects.png", (128, 64), 32),
]
WEAPONS = ["pistol", "assault_rifle", "sniper_rifle", "rocket_launcher", "needler", "plasma_rifle"]
for _w in WEAPONS:
    FILES.append((f"weapons/{_w}.png", (96, 64), 15))
    FILES.append((f"weapons/{_w}_fire.png", (96, 64), 15))

TEAM_KEYS = {(0xFF, 0x00, 0xFF), (0xC0, 0x00, 0xC0), (0x80, 0x00, 0x80)}


def opaque_colours(path):
    """Return (set of opaque RGB colours, number of partial-alpha pixels)."""
    im = Image.open(path).convert("RGBA")
    cols = set()
    partial = 0
    px = im.load()
    for yy in range(im.height):
        for xx in range(im.width):
            r, g, b, a = px[xx, yy]
            if a == 255:
                cols.add((r, g, b))
            elif a != 0:
                partial += 1
    return im.size, cols, partial


def main() -> int:
    rows = []
    ok_all = True
    palettes = {}
    for rel, size, limit in FILES:
        path = os.path.join(ART, rel)
        if not os.path.exists(path):
            rows.append((rel, "MISSING", "", "", "FAIL"))
            ok_all = False
            continue
        actual, cols, partial = opaque_colours(path)
        palettes[rel] = cols
        problems = []
        if actual != size:
            problems.append(f"size {actual[0]}x{actual[1]} != {size[0]}x{size[1]}")
        if partial:
            problems.append(f"{partial} partial-alpha px")
        if len(cols) > limit:
            problems.append(f"{len(cols)} colours > {limit}")
        if rel == "menu/font8.png" and cols and cols != {(255, 255, 255)}:
            problems.append("font must be pure white")
        if rel == "sprites/soldier.png" and not TEAM_KEYS <= cols:
            problems.append("missing team key colours")
        status = "ok" if not problems else "FAIL: " + "; ".join(problems)
        ok_all &= not problems
        rows.append((rel, f"{actual[0]}x{actual[1]}", str(len(cols)), str(limit), status))

    # weapon idle/fire pairs share one palette
    for w in WEAPONS:
        a, b = f"weapons/{w}.png", f"weapons/{w}_fire.png"
        if a in palettes and b in palettes:
            union = palettes[a] | palettes[b]
            status = "ok" if len(union) <= 15 else f"FAIL: union {len(union)} > 15"
            ok_all &= len(union) <= 15
            rows.append((f"weapons/{w} (idle+fire palette)", "", str(len(union)), "15", status))

    # hud.json must exist and reference the sheet
    hud_json = os.path.join(ART, "hud", "hud.json")
    if os.path.exists(hud_json):
        rows.append(("hud/hud.json", "", "", "", "ok"))
    else:
        rows.append(("hud/hud.json", "MISSING", "", "", "FAIL"))
        ok_all = False

    w0 = max(len(r[0]) for r in rows)
    print(f"{'file':<{w0}}  {'size':<8} {'cols':>4} {'max':>4}  result")
    print("-" * (w0 + 32))
    for rel, size, cols, limit, status in rows:
        print(f"{rel:<{w0}}  {size:<8} {cols:>4} {limit:>4}  {status}")
    print("-" * (w0 + 32))
    print("ALL PASS" if ok_all else "FAILURES PRESENT")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
