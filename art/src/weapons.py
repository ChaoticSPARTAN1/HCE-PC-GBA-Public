"""weapons/<name>.png and weapons/<name>_fire.png - 96x64 first-person viewmodels.

Each pair shares one palette of at most 15 opaque colours. The image's
bottom-right corner is the screen's bottom-right, so the weapon body sits
bottom-right and the barrel recedes toward the upper-left (screen centre).
Idle and fire poses share one drawing routine; fire adds a recoil offset and a
painted muzzle flash.
"""
from __future__ import annotations

import math

from pix import Canvas, mix, shade, snap_to_palette

W, H = 96, 64
OUT = (12, 12, 16)

# gloves / armour shared by all human and alien viewmodels
GLOVE = [(34, 44, 34), (62, 78, 56), (96, 116, 82)]          # dark, mid, light olive
UNSC_METAL = [(38, 42, 46), (72, 78, 82), (110, 118, 122), (156, 164, 166)]
UNSC_OLIVE = [(44, 54, 40), (78, 92, 66), (116, 132, 94), (150, 166, 122)]
COV_PURPLE = [(40, 20, 70), (84, 46, 130), (130, 84, 184), (176, 132, 220)]
COV_TEAL = [(30, 120, 130), (90, 220, 230)]
FLASH_UNSC = [(255, 255, 230), (255, 220, 90), (240, 130, 40)]
FLASH_PLASMA = [(240, 255, 255), (120, 240, 250), (60, 140, 230)]
FLASH_NEEDLE = [(255, 240, 255), (255, 140, 230), (190, 60, 170)]
SCREEN = [(40, 90, 60), (120, 240, 140)]
PINK = [(230, 90, 200), (255, 170, 240)]


# -- geometry helpers -------------------------------------------------------------

def _norm(dx, dy):
    L = math.hypot(dx, dy) or 1.0
    return dx / L, dy / L


def beam(c: Canvas, p0, p1, w0: float, w1: float, cols, light_dir=(0.0, -1.0), bands=(0.28, 0.70)):
    """A tapered bar from p0 (far/thin) to p1 (near/thick) shaded in 3 bands:
    top band = cols[2] (light), middle = cols[1], bottom = cols[0] (dark).
    The optional 4th colour is a specular line along the top edge."""
    (x0, y0), (x1, y1) = p0, p1
    dx, dy = _norm(x1 - x0, y1 - y0)
    nx, ny = -dy, dx  # perpendicular; choose it to point "down" (positive y)
    if ny < 0:
        nx, ny = -nx, -ny

    def quad(a, b):
        return [(x0 + nx * w0 * (a - 0.5), y0 + ny * w0 * (a - 0.5)),
                (x1 + nx * w1 * (a - 0.5), y1 + ny * w1 * (a - 0.5)),
                (x1 + nx * w1 * (b - 0.5), y1 + ny * w1 * (b - 0.5)),
                (x0 + nx * w0 * (b - 0.5), y0 + ny * w0 * (b - 0.5))]

    c.poly(quad(0.0, 1.0), cols[1])
    c.poly(quad(0.0, bands[0]), cols[2])
    c.poly(quad(bands[1], 1.0), cols[0])
    if len(cols) > 3:
        c.line(int(round(x0 + nx * w0 * -0.5)), int(round(y0 + ny * w0 * -0.5)),
               int(round(x1 + nx * w1 * -0.5)), int(round(y1 + ny * w1 * -0.5)), cols[3])


def box(c: Canvas, x: int, y: int, w: int, h: int, cols, bevel: int = 1):
    """Axis-aligned shaded block: light top rows, dark bottom rows."""
    c.rect(x, y, w, h, cols[1])
    c.rect(x, y, w, bevel, cols[2])
    c.rect(x, y + h - bevel, w, bevel, cols[0])
    c.rect(x + w - bevel, y, bevel, h, cols[0])
    if len(cols) > 3:
        c.hline(x, x + w - 2, y, cols[3])


