"""hud/hud.png - 128x64 tile sheet, 15 colours + transparent; writes hud/hud.json.

Layout (pixel rectangles are also written to hud.json):
  row 0  (y 0..7)   digits 0-9 at x=0..79, "/" at x=80, "x" at x=88
  row 1  (y 8..15)  shield bar: left cap, full, empty, right cap (x 0..31)
                    health bar: left cap, full, empty, right cap (x 32..63)
  row 2  (y 16..23) frag grenade icon (0), plasma grenade icon (8),
                    weapon icons 16x8: pistol 16, AR 32, sniper 48, rocket 64,
                    needler 80, plasma rifle 96
  row 3  (y 24..31) extras: radar blips (friend/enemy/pickup 4x4), menu cursor,
                    hit marker
  rows 4-7 (y 32..63) motion tracker 32x32 at x=0, reticles 16x16 at
                    x=32,48,64,80,96,112 (pistol, AR, sniper, rocket, needler,
                    plasma rifle), reticle "hit" variants below them (y 48..63)
"""
from __future__ import annotations

import json

from pix import Canvas, out_path

# -- the single 15-colour HUD palette ------------------------------------------
NAVY = (8, 20, 40)        # outlines
DEEP = (18, 56, 104)      # dark blue fill / empty bar
MID = (36, 118, 196)      # mid blue
CYAN = (88, 212, 240)     # primary HUD cyan
PALE = (192, 240, 250)    # highlights
WHITE = (255, 255, 255)
RED = (224, 52, 40)
DRED = (112, 18, 22)
YELLOW = (244, 204, 64)
GREEN = (96, 208, 96)
PINK = (244, 112, 212)
PURPLE = (124, 64, 176)
GREY = (136, 144, 156)
DGREY = (62, 68, 80)
OLIVE = (118, 126, 84)
PALETTE = [NAVY, DEEP, MID, CYAN, PALE, WHITE, RED, DRED, YELLOW, GREEN, PINK, PURPLE, GREY, DGREY, OLIVE]
assert len(set(PALETTE)) == 15

K = {'o': NAVY, 'd': DEEP, 'm': MID, 'c': CYAN, 'p': PALE, 'w': WHITE, 'r': RED, 'R': DRED,
     'y': YELLOW, 'g': GREEN, 'k': PINK, 'u': PURPLE, 'G': GREY, 'D': DGREY, 'v': OLIVE}

layout = {}


def reg(name, x, y, w, h):
    layout[name] = {"x": x, "y": y, "w": w, "h": h}


# -- digits: 5x6 bold glyphs, drawn in pale cyan with a navy outline -> 7x8 -------
DIGITS = {
    '0': ["ppppp", "p...p", "p...p", "p...p", "p...p", "ppppp"],
    '1': ["..pp.", ".ppp.", "..pp.", "..pp.", "..pp.", ".pppp"],
    '2': ["ppppp", "....p", "ppppp", "p....", "p....", "ppppp"],
    '3': ["ppppp", "....p", ".pppp", "....p", "....p", "ppppp"],
    '4': ["p...p", "p...p", "ppppp", "....p", "....p", "....p"],
    '5': ["ppppp", "p....", "ppppp", "....p", "....p", "ppppp"],
    '6': ["ppppp", "p....", "ppppp", "p...p", "p...p", "ppppp"],
    '7': ["ppppp", "....p", "...p.", "..p..", "..p..", "..p.."],
    '8': ["ppppp", "p...p", "ppppp", "p...p", "p...p", "ppppp"],
    '9': ["ppppp", "p...p", "ppppp", "....p", "....p", "ppppp"],
    '/': ["....p", "...p.", "..p..", "..p..", ".p...", "p...."],
    'x': [".....", "p...p", ".p.p.", "..p..", ".p.p.", "p...p"],
}


def draw_glyph(c: Canvas, x: int, y: int, rows) -> None:
    tmp = Canvas(8, 8)
    tmp.sprite(rows, {'p': PALE}, 1, 1)
    # inner shading: the lowest row of each glyph in cyan for a slight gradient
    for yy in range(8):
        for xx in range(8):
            if tmp.get(xx, yy) and yy >= 5:
                tmp.put(xx, yy, CYAN)
    tmp.outline(NAVY)
    c.blit(tmp, x, y)


