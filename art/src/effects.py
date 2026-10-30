"""sprites/effects.png - 8 columns x 4 rows of 16x16, <=32 colours.

Row 0: explosion, 8 frames (flash -> fireball -> smoke ring).
Row 1: rocket 2 frames, plasma bolt 2 frames, needle 2 frames, bullet impact
       spark 2 frames.
Row 2: frag grenade 2 frames (tumbling), blood/shield spark 4 frames, smoke
       puff 2 frames.
Row 3: spare (a small shield-break ring and a plasma scorch mark for later).
"""
from __future__ import annotations

import math

from pix import Canvas, OUTLINE

WHITE = (255, 255, 240)
YEL = (255, 220, 90)
ORG = (240, 130, 40)
RED = (190, 50, 30)
DRED = (110, 28, 22)
SMOKE = [(40, 40, 46), (80, 80, 88), (130, 130, 138)]
GREY = [(72, 78, 84), (118, 126, 132), (170, 178, 182)]
OLIVE = [(50, 62, 44), (86, 102, 70), (130, 148, 104)]
CYAN = [(30, 90, 200), (60, 200, 220), (190, 250, 255)]
PINK = [(170, 50, 150), (236, 96, 206), (255, 190, 245)]
BLOOD = [(120, 24, 24), (200, 50, 40)]
OUT = OUTLINE


def explosion(f: int) -> Canvas:
    """Frame f in 0..7: a growing fireball that cools to smoke and dissipates."""
    c = Canvas(16, 16)
    cx = cy = 7.5
    if f == 0:
        c.disc(cx, cy, 2.2, WHITE)
        for a in range(0, 360, 45):
            x = cx + math.cos(math.radians(a)) * 4
            y = cy + math.sin(math.radians(a)) * 4
            c.put(int(round(x)), int(round(y)), YEL)
        return c
    r = min(7.5, 3.0 + f * 1.1)
    for y in range(16):
        for x in range(16):
            d = math.hypot(x - cx, y - cy)
            # lumpy edge so the ball isn't a perfect circle
            lump = 0.8 * math.sin(math.atan2(y - cy, x - cx) * 5 + f * 1.7)
            if d > r + lump:
                continue
            t = d / r  # 0 centre .. 1 edge
            if f <= 2:
                col = WHITE if t < 0.35 else YEL if t < 0.7 else ORG
            elif f == 3:
                col = YEL if t < 0.3 else ORG if t < 0.7 else RED
            elif f == 4:
                col = ORG if t < 0.3 else RED if t < 0.65 else DRED
            elif f == 5:
                col = RED if t < 0.3 else DRED if t < 0.6 else SMOKE[0]
            elif f == 6:
                # hollowing ring of smoke
                if t < 0.45:
                    continue
                col = SMOKE[1] if t < 0.8 else SMOKE[0]
            else:
                if t < 0.7 or (x + y) % 2:
                    continue
                col = SMOKE[2] if t > 0.9 else SMOKE[1]
            c.put(x, y, col)
    if f in (1, 2, 3):
        # sparks flying out
        for i in range(6):
            a = i * 60 + f * 23
            L = r + 2 + (i % 2) * 2
            x = int(round(cx + math.cos(math.radians(a)) * L))
            y = int(round(cy + math.sin(math.radians(a)) * L))
            c.put(x, y, YEL if i % 2 else ORG)
    if f == 4:
        c.outline(DRED)
    return c


def rocket(f: int) -> Canvas:
    c = Canvas(16, 16)
    K = {'o': OUT, 'G': GREY[0], 'g': GREY[1], 'h': GREY[2], 'r': RED, 'y': YEL, 'w': WHITE, 'O': ORG}
    rows = [
        "................",
        "................",
        "................",
        "................",
        "................",
        "......ooooooooo.",
        ".....ohhhhhhhgro",
        "....oOyggggggGro",
        "....oOyggggggGro",
        ".....oGGGGGGGGro",
        "......ooooooooo.",
        "................",
        "................",
        "................",
        "................",
        "................",
    ]
    c.sprite(rows, K)
    # exhaust flame, longer on frame 1
    L = 4 if f == 0 else 6
    for i in range(L):
        x = 4 - i
        c.put(x, 7, YEL if i < 2 else ORG)
        c.put(x, 8, YEL if i < 2 else ORG)
        if i < 2:
            c.put(x, 6, ORG)
            c.put(x, 9, ORG)
    c.put(4, 7, WHITE)
    c.put(4, 8, WHITE)
    return c


def plasma_bolt(f: int) -> Canvas:
    c = Canvas(16, 16)
    cx, cy = 8.5 if f == 0 else 7.5, 7.5
    c.ellipse(cx, cy, 5.5, 3.0, CYAN[0])
    c.ellipse(cx + 1, cy, 4.0, 2.0, CYAN[1])
    c.ellipse(cx + 1.5, cy, 2.2, 1.0, CYAN[2])
    # trailing wisps
    for i in range(3):
        c.put(int(cx) - 6 - i, 7 + (i % 2) * (1 if f else -1), CYAN[0 if i else 1])
    return c


def needle(f: int) -> Canvas:
    c = Canvas(16, 16)
    # a pink shard flying right, 10px long, with a bright core line
    c.poly([(2, 7.5), (11, 5.5), (14, 7.5), (11, 9.5)], PINK[1])
    c.line(4, 7, 13, 7, PINK[2])
    c.line(3, 8, 11, 9, PINK[0])
    if f == 1:
        # trail sparkles
        for (x, y) in ((0, 6), (1, 9), (0, 8)):
            c.put(x, y, PINK[2])
    c.outline(PINK[0])
    return c


