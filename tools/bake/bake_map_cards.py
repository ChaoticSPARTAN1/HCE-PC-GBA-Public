"""Bake the multiplayer map cards (96x64) from the owned ui.map for the setup screens.

    python -B tools/bake/bake_map_cards.py            -> assets-local/baked/menu/map_<cook name>.png

ui\\shell\\bitmaps\\mp_map_grafix holds 14 plates: the 13 Xbox maps in the
original menu order, then a "?" plate. tools/cook_art.py picks up every
menu/map_<cook name>.png. Battle Creek keeps bake_menu.py's map_battle_creek.png.
The six PC-only maps have no plate in the Xbox ui.map (nor in its normalized PC
copy); their cards come from the user's own PC install's HEK bitmap tag
ui\shell\bitmaps\mp_map_grafix.bitmap (21 plates; sources.PC_HEK_TAGS), with
the frame index the PC menu uses per map (multiplayer_game_set_bitmap_for_map).
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import halo  # noqa: E402
import pixel  # noqa: E402
from common import out_path  # noqa: E402
from bake_menu import bake_map_card  # noqa: E402

PLATES = ['beavercreek', 'sidewinder', 'damnation', 'ratrace', 'prisoner', 'hangemhigh', 'chillout',
          'carousel', 'boardingaction', 'bloodgulch', 'wizard', 'putput', 'longest']
# PC-only maps -> frame index in the PC 21-plate mp_map_grafix (the PC menu's
# multiplayer_game_set_bitmap_for_map table, as traced by the SNES project's ui_map_art.py).
PC_PLATES = {'icefields': 13, 'deathisland': 14, 'dangercanyon': 15, 'infinity': 16, 'timberland': 17, 'gephyrophobia': 18}
PC_TAG = 'ui/shell/bitmaps/mp_map_grafix.bitmap'


def main():
    cache = halo.Cache('ui')
    for i, key in enumerate(PLATES):
        if key == 'beavercreek':
            continue
        card, n = bake_map_card(cache, i)
        pixel.save(card, out_path('menu/map_%s.png' % key))
        print('%s: plate %d, %d colours' % (key, i, n))
    import sources
    tag = sources.PC_HEK_TAGS / PC_TAG
    if not tag.is_file():
        print('PC map cards skipped: %s not found (set HCE_GBA_PC_HEK_TAGS)' % tag)
        return 0
    import hek_bitmap
    plates = hek_bitmap.read_bitmap_tag(tag)
    print('PC HEK mp_map_grafix: %d plates' % len(plates))
    for key, index in PC_PLATES.items():
        if index >= len(plates):
            print('%s: plate %d missing in the PC tag' % (key, index))
            continue
        card, n = bake_map_card(cache, image=plates[index])
        pixel.save(card, out_path('menu/map_%s.png' % key))
        print('%s: PC plate %d, %d colours' % (key, index, n))
    return 0


if __name__ == '__main__':
    sys.exit(main())