def bars(c: Canvas, y: int, x0: int, full, hi, name: str) -> None:
    # bar body occupies rows 2..5 of the 8px tile (4px tall) with 1px outline
    # left cap
    t = Canvas(8, 8)
    for yy in range(2, 6):
        t.hline(3 if yy in (2, 5) else 2, 7, yy, full)
    t.hline(3, 7, 2, hi)
    t.outline(NAVY)
    c.blit(t, x0, y)
    reg(name + "_left", x0, y, 8, 8)
    # full
    t = Canvas(8, 8)
    t.rect(0, 2, 8, 4, full)
    t.hline(0, 7, 2, hi)
    t.hline(0, 7, 1, NAVY)
    t.hline(0, 7, 6, NAVY)
    c.blit(t, x0 + 8, y)
    reg(name + "_full", x0 + 8, y, 8, 8)
    # empty
    t = Canvas(8, 8)
    t.rect(0, 2, 8, 4, DEEP)
    t.hline(0, 7, 1, NAVY)
    t.hline(0, 7, 6, NAVY)
    for xx in range(0, 8, 2):
        t.put(xx, 4, NAVY)
    c.blit(t, x0 + 16, y)
    reg(name + "_empty", x0 + 16, y, 8, 8)
    # right cap
    t = Canvas(8, 8)
    for yy in range(2, 6):
        t.hline(0, 4 if yy in (2, 5) else 5, yy, full)
    t.hline(0, 4, 2, hi)
    t.outline(NAVY)
    c.blit(t, x0 + 24, y)
    reg(name + "_right", x0 + 24, y, 8, 8)


def grenade_icons(c: Canvas, x: int, y: int) -> None:
    frag = [
        "...oo...",
        "..oGGo..",
        ".oDvvDo.",
        "oDvvvvDo",
        "oDvDDvDo",
        "oDvvvvDo",
        ".oDDDDo.",
        "..oooo..",
    ]
    c.sprite(frag, K, x, y)
    c.put(x + 3, y + 1, WHITE)  # pin glint
    reg("grenade_frag", x, y, 8, 8)
    plasma = [
        "...oo...",
        "..ommo..",
        ".omccmo.",
        "omcppcmo",
        "omcppcmo",
        ".omccmo.",
        "..ommo..",
        "...oo...",
    ]
    c.sprite(plasma, K, x + 8, y)
    reg("grenade_plasma", x + 8, y, 8, 8)


def weapon_icons(c: Canvas, x: int, y: int) -> None:
    icons = {
        "pistol": [
            "................",
            "....GGGGGGGGGGo.",
            "...GDDDDDDDDDGo.",
            "...GGGGGDDGGGGo.",
            "......oDDo......",
            "......oDDo......",
            ".....oDDo.......",
            ".....oooo.......",
        ],
        "assault_rifle": [
            "..oo............",
            ".oDDoGGGGGGGGGGG",
            ".oDGGDDDDDDDDDDo",
            "oGGGGDDGGGGGGDGo",
            "oDDDDDDGo.oDDo..",
            ".oooooDDo.oDDo..",
            "......oDDooooo..",
            "......ooo.......",
        ],
        "sniper_rifle": [
            ".......ooo......",
            "......oGGGooooo.",
            "GGGGGGGDDDDGGGGG",
            "oDDDDDDDDDDDDDDo",
            "...ooooDDDo.ooo.",
            ".......oDDo.....",
            "......oDDo......",
            "......oooo......",
        ],
        "rocket_launcher": [
            "oooooooooooooooo",
            "oGGGGGGGGGGGGGGo",
            "oDvvvvvvvvvvvvGo",
            "oooooGGGoooooooo",
            "oGGGGGGGGGGGGGGo",
            "oDvvvvvvvvvvvvGo",
            "ooooooooooooooo.",
            "......oDDo......",
        ],
        "needler": [
            "...k.k.k.k......",
            "..kkkkkkkkk.....",
            "..ouuuuuuuuuuo..",
            ".ouppuuuuuuuuuo.",
            "ouuuuuuuuuuuuuuo",
            ".ooooouuoooouuo.",
            ".....ouuo..ouuo.",
            "......oo....oo..",
        ],
        "plasma_rifle": [
            "oo..............",
            "ouooooooooooo...",
            "ouuuuuuuuuuuuoo.",
            "ouccuuuuuuuuuuuo",
            "ouuuuuuuuooouuuo",
            ".ooooouuo..oooo.",
            ".....ouuo.......",
            "......oo........",
        ],
    }
    for i, name in enumerate(["pistol", "assault_rifle", "sniper_rifle", "rocket_launcher", "needler", "plasma_rifle"]):
        cx = x + i * 16
        c.sprite(icons[name], K, cx, y)
        reg("icon_" + name, cx, y, 16, 8)