def spark(f: int) -> Canvas:
    c = Canvas(16, 16)
    cx = cy = 7
    if f == 0:
        c.put(cx, cy, WHITE)
        for (dx, dy) in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            c.put(cx + dx, cy + dy, YEL)
        for (dx, dy) in ((2, -1), (-2, 1), (1, 2), (-1, -2)):
            c.put(cx + dx, cy + dy, ORG)
    else:
        for (dx, dy) in ((3, -2), (-3, 2), (2, 3), (-2, -3), (4, 1), (-4, -1)):
            c.put(cx + dx, cy + dy, YEL if (dx + dy) % 2 else ORG)
        c.put(cx, cy, GREY[2])
        c.put(cx + 1, cy, GREY[1])
    return c


def frag(f: int) -> Canvas:
    c = Canvas(16, 16)
    K = {'o': OUT, 'D': OLIVE[0], 'd': OLIVE[1], 'l': OLIVE[2], 'h': GREY[2], 'G': GREY[0]}
    if f == 0:
        rows = [
            "................",
            "................",
            "................",
            ".......oo.......",
            "......ohGo......",
            ".....oGGGGo.....",
            "....oDdlldDo....",
            "....odlDDlDo....",
            "....odlDDlDo....",
            "....oDdlldDo....",
            ".....oDddDo.....",
            "......oooo......",
            "................",
            "................",
            "................",
            "................",
        ]
    else:
        rows = [
            "................",
            "................",
            "................",
            "................",
            ".....ooooo......",
            "....oDddddoo....",
            "...oDdlDDldGo...",
            "...odlDDDlhGo...",
            "...odlDDDdGo....",
            "...oDddddDo.....",
            "....ooooo.......",
            "................",
            "................",
            "................",
            "................",
            "................",
        ]
    c.sprite(rows, K)
    return c


def shield_spark(f: int) -> Canvas:
    """Shield hit: a cyan hex flicker that expands and fades; frame 3 shows blood
    for an unshielded hit (both read as 'hit confirmed' at world scale)."""
    c = Canvas(16, 16)
    cx = cy = 7.5
    if f < 3:
        r = 3.0 + f * 1.6
        for y in range(16):
            for x in range(16):
                dx, dy = abs(x - cx), abs(y - cy)
                # hexagon-ish distance
                h = max(dx * 0.87 + dy * 0.5, dy)
                if r - 1.6 < h <= r:
                    col = CYAN[2] if f == 0 else CYAN[1] if f == 1 else CYAN[0]
                    if f == 2 and (x + y) % 2:
                        continue
                    c.put(x, y, col)
        if f == 0:
            c.disc(cx, cy, 1.6, WHITE)
    else:
        for (x, y, col) in ((7, 7, BLOOD[1]), (8, 7, BLOOD[1]), (7, 8, BLOOD[0]), (6, 6, BLOOD[0]),
                            (9, 5, BLOOD[1]), (10, 8, BLOOD[0]), (5, 9, BLOOD[0]), (8, 10, BLOOD[1]),
                            (11, 4, BLOOD[0]), (4, 11, BLOOD[0]), (6, 4, BLOOD[1])):
            c.put(x, y, col)
    return c


def smoke(f: int) -> Canvas:
    c = Canvas(16, 16)
    if f == 0:
        c.disc(7.5, 8.5, 4.5, SMOKE[0])
        c.disc(6.5, 7.5, 3.0, SMOKE[1])
        c.disc(6.0, 7.0, 1.5, SMOKE[2])
    else:
        c.disc(7.5, 7.5, 6.0, SMOKE[0])
        c.disc(6.0, 6.5, 4.0, SMOKE[1])
        c.disc(5.5, 6.0, 2.0, SMOKE[2])
        c.disc(11.0, 10.5, 2.5, SMOKE[1])
        # thin it out with a checker so it reads as dissipating
        for y in range(16):
            for x in range(16):
                if (x + y) % 2 and c.get(x, y) == SMOKE[0] and (abs(x - 7.5) > 4 or abs(y - 7.5) > 4):
                    c.clear(x, y)
    return c


def spare(f: int) -> Canvas:
    c = Canvas(16, 16)
    if f == 0:
        # shield-break ring
        c.ring(7.5, 7.5, 7.0, CYAN[1], 1.2)
        for (x, y) in ((7, 0), (8, 0), (0, 7), (0, 8), (15, 7), (15, 8), (7, 15), (8, 15)):
            c.put(x, y, CYAN[2])
    elif f == 1:
        # plasma scorch decal
        c.ellipse(7.5, 7.5, 6.5, 3.5, SMOKE[0])
        c.ellipse(7.5, 7.5, 4.0, 2.0, (30, 40, 60))
        for (x, y) in ((5, 7), (9, 8), (7, 6)):
            c.put(x, y, CYAN[0])
    return c


def build() -> Canvas:
    sheet = Canvas(128, 64)
    for f in range(8):
        sheet.blit(explosion(f), f * 16, 0)
    row1 = [rocket(0), rocket(1), plasma_bolt(0), plasma_bolt(1), needle(0), needle(1), spark(0), spark(1)]
    for i, fr in enumerate(row1):
        sheet.blit(fr, i * 16, 16)
    row2 = [frag(0), frag(1), shield_spark(0), shield_spark(1), shield_spark(2), shield_spark(3), smoke(0), smoke(1)]
    for i, fr in enumerate(row2):
        sheet.blit(fr, i * 16, 32)
    for i in range(2):
        sheet.blit(spare(i), i * 16, 48)
    return sheet


if __name__ == "__main__":
    s = build()
    print(s.save("sprites/effects.png"), s.count_colours(), "colours")
