"""sprites/powerups.png - 4 columns of 16x16, <=24 colours.

Order: health pack, overshield, active camo, ammo box.
"""
from __future__ import annotations

from pix import Canvas, OUTLINE

K = {
    'o': OUTLINE,
    'w': (240, 244, 240), 'W': (200, 206, 206), 'x': (150, 158, 160),  # white box shades
    'r': (220, 40, 40), 'R': (140, 20, 24),                             # red cross
    'y': (255, 232, 120), 'Y': (240, 170, 40), 'z': (170, 100, 20),     # overshield gold ramp
    'f': (255, 255, 240),                                                # hot core / glints
    'b': (90, 160, 240), 'B': (40, 80, 170), 'n': (20, 36, 90),          # camo blue ramp
    'c': (170, 230, 255),                                                # camo pale
    'D': (50, 62, 44), 'd': (86, 102, 70), 'l': (130, 148, 104),         # olive crate
    'G': (72, 78, 84), 'h': (170, 178, 182),                             # metal clasp
    's': (18, 22, 20),                                                   # floor shadow
}

HEALTH = [
    "................",
    "................",
    "...oooooooooo...",
    "..owwwwwwwwwWo..",
    "..owwwwRrRwwWo..",
    "..owwwwRrRwwWo..",
    "..owRRRRrRRRWo..",
    "..owrrrrrrrrWo..",
    "..owRRRRrRRRWo..",
    "..owwwwRrRwwWo..",
    "..owwwwRrRwwWo..",
    "..oWWWWWWWWWxo..",
    "..oxxxxxxxxxxo..",
    "...oooooooooo...",
    "...ssssssssss...",
    "................",
]

OVERSHIELD = [
    "................",
    "......oooo......",
    "....ooYYYYoo....",
    "...oYyyyyyYzo...",
    "..oYyfffyyYYzo..",
    "..oyyffyyyYYzo..",
    ".oYyfyyyyyYYzzo.",
    ".oYyyyyyyYYYzzo.",
    ".oYyyyyyYYYzzzo.",
    ".oYYyyyYYYzzzzo.",
    "..oYYYYYYzzzzo..",
    "..oYYYYzzzzzzo..",
    "...ozzzzzzzzo...",
    "....oozzzzoo....",
    "......oooo......",
    ".....ssssss.....",
]

CAMO = [
    "................",
    "......oooo......",
    "....oobbcboo....",
    "...obccfcbbBo...",
    "..obcff.cbbBno..",
    "..obcf..bb.Bno..",
    ".obbc.bb..bBnno.",
    ".obb.bb..BB.nno.",
    ".obbbb..BBB.nno.",
    ".oBb..BBB.nnnno.",
    "..oB.BBB.nnnno..",
    "..oBBB.nnnnnno..",
    "...oBnnnnnnno...",
    "....oonnnnoo....",
    "......oooo......",
    ".....ssssss.....",
]

AMMO = [
    "................",
    "................",
    "................",
    "..oooooooooooo..",
    ".olllllllllllDo.",
    ".oldddddddddDDo.",
    ".oldDoooooooDDo.",
    ".oldohhGGhhoDDo.",
    ".oldoGGGGGGoDDo.",
    ".oldooooooooDDo.",
    ".oldddddddddDDo.",
    ".olddddddddDDDo.",
    ".oDDDDDDDDDDDDo.",
    "..oooooooooooo..",
    "..ssssssssssss..",
    "................",
]


def build() -> Canvas:
    sheet = Canvas(64, 16)
    for i, rows in enumerate([HEALTH, OVERSHIELD, CAMO, AMMO]):
        assert len(rows) == 16 and all(len(r) == 16 for r in rows)
        sheet.sprite(rows, K, i * 16, 0)
    return sheet


if __name__ == "__main__":
    s = build()
    print(s.save("sprites/powerups.png"), s.count_colours(), "colours")