def extras(c: Canvas, y: int) -> None:
    # radar blips 4x4: friendly (yellow), enemy (red), pickup (cyan)
    for i, col in enumerate([YELLOW, RED, CYAN]):
        x = i * 4
        c.sprite([".oo.", "o##o", "o##o", ".oo."], {'o': NAVY, '#': col}, x, y)
        c.put(x + 1, y + 1, WHITE)
    reg("blip_friend", 0, y, 4, 4)
    reg("blip_enemy", 4, y, 4, 4)
    reg("blip_pickup", 8, y, 4, 4)
    # a 4x4 arrow for the player heading on the tracker (points up)
    c.sprite([".pp.", "pccp", "pmmp", "o..o"], K, 12, y)
    reg("tracker_player", 12, y, 4, 4)
    # menu cursor 8x8 chevron
    c.sprite(["o.......", "oco.....", "occo....", "occco...", "occo....", "oco.....", "o.......", "........"], K, 16, y)
    reg("menu_cursor", 16, y, 8, 8)
    # hit marker 8x8 (four diagonal ticks)
    c.sprite(["ow....wo", "wow..wow", ".wo..ow.", "........", "........", ".wo..ow.", "wow..wow", "ow....wo"],
             {'o': NAVY, 'w': WHITE}, 24, y)
    reg("hit_marker", 24, y, 8, 8)
    # damage direction chevron 8x8 (red, pointing up)
    c.sprite(["...oo...", "..orro..", ".orrrro.", "orrRRrro", "orRooRro", "oRo..oRo", ".o....o.", "........"], K, 32, y)
    reg("damage_chevron", 32, y, 8, 8)
    # flag/score medal 8x8 (yellow)
    c.sprite(["..oooo..", ".oyyyyo.", "oyywwyyo", "oywyyyyo", "oyyyyyyo", ".oyyyyo.", "..oooo..", "........"], K, 40, y)
    reg("score_medal", 40, y, 8, 8)
    # shield-recharge pip 8x8 (cyan bolt)
    c.sprite(["....oo..", "...occo.", "..occo..", ".occcco.", "..occo..", "..oco...", "..oo....", "........"], K, 48, y)
    reg("shield_bolt", 48, y, 8, 8)