FIST_ROWS = [
    "......ooooooo.....",
    "....oommmlmmmoo...",
    "...ommlllllllmmo..",
    "..omlllllmmmmmlmo.",
    "..ommoooooooommmo.",
    ".olllmmmmmmmommmo.",
    ".ollmmmmmmmdommmo.",
    ".ommmmmmmmddommdo.",
    ".oooooooooooommdo.",
    ".olllmmmmmmmommdo.",
    ".ommmmmmmmddommdo.",
    ".ooooooooooooomdo.",
    ".olllmmmmmmdommdo.",
    ".ommmmmmmdddomddo.",
    "..oooooooooodddo..",
    "...oddddddddddo...",
    "....oooooooooo....",
]


def fist(c: Canvas, cx: int, cy: int, finger_side: int = -1):
    """A gloved fist seen from behind (18x17): thumb band over the top, three
    stacked finger segments on finger_side (-1 = left, +1 = right)."""
    t = Canvas(18, 17)
    t.sprite(FIST_ROWS, {'o': OUT, 'd': GLOVE[0], 'm': GLOVE[1], 'l': GLOVE[2]})
    if finger_side > 0:
        t = t.flipped()
    c.blit(t, cx - 9, cy - 8)


def glove_right(c: Canvas, x: int, y: int):
    """Right hand on the pistol grip: fist centred at (x, y), forearm to bottom-right."""
    beam(c, (x + 2, y + 4), (x + 22, y + 30), 11, 16, GLOVE)
    c.outline(OUT)
    fist(c, x, y, finger_side=-1)


def glove_left(c: Canvas, x: int, y: int):
    """Left hand under the foregrip: fist centred at (x, y), forearm going down-left."""
    beam(c, (x - 2, y + 4), (x - 22, y + 34), 10, 14, GLOVE)
    c.outline(OUT)
    fist(c, x, y, finger_side=1)


def flash(c: Canvas, cx: int, cy: int, cols, size: int = 6, spikes: int = 8, jitter: int = 3):
    """Starburst muzzle flash: outer colour spikes, mid disc, white core."""
    for i in range(spikes):
        a = i * (2 * math.pi / spikes) + 0.3
        L = size + (jitter if i % 2 == 0 else 0)
        c.line(cx, cy, int(round(cx + math.cos(a) * L)), int(round(cy + math.sin(a) * L)), cols[2])
    c.disc(cx, cy, size * 0.55, cols[1])
    c.disc(cx, cy, size * 0.28, cols[0])


# -- weapons --------------------------------------------------------------------------

def pistol(c: Canvas, fire: bool):
    M, O = UNSC_METAL, UNSC_OLIVE
    # slide: big and chunky, receding up-left
    beam(c, (34, 22), (84, 44), 9, 15, M[:3])
    # barrel shroud over the front of the slide
    beam(c, (31, 20), (50, 28), 6, 9, [M[0], M[1], M[2]])
    # muzzle opening
    c.disc(31, 21, 2.0, M[0])
    c.put(31, 21, OUT)
    # top strap / rear sight and scope rail (M6D has a chunky scope block)
    box(c, 62, 24, 18, 8, [M[0], M[1], M[2]])
    box(c, 66, 20, 10, 5, [M[0], M[1], M[2]])
    c.rect(68, 21, 6, 3, OUT)         # scope glass
    c.put(69, 22, SCREEN[1])          # glint
    # frame and trigger guard
    beam(c, (56, 38), (82, 50), 7, 10, [O[0], O[1], O[2]])
    c.ring(70, 52, 5, OUT, 1.2)
    # grip going down to the hand
    c.poly([(74, 46), (90, 46), (96, 64), (80, 64)], O[1])
    c.poly([(74, 46), (80, 46), (86, 64), (80, 64)], O[2])
    c.poly([(86, 46), (90, 46), (96, 64), (92, 64)], O[0])
    # ammo LED on the slide rear
    c.rect(78, 34, 3, 2, SCREEN[0])
    c.put(78, 34, SCREEN[1])
    # outline, then the hand over the grip
    c.outline(OUT)
    glove_right(c, 82, 54)
    if fire:
        flash(c, 29, 19, FLASH_UNSC, size=7)
    return [OUT] + M[:3] + O[:3] + GLOVE + SCREEN + FLASH_UNSC


