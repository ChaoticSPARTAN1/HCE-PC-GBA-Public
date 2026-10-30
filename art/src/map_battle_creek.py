"""menu/map_battle_creek.png - 96x64 top-down map preview, <=64 colours.

A canyon seen from above: rock walls top and bottom, a grassy floor, a creek
winding left-to-right through the middle, and two small bases (red team left,
blue team right) facing each other across it.
"""
from __future__ import annotations

import math
import random

from pix import Canvas, mix, shade, reduce_colours

W, H = 96, 64
rng = random.Random(11)

ROCK = [(44, 40, 48), (70, 64, 70), (98, 92, 94), (128, 122, 118)]
GRASS = [(34, 66, 40), (52, 96, 54), (74, 124, 66), (104, 150, 80)]
WATER = [(26, 60, 92), (40, 96, 130), (70, 140, 160), (160, 210, 210)]
SAND = (150, 138, 100)
BASE_STONE = [(60, 62, 70), (96, 98, 108), (132, 134, 144), (170, 172, 180)]
RED = [(110, 30, 30), (180, 50, 40), (230, 90, 70)]
BLUE = [(30, 50, 120), (50, 90, 190), (90, 150, 240)]
OUT = (12, 12, 18)


def creek_y(x: float) -> float:
    return 32 + 5 * math.sin(x / 13.0) + 3 * math.sin(x / 5.0 + 1.3)


def build() -> Canvas:
    c = Canvas(W, H)
    # canyon floor with gentle grass variation
    for y in range(H):
        for x in range(W):
            n = (math.sin(x * 0.7) + math.cos(y * 0.9) + math.sin((x + y) * 0.35)) / 3
            k = 1 if n < -0.15 else 2 if n < 0.45 else 3
            c.put(x, y, GRASS[k])
    # creek with sandy banks
    for x in range(W):
        cy = creek_y(x)
        half = 3.5 + 1.2 * math.sin(x / 7.0)
        for y in range(H):
            d = abs(y - cy)
            if d < half:
                t = d / half
                col = WATER[3] if (t < 0.25 and (x + y) % 3 == 0) else WATER[2] if t < 0.45 else WATER[1] if t < 0.8 else WATER[0]
                c.put(x, int(y), col)
            elif d < half + 1.5:
                c.put(x, int(y), SAND)
    # rock walls: jagged top and bottom edges, shaded in bands toward the floor
    for x in range(W):
        top = 9 + int(3 * math.sin(x / 6.0) + 2 * math.sin(x / 2.3))
        bot = H - 9 - int(3 * math.cos(x / 5.0) + 2 * math.sin(x / 3.1))
        for y in range(0, top):
            t = y / max(1, top)
            k = 3 if t < 0.2 else 2 if t < 0.6 else 1
            if (x * 3 + y * 5) % 7 == 0:
                k = max(0, k - 1)
            c.put(x, y, ROCK[k])
        c.put(x, top, ROCK[0])
        for y in range(bot, H):
            t = (H - 1 - y) / max(1, H - bot)
            k = 1 if t > 0.6 else 2 if t > 0.25 else 3
            if (x * 5 + y * 3) % 7 == 0:
                k = max(0, k - 1)
            c.put(x, y, ROCK[k])
        c.put(x, bot, ROCK[0])
    # side cliffs closing the canyon ends
    for y in range(H):
        for x in range(0, 4 + int(2 * math.sin(y / 4.0))):
            c.put(x, y, ROCK[1 if x < 2 else 2])
        for x in range(W - 4 - int(2 * math.cos(y / 4.0)), W):
            c.put(x, y, ROCK[1 if x > W - 3 else 2])
    # scattered boulders
    for _ in range(14):
        bx, by = rng.randrange(8, W - 8), rng.randrange(12, H - 12)
        if abs(by - creek_y(bx)) < 7 or 10 < bx < 30 or 66 < bx < 86:
            continue
        c.rect(bx, by, 2, 2, ROCK[2])
        c.put(bx, by, ROCK[3])
        c.put(bx + 1, by + 1, ROCK[1])

    def base(x0: int, y0: int, team, door_top: bool = False) -> None:
        # a 18x14 two-storey stone base: outer wall, inner block, team banner
        c.rect(x0, y0, 18, 14, BASE_STONE[1])
        c.frame(x0, y0, 18, 14, BASE_STONE[0])
        c.rect(x0 + 3, y0 + 3, 12, 8, BASE_STONE[2])
        c.frame(x0 + 3, y0 + 3, 12, 8, BASE_STONE[0])
        # roof highlight on the top-left edges
        c.hline(x0 + 4, x0 + 13, y0 + 4, BASE_STONE[3])
        c.vline(x0 + 4, y0 + 4, y0 + 9, BASE_STONE[3])
        # doorway facing the creek
        c.rect(x0 + 8, y0 if door_top else y0 + 11, 2, 3, OUT)
        # team banner strip and corner flags
        c.rect(x0 + 5, y0 + 6, 8, 3, team[1])
        c.hline(x0 + 5, x0 + 12, y0 + 6, team[2])
        c.hline(x0 + 5, x0 + 12, y0 + 8, team[0])
        for fx, fy in ((x0 - 1, y0 - 1), (x0 + 18, y0 - 1)):
            c.vline(fx, fy, fy + 3, BASE_STONE[3])
            c.put(fx + 1, fy, team[2])
            c.put(fx + 1, fy + 1, team[1])
        # drop shadow below the base
        for x in range(x0, x0 + 18):
            c.put(x, y0 + 14, shade(c.get(x, y0 + 14) or GRASS[1], 0.55))

    base(12, 13, RED)
    base(66, 37, BLUE, door_top=True)
    # a dark outline around the map edge to frame it in the menu
    c.frame(0, 0, W, H, OUT)
    return reduce_colours(c, 64)


if __name__ == "__main__":
    m = build()
    print(m.save("menu/map_battle_creek.png"), m.count_colours(), "colours")