def tracker(c: Canvas, x: int, y: int) -> None:
    """32x32 motion tracker: dark blue disc, range rings, cross hairs."""
    t = Canvas(32, 32)
    cx = cy = 15.5
    t.disc(cx, cy, 15.5, DEEP)
    # subtle scanline texture
    for yy in range(32):
        for xx in range(32):
            if t.get(xx, yy) == DEEP and yy % 4 == 0 and (xx + yy // 4) % 2 == 0:
                t.put(xx, yy, NAVY)
    # inner range ring and crosshairs
    t.ring(cx, cy, 8.0, MID, 1.0)
    for i in range(32):
        if t.get(i, 15):
            t.put(i, 15, MID if i % 2 == 0 else DEEP)
        if t.get(15, i):
            t.put(15, i, MID if i % 2 == 0 else DEEP)
    # view cone (lighter wedge upward)
    for yy in range(2, 15):
        half = (15 - yy) * 0.55
        for xx in range(int(cx - half), int(cx + half) + 1):
            if t.get(xx, yy) == DEEP:
                t.put(xx, yy, MID if (xx + yy) % 2 == 0 else DEEP)
    # outer rim: cyan with pale ticks at the compass points
    t.ring(cx, cy, 15.5, CYAN, 1.3)
    for (px, py) in ((15, 0), (15, 31), (0, 15), (31, 15)):
        t.put(px, py, PALE)
    # player marker in the centre
    t.sprite([".pp.", "pccp", "pmmp"], K, 14, 14)
    t.outline(NAVY)
    c.blit(t, x, y)
    reg("motion_tracker", x, y, 32, 32)


def reticles(c: Canvas, x0: int, y: int) -> None:
    def pistol(t: Canvas, col, hi):
        t.ring(7.5, 7.5, 6.0, col, 1.2)
        for (px, py) in ((7, 0), (8, 0), (7, 15), (8, 15), (0, 7), (0, 8), (15, 7), (15, 8)):
            t.put(px, py, hi)
        t.rect(7, 7, 2, 2, hi)

    def ar(t: Canvas, col, hi):
        for (sx, sy, dx, dy) in ((1, 1, 1, 1), (14, 1, -1, 1), (1, 14, 1, -1), (14, 14, -1, -1)):
            for i in range(4):
                t.put(sx + dx * i, sy, col)
                t.put(sx, sy + dy * i, col)
            t.put(sx, sy, hi)
        t.rect(7, 7, 2, 2, hi)

    def sniper(t: Canvas, col, hi):
        for i in range(16):
            if i not in (6, 7, 8, 9):
                t.put(i, 7, col)
                t.put(7, i, col)
        for i in (2, 12):
            t.put(i, 6, col)
            t.put(i, 8, col)
            t.put(6, i, col)
            t.put(8, i, col)
        t.put(7, 7, hi)
        for (px, py) in ((0, 7), (15, 7), (7, 0), (7, 15)):
            t.put(px, py, hi)

    def rocket(t: Canvas, col, hi):
        t.frame(2, 2, 12, 12, col)
        for (px, py) in ((2, 2), (13, 2), (2, 13), (13, 13)):
            t.put(px, py, hi)
        for i in range(5, 11):
            if i not in (7, 8):
                t.put(i, 7, col)
                t.put(7, i, col)
        t.rect(7, 7, 2, 2, hi)
        # range tick marks on the frame
        for i in (5, 10):
            t.put(i, 1, col)
            t.put(i, 14, col)

    def needler(t: Canvas, col, hi):
        # three chevrons pointing at a hollow centre (top, lower-left, lower-right)
        top = [(5, 1), (6, 1), (7, 1), (8, 1), (9, 1), (10, 1), (6, 2), (9, 2), (7, 3), (8, 3)]
        ll = [(1, 9), (1, 10), (1, 11), (1, 12), (2, 12), (3, 12), (4, 12), (2, 11), (3, 10)]
        lr = [(14, 9), (14, 10), (14, 11), (14, 12), (13, 12), (12, 12), (11, 12), (13, 11), (12, 10)]
        for (px, py) in top + ll + lr:
            t.put(px, py, col)
        for (px, py) in ((7, 3), (8, 3), (3, 10), (12, 10)):
            t.put(px, py, hi)
        t.put(7, 7, hi)
        t.put(8, 7, hi)

    def plasma(t: Canvas, col, hi):
        # diamond
        for i in range(7):
            t.put(7 - i, 1 + i, col)
            t.put(8 + i, 1 + i, col)
            t.put(7 - i, 14 - i, col)
            t.put(8 + i, 14 - i, col)
        for (px, py) in ((7, 1), (8, 1), (1, 7), (14, 7), (1, 8), (14, 8), (7, 14), (8, 14)):
            t.put(px, py, hi)
        t.rect(7, 7, 2, 2, hi)

    names = [("pistol", pistol), ("assault_rifle", ar), ("sniper_rifle", sniper), ("rocket_launcher", rocket),
             ("needler", needler), ("plasma_rifle", plasma)]
    for i, (name, fn) in enumerate(names):
        for variant, col, hi, dy in (("", CYAN, PALE, 0), ("_hit", RED, WHITE, 16)):
            t = Canvas(16, 16)
            fn(t, col, hi)
            t.outline(NAVY)
            c.blit(t, x0 + i * 16, y + dy)
            reg("reticle_" + name + variant, x0 + i * 16, y + dy, 16, 16)


def build() -> Canvas:
    c = Canvas(128, 64)
    for i, ch in enumerate("0123456789/x"):
        draw_glyph(c, i * 8, 0, DIGITS[ch])
        reg("digit_" + (ch if ch.isdigit() else {'/': 'slash', 'x': 'x'}[ch]), i * 8, 0, 8, 8)
    bars(c, 8, 0, CYAN, PALE, "shield")
    bars(c, 8, 32, RED, YELLOW, "health")
    grenade_icons(c, 0, 16)
    weapon_icons(c, 16, 16)
    extras(c, 24)
    tracker(c, 0, 32)
    reticles(c, 32, 32)
    return c


if __name__ == "__main__":
    sheet = build()
    cols = sheet.colours()
    assert cols <= set(PALETTE), cols - set(PALETTE)
    print(sheet.save("hud/hud.png"), len(cols), "colours")
    meta = {
        "image": "hud/hud.png",
        "tile": 8,
        "palette": ["#%02X%02X%02X" % p for p in PALETTE],
        "elements": layout,
    }
    with open(out_path("hud/hud.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)
    print(out_path("hud/hud.json"))