def assault_rifle(c: Canvas, fire: bool):
    M, O = UNSC_METAL, UNSC_OLIVE
    # long receiver body: olive, bulky
    beam(c, (22, 18), (82, 40), 12, 24, O[:3])
    # barrel shroud and muzzle
    beam(c, (14, 13), (30, 21), 5, 9, M[:3])
    c.disc(14, 13, 2.2, M[0])
    c.put(14, 13, OUT)
    # top carry handle / rail
    beam(c, (30, 10), (72, 24), 3, 5, [M[0], M[1], M[2]])
    # magazine under the receiver
    c.poly([(44, 34), (58, 40), (56, 54), (40, 48)], M[1])
    c.poly([(44, 34), (49, 36), (47, 50), (40, 48)], M[2])
    c.poly([(53, 38), (58, 40), (56, 54), (51, 52)], M[0])
    # ammo counter block (the AR's signature): dark bezel with a green readout
    box(c, 62, 24, 20, 12, [M[0], M[1], M[2]])
    c.rect(64, 26, 16, 8, OUT)
    c.rect(65, 27, 14, 6, SCREEN[0])
    # digits "32" on the screen
    three = [(0, 0), (1, 0), (2, 0), (2, 1), (0, 2), (1, 2), (2, 2), (2, 3), (0, 4), (1, 4), (2, 4)]
    two = [(0, 0), (1, 0), (2, 0), (2, 1), (0, 2), (1, 2), (2, 2), (0, 3), (0, 4), (1, 4), (2, 4)]
    for (gx, gy) in three:
        c.put(67 + gx, 28 + gy, SCREEN[1])
    for (gx, gy) in two:
        c.put(72 + gx, 28 + gy, SCREEN[1])
    # stock / rear block to the right edge
    box(c, 80, 30, 16, 20, [O[0], O[1], O[2]])
    c.outline(OUT)
    glove_left(c, 36, 34)
    glove_right(c, 80, 52)
    if fire:
        flash(c, 12, 11, FLASH_UNSC, size=8, spikes=10)
    return [OUT] + M[:3] + O[:3] + GLOVE + SCREEN + FLASH_UNSC


def sniper_rifle(c: Canvas, fire: bool):
    M, O = UNSC_METAL, UNSC_OLIVE
    # very long barrel to the far upper-left
    beam(c, (7, 7), (60, 32), 3, 6, M)
    # barrel shroud / handguard
    beam(c, (24, 15), (62, 33), 6, 11, O[:3])
    # receiver
    beam(c, (58, 30), (86, 44), 11, 16, M)
    # scope: big tube above the receiver with lens ends
    beam(c, (46, 14), (78, 26), 7, 9, [M[0], M[1], M[2], M[3]])
    c.disc(46, 14, 4.0, M[0])
    c.disc(46, 14, 2.5, OUT)
    c.put(45, 13, SCREEN[1])
    c.disc(78, 26, 4.5, M[0])
    c.disc(78, 26, 3.0, OUT)
    # scope mounts
    c.rect(56, 20, 3, 6, M[0])
    c.rect(70, 25, 3, 6, M[0])
    # magazine
    c.poly([(60, 40), (72, 44), (70, 54), (58, 50)], M[1])
    c.poly([(60, 40), (64, 41), (62, 51), (58, 50)], M[2])
    # muzzle brake slots
    c.disc(7, 7, 2.4, M[0])
    c.put(7, 7, OUT)
    for i in range(3):
        c.put(12 + i * 3, 9 + int(i * 1.4), OUT)
    # stock to the right edge
    c.poly([(84, 36), (96, 40), (96, 60), (84, 56)], O[1])
    c.poly([(84, 36), (96, 40), (96, 43), (84, 39)], O[2])
    c.outline(OUT)
    glove_left(c, 40, 34)
    glove_right(c, 80, 54)
    if fire:
        flash(c, 7, 7, FLASH_UNSC, size=9, spikes=8, jitter=4)
    return [OUT] + M + O[:3] + GLOVE + SCREEN[1:] + FLASH_UNSC


