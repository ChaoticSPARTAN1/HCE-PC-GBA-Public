"""Stable source sampling for the world palette, independent of render-only FX.

The player render dictionary adds directional clips after the original 32 rows.
Mounted particles and the mortar ribbon have their own protected/additive paths.
Adding those render inputs must not silently change terrain quantization.
"""
import hashlib
import json
from PIL import Image

SCHEMA = 'hce-gba-world-palette-basis-v1'
PLAYER_ROWS = 32
PLAYER_CELL = 96


def images(art):
    result = []
    for name, image in art.world_sprite_images():
        if name == 'vehicle_fx':
            continue
        if name.startswith('soldier_'):
            if image.width != 8 * PLAYER_CELL or image.height < PLAYER_ROWS * PLAYER_CELL:
                raise ValueError('World palette requires the complete source player base: ' + name)
            image = image.crop((0, 0, image.width, PLAYER_ROWS * PLAYER_CELL))
        result.append((name, image))
    return result


def streak_specs(art):
    specs, _ = art.streak_specs()
    return {name: spec for name, spec in specs.items() if name != 'wraith_mortar'}


def streak_swatches(art):
    colors = []
    for spec in streak_specs(art).values():
        colors += [spec['head']] * 24 + [color for color in spec['tail'][:2] for _ in range(12)]
    image = Image.new('RGBA', (len(colors), 1))
    image.putdata([tuple(color) + (255,) for color in colors])
    return image


def certificate(art, sprites):
    records = [dict(name=name, size=list(image.size),
                    rgba_sha256=hashlib.sha256(image.convert('RGBA').tobytes()).hexdigest())
               for name, image in sprites]
    swatches = streak_swatches(art)
    record = dict(schema=SCHEMA, player_rows=PLAYER_ROWS, player_cell=PLAYER_CELL,
                  source_images=records,
                  source_streak_rgba_sha256=hashlib.sha256(swatches.tobytes()).hexdigest(),
                  excluded_render_inputs=['vehicle_fx', 'wraith_mortar'],
                  rule='Source base player clips and standard sprites supply the median cut; mounted source colours are protected after world references are known; render assets are unchanged')
    record['identity'] = hashlib.sha256(json.dumps(record, sort_keys=True).encode()).hexdigest()
    return record
