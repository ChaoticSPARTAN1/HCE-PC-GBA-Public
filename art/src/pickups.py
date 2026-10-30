"""sprites/pickups.png - 8 columns of 16x16 world pickups, <=32 colours.

Order: pistol, assault rifle, sniper rifle, rocket launcher, needler,
plasma rifle, frag grenade, plasma grenade. Weapons lie on the ground seen
from a low 3/4 angle, 1px outline, with a faint floor shadow.
"""
from __future__ import annotations

from pix import Canvas, OUTLINE

K = {
    'o': OUTLINE,
    'G': (72, 78, 84), 'g': (118, 126, 132), 'h': (170, 178, 182),      # human metal dark/mid/light
    'D': (50, 62, 44), 'd': (86, 102, 70), 'l': (130, 148, 104),       # human olive dark/mid/light
    'P': (62, 28, 104), 'p': (120, 70, 176), 'q': (176, 130, 220),     # alien purple dark/mid/light
    'c': (60, 200, 220), 'C': (190, 250, 255),                          # plasma teal / bright
    'k': (236, 96, 206), 'K': (255, 190, 245),                          # needle pink / bright
    'e': (120, 240, 140), 'y': (255, 210, 80),                          # readout green, LED yellow
    's': (18, 22, 20),                                                  # floor shadow
}

SPRITES = {
    "pistol": [
        "................",
        "................",
        "................",
        "...ooooooooooo..",
        "..ohhhggggggGgo.",
        "..oggGGGGGGGGGo.",
        "..oooooGGooooo..",
        "......oGGo......",
        "......oDdo......",
        ".....oDddo......",
        ".....oDdo.......",
        ".....oooo.......",
        "....ssssssss....",
        "................",
        "................",
        "................",
    ],
    "assault_rifle": [
        "................",
        "................",
        ".....ooo........",
        "....oGGGoooooooo",
        "..ooogGGhhhhhhGo",
        ".olldddddddddDGo",
        "oldddddDdlllddDo",
        "oDdddddoeeoddDo.",
        "ooooGGooooooooo.",
        "...oGGo.oDDo....",
        "...oGGo.oDDo....",
        "...oooo.oooo....",
        "..ssssssssssss..",
        "................",
        "................",
        "................",
    ],
    "sniper_rifle": [
        "................",
        "................",
        "........oooo....",
        ".......oGGGGo...",
        "ooooooooghhGGooo",
        "ohhhhhhhhGGGGGGo",
        "oGGGGGGGGGdddDDo",
        "oooooooGGGddDDo.",
        ".......oGGoDDo..",
        ".......oGGoooo..",
        ".......oooo.....",
        "................",
        ".sssssssssssss..",
        "................",
        "................",
        "................",
    ],
    "rocket_launcher": [
        "................",
        "................",
        "oooooooooooooooo",
        "ogllllllllllllgo",
        "oGddddddddddddgo",
        "oDDDDDDDDDDDDDDo",
        "ogllllllllllllgo",
        "oGddddddddddddgo",
        "oDDDDDDDDDDDDDDo",
        "oooooGGGGGoooooo",
        ".....oDDDo......",
        ".....ooooo......",
        "ssssssssssssssss",
        "................",
        "................",
        "................",
    ],
    "needler": [
        "................",
        "...K.K.K.K......",
        "..kKkKkKkKk.....",
        "..kkkkkkkkk.....",
        ".oqqqqqqqqqqo...",
        "oqppppppppppqo..",
        "opccpppppppppqo.",
        "oPpppppppppppPo.",
        ".oPPPPPPPpPPPo..",
        "....oPpo.oPpo...",
        "....oPpo.oPpo...",
        "....oooo.oooo...",
        "..ssssssssssss..",
        "................",
        "................",
        "................",
    ],
    "plasma_rifle": [
        "................",
        "................",
        ".oo.............",
        ".oqo............",
        ".oqpooooooooo...",
        ".opqqqqqqqqqqqo.",
        ".oCcpppppppppqqo",
        ".oCcppppPpPppppo",
        ".oppppppPPPPPPo.",
        "..ooooPPo.oooo..",
        "......oPo.......",
        "......ooo.......",
        "..sssssssssssss.",
        "................",
        "................",
        "................",
    ],
    "frag_grenade": [
        "................",
        "................",
        "................",
        "......ooo.......",
        ".....ohhGo......",
        "....ooGGooo.....",
        "...oDdlldDDo....",
        "...odlDDlDDo....",
        "...odlDDlDDo....",
        "...oDdlldDDo....",
        "....oDdddDo.....",
        ".....ooooo......",
        ".....ssssss.....",
        "................",
        "................",
        "................",
    ],
    "plasma_grenade": [
        "................",
        "................",
        "................",
        "......ooo.......",
        ".....oqpPo......",
        "....oqccpPo.....",
        "...oqcCCcpPo....",
        "...opcCCcpPo....",
        "...oPpccppPo....",
        "...oPPpppPPo....",
        "....oPPPPPo.....",
        ".....ooooo......",
        ".....ssssss.....",
        "................",
        "................",
        "................",
    ],
}

ORDER = ["pistol", "assault_rifle", "sniper_rifle", "rocket_launcher", "needler", "plasma_rifle", "frag_grenade", "plasma_grenade"]


def build() -> Canvas:
    sheet = Canvas(128, 16)
    for i, name in enumerate(ORDER):
        rows = SPRITES[name]
        assert len(rows) == 16 and all(len(r) == 16 for r in rows), name
        sheet.sprite(rows, K, i * 16, 0)
    return sheet


if __name__ == "__main__":
    s = build()
    print(s.save("sprites/pickups.png"), s.count_colours(), "colours")