def rocket_launcher(c: Canvas, fire: bool):
    M, O = UNSC_METAL, UNSC_OLIVE
    # twin tubes stacked, receding up-left: the upper tube catches the light
    beam(c, (10, 12), (84, 34), 13, 20, O[:3])
    beam(c, (16, 26), (88, 48), 12, 19, [M[0], O[0], O[1]])
    c.line(16, 20, 88, 39, OUT)  # seam between the tubes
    # tube mouths: thick rims with dark bores and the rocket tips inside
    for (mx, my, rx, ry, rim) in ((10, 12, 6.5, 8.0, M[2]), (16, 26, 6.0, 7.5, M[1])):
        c.ellipse(mx, my, rx, ry, rim)
        c.ellipse(mx, my, rx - 2, ry - 2, OUT)
        c.ellipse(mx + 1, my + 1, 2.0, 2.5, M[0])
        c.put(mx + 1, my + 1, FLASH_UNSC[2])
    # bands around the tubes
    for t in (0.38, 0.68):
        x = int(10 + (84 - 10) * t)
        y = int(12 + (34 - 12) * t)
        c.rect(x, y - 10, 3, 32, M[1])
        c.rect(x, y - 10, 1, 32, M[2])
    # sight block on top
    box(c, 54, 8, 14, 7, [M[0], M[1], M[2], M[3]])
    c.rect(57, 10, 8, 3, OUT)
    c.put(58, 11, FLASH_UNSC[1])
    c.outline(OUT)
    glove_left(c, 42, 52)
    glove_right(c, 82, 56)
    if fire:
        flash(c, 8, 10, FLASH_UNSC, size=10, spikes=10, jitter=5)
    return [OUT] + M + O[:3] + GLOVE + FLASH_UNSC


def needler(c: Canvas, fire: bool):
    P = COV_PURPLE
    # rounded purple body, a fat curved shape
    beam(c, (26, 24), (82, 40), 12, 22, P)
    c.disc(26, 24, 6.0, P[1])
    c.disc(24, 23, 2.5, P[2])
    # under-slung grip region and rear
    c.poly([(72, 38), (96, 44), (96, 64), (80, 64)], P[1])
    c.poly([(72, 38), (80, 40), (88, 64), (80, 64)], P[2])
    # crystal spines along the top: a row of pink needles leaning forward
    for i in range(7):
        bx = 32 + i * 7
        by = 18 + int(i * 2.0)
        c.poly([(bx, by - 9 - (i % 2)), (bx + 3, by), (bx - 2, by + 1)], PINK[0])
        c.line(bx, by - 9 - (i % 2), bx + 1, by - 2, PINK[1])
    # teal glow strip along the side
    c.line(34, 30, 76, 42, COV_TEAL[1])
    c.line(34, 31, 76, 43, COV_TEAL[0])
    c.outline(OUT)
    glove_right(c, 82, 54)
    if fire:
        flash(c, 20, 22, FLASH_NEEDLE, size=7, spikes=6)
    return [OUT] + P + PINK + COV_TEAL + GLOVE + FLASH_NEEDLE


def plasma_rifle(c: Canvas, fire: bool):
    P = COV_PURPLE
    # the plasma rifle is a claw: two prongs at the front, a bulky body behind
    beam(c, (30, 20), (84, 40), 14, 24, P)
    # upper prong
    beam(c, (10, 8), (40, 20), 5, 10, P)
    # lower prong, slightly shorter
    beam(c, (16, 24), (44, 32), 5, 10, [P[0], P[1], P[2]])
    # teal plasma core between the prongs and vent slots
    c.poly([(16, 12), (22, 12), (26, 24), (20, 24)], COV_TEAL[0])
    c.poly([(18, 14), (21, 14), (24, 22), (21, 22)], COV_TEAL[1])
    for i in range(4):
        c.rect(46 + i * 8, 20 + i * 3, 2, 6, OUT)
        c.put(46 + i * 8, 20 + i * 3, COV_TEAL[1])
    # grip region to bottom right
    c.poly([(74, 40), (96, 46), (96, 64), (82, 64)], P[1])
    c.poly([(74, 40), (82, 42), (90, 64), (82, 64)], P[2])
    # heat readout
    c.rect(66, 26, 10, 4, OUT)
    c.rect(67, 27, 6, 2, COV_TEAL[1])
    c.outline(OUT)
    glove_right(c, 82, 54)
    if fire:
        flash(c, 14, 14, FLASH_PLASMA, size=8, spikes=8)
    return [OUT] + P + COV_TEAL + GLOVE + FLASH_PLASMA


WEAPONS = {
    "pistol": pistol,
    "assault_rifle": assault_rifle,
    "sniper_rifle": sniper_rifle,
    "rocket_launcher": rocket_launcher,
    "needler": needler,
    "plasma_rifle": plasma_rifle,
}

RECOIL = {"pistol": (3, 4), "assault_rifle": (2, 2), "sniper_rifle": (4, 3),
          "rocket_launcher": (3, 5), "needler": (1, 2), "plasma_rifle": (2, 2)}


def render(name: str, fire: bool) -> Canvas:
    c = Canvas(W, H)
    palette = WEAPONS[name](c, fire)
    if fire:
        dx, dy = RECOIL[name]
        # recoil: shift the weapon down-right, but keep the flash where the muzzle was
        base = Canvas(W, H)
        WEAPONS[name](base, False)
        c = base.shift(dx, dy)
        # fill the exposed bottom/right gap by extending edge pixels (the gun body runs off-screen)
        for y in range(H):
            for x in range(W):
                if not c.opaque(x, y):
                    if x >= W - dx and base.opaque(W - 1, max(0, y - dy)):
                        c.put(x, y, base.get(W - 1, max(0, y - dy)))
                    elif y >= H - dy and base.opaque(max(0, x - dx), H - 1):
                        c.put(x, y, base.get(max(0, x - dx), H - 1))
        # flash from the fire-pass drawing
        fl = Canvas(W, H)
        WEAPONS[name](fl, True)
        for y in range(H):
            for x in range(W):
                col = fl.get(x, y)
                if col in FLASH_UNSC or col in FLASH_PLASMA or col in FLASH_NEEDLE:
                    if name == "rocket_launcher" or not base.opaque(x, y) or col in (FLASH_UNSC[0], FLASH_PLASMA[0], FLASH_NEEDLE[0]):
                        c.put(x, y, col)
                if name == "rocket_launcher" and col in (UNSC_METAL[2], UNSC_METAL[3]) and y > 52 and not base.opaque(x, y):
                    c.put(x, y, col)
    pal = list(dict.fromkeys(tuple(p) for p in palette))
    assert len(pal) <= 15, (name, len(pal))
    snap_to_palette(c, pal)
    return c


if __name__ == "__main__":
    for name in WEAPONS:
        idle = render(name, False)
        fire = render(name, True)
        union = idle.colours() | fire.colours()
        assert len(union) <= 15, (name, len(union))
        print(idle.save(f"weapons/{name}.png"), idle.count_colours())
        print(fire.save(f"weapons/{name}_fire.png"), fire.count_colours(), "union", len(union))
