"""Flamethrower flipbooks from the user's PC flamethrower tags (normalized v5 dangercanyon copy).

Source chain (read exactly): weapon `weapons\\flamethrower\\flamethrower` -> trigger 0 ->
projectile `weapons\\flamethrower\\flame` (velocity 0.12 u/s, timer 1.3-8 s, danger radius 0.4,
collision radius 0.5, max range 16); its material responses -> `effects\\burning` (particles
`nozzle_flame` x2-3 r 0.10-0.18 and 0.15-0.25 on plate `burning flame` (9 frames, additive,
15 fps, 1 s life), `smoke` r 0.3-0.6 on `smoke warthog gun`), `effects\\flame char` (decal
`flame thrower char` + `burning flame` x10-15 r 0.15-0.30), `steam water flame`; the firing
effect `flame thrower jet` (`flash h flame`: `flash h pistol` seq 11-13 streaks r 0.3-0.7 and
0.1-0.2, `fp flash flame`: `flash h ar fp` seq 4-6 r 0.07-0.12). The flamethrower's own cloud
plate `weapons\\flamethrower\\bitmaps\\cloud fire` (60-frame fire->smoke cloud, 36x36 sprites)
is the body of the stream. All flame layers are framebuffer blend 3 (additive).

Behaviour reference: the Marathon 2 flamethrower (Aleph One, GPL) - a stream of short-lived
puffs spawned along the jet, each growing while fading from hot to smoke. Only the behaviour
is borrowed; every pixel here comes from the owned Halo plates.

Output: sprites/flame.png (288x112, <=32 colours, no partial alpha) + sprites/flame.json.
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from PIL import Image  # noqa: E402

import pixel  # noqa: E402
from common import out_path, weapon_cache, Timer  # noqa: E402
from bake_pickups import plate_to_cell, composite  # noqa: E402
from bake_decals import coverage_map, compose_cell, dither_pass  # noqa: E402

LIMIT = 32
W, H = 288, 112
TICK = 30

CLOUD = r'weapons\flamethrower\bitmaps\cloud fire'
BURNING = r'effects\particles\flash\bitmaps\burning flame'
PISTOL_FLASH = r'effects\particles\flash\bitmaps\flash h pistol'
AR_FLASH = r'effects\particles\flash\bitmaps\flash h ar fp'
CHAR_PLATE = r'effects\decals\bullet holes\bitmaps\impact flame thrower char'
CHAR_DECAL = r'effects\decals\bullet holes\flame thrower char'

# hot -> smoke colour ramps (luminance of the additive plate -> colour)
HOT = [(150, 30, 8), (235, 90, 15), (255, 165, 30), (255, 230, 120), (255, 252, 230)]
WARM = [(110, 22, 8), (210, 70, 12), (255, 130, 25), (255, 190, 70), (255, 235, 170)]
COOL = [(70, 18, 10), (160, 50, 12), (225, 95, 20), (240, 140, 50), (250, 190, 120)]
SMOKE = [(28, 24, 24), (50, 44, 42), (78, 68, 62), (110, 96, 86), (140, 124, 110)]
EMBER = (255, 120, 20)
CHAR = (18, 14, 12)
RESERVED = [(255, 252, 230), (255, 230, 120), (255, 165, 30), (235, 90, 15), (150, 30, 8), (50, 44, 42), CHAR, EMBER]


def ramp_fn(stops):
    def f(l):
        t = max(0.0, min(0.999, l)) * (len(stops) - 1)
        i = int(t); k = t - i
        a, b = stops[i], stops[i + 1]
        return tuple(int(a[j] + (b[j] - a[j]) * k) for j in range(3))
    return f


def mix_stops(a, b, t):
    return [tuple(int(x[j] + (y[j] - x[j]) * t) for j in range(3)) for x, y in zip(a, b)]


def plate_ramp(l, rgb=None):
    """Identity: the plate's own colour at its luminance (set rgb to apply a tag tint)."""
    return None


def stage_ramp(t):
    """Stream age 0..1: hot yellow-white -> orange-red -> smoke."""
    if t < 0.35:
        return ramp_fn(mix_stops(HOT, WARM, t / 0.35))
    if t < 0.7:
        return ramp_fn(mix_stops(WARM, COOL, (t - 0.35) / 0.35))
    return ramp_fn(mix_stops(COOL, SMOKE, (t - 0.7) / 0.3))


def fit(im, frac):
    """Pad a square-ish plate so its content spans `frac` of the cell after plate_to_cell."""
    im = im.convert('RGBA')
    side = int(max(im.size) / max(0.05, frac))
    pad = Image.new('RGBA', (side, side), (0, 0, 0, 0))
    pad.alpha_composite(im, ((side - im.width) // 2, (side - im.height) // 2))
    return pad


def frames_of(c, name, seq):
    return [f[0].convert('RGBA') for f in c.sprites(c.tag('bitm', name), seq)]


def place(canvas, cell, x, y):
    canvas.alpha_composite(cell, (x, y))


# ------------------------------------------------------------------ sequences
def stream_puffs(cloud, burning):
    """8 growing puffs, hot -> smoke: cloud fire frames spread across the 60-frame plate."""
    out = []
    for k in range(8):
        t = k / 7.0
        idx = int(round(t * 59))
        frac = 0.4 + 0.6 * t                        # grows from ~6 px to the full 16 px
        gain = 1.6 + 0.6 * t                        # late (smoke) frames are faint on the plate: lift them
        floor = 0.22 - 0.1 * t                      # ...and keep their sparse texels so the puff stays solid
        cell = plate_to_cell(fit(cloud[idx], frac), 16, gain=gain, floor=floor)
        if k < 3:
            # young puffs carry a bright tuft of the 'burning flame' plate (as authored)
            tuft = plate_to_cell(fit(burning[k * 3 % 9], 0.55), 16, gain=1.8, floor=0.35)
            cell = composite(cell, tuft)
        out.append(cell)
    return out


def nozzle_burst(cloud, burning, pistol, ar):
    """6 first-person nozzle bursts, 48x48: bright core, licking tongues, red jet streaks."""
    out = []
    for k in range(6):
        t = k / 5.0
        cell = Image.new('RGBA', (48, 48), (0, 0, 0, 0))
        # red/orange jet streaks (flash h flame) behind, laid horizontally
        streak = pistol[k % 3]
        # 'flash h flame' particle: tint lower bound dark blue -> upper white in the tag; applied as a multiplier
        s = plate_to_cell(fit(streak, 0.95), 48, gain=1.3, floor=0.25, ramp=lambda l, t=t: tuple(int(255 * l * c) for c in (0.6 + 0.4 * t, 0.6 + 0.4 * t, 1.0)))
        place(cell, s, 0, 0)
        # licking tongues: two burning-flame frames offset up/down
        for j, (dx, dy) in enumerate(((2, -6), (-3, 5))):
            tongue = plate_to_cell(fit(burning[(k + 3 * j) % 9], 0.8), 48, gain=1.6, floor=0.3)
            tmp = Image.new('RGBA', (48, 48), (0, 0, 0, 0)); tmp.alpha_composite(tongue, (dx, dy))
            cell = composite(cell, tmp)
        # hot core: cloud fire, brightest early
        core = plate_to_cell(fit(cloud[(k * 4) % 60], 0.55 + 0.15 * t), 48, gain=2.0 - 0.6 * t, floor=0.3)
        cell = composite(cell, core)
        # the fp star flash (flash h ar fp seq 4-6) on the first frames
        if k < 3:
            # 'fp flash flame': the AR star plate with the particle's grey tint (0.5) from the tag
            star = plate_to_cell(fit(ar[k % 3], 0.5), 48, gain=1.8, floor=0.4, ramp=lambda l: tuple(int(255 * l * 0.5) for _ in range(3)))
            cell = composite(cell, star)
        out.append(cell)
    return out


def third_person_stream(cloud, burning):
    """6 side-view stream segments 32x16: bright base at the left breaking into puffs to the right."""
    out = []
    for k in range(6):
        phase = k / 6.0
        cell = Image.new('RGBA', (32, 16), (0, 0, 0, 0))
        # four puffs travelling right; position = (slot + phase) along the stream
        for slot in range(4):
            u = (slot + phase) / 4.0          # 0 at the nozzle .. 1 at the tip
            if u >= 1.0:
                continue
            size = 6 + int(10 * u)            # px, grows along the stream
            idx = int(u * 59)
            puff = plate_to_cell(fit(cloud[idx], 0.95), size, gain=1.6 - 0.8 * u, floor=0.3)
            x = int(u * 26) - size // 2 + 3
            y = 8 - size // 2 + (1 if slot % 2 else -1) * int(u * 2)
            tmp = Image.new('RGBA', (32, 16), (0, 0, 0, 0)); tmp.alpha_composite(puff, (max(-size // 2, x), y))
            cell = composite(tmp, cell) if u > 0.5 else composite(cell, tmp)
        # the hot base tuft at the nozzle
        base = plate_to_cell(fit(burning[k % 9], 0.9), 8, gain=2.0, floor=0.3)
        tmp = Image.new('RGBA', (32, 16), (0, 0, 0, 0)); tmp.alpha_composite(base, (0, 4))
        cell = composite(cell, tmp)
        out.append(cell)
    return out


def char_decals(plate):
    """flame_char_16 / flame_char_32, each with 3 ordered-dither fade steps; step 0 carries embers."""
    out = {}
    for size in (16, 32):
        cov = coverage_map(plate, size, 'mark')
        for step_i, step in enumerate((1.0, 0.66, 0.33)):
            # the char decal is a plain double-multiply mark (no glow chain in the tag): no embers
            cell = compose_cell(size, mark=(cov, CHAR), step=step)
            out['flame_char_%d_f%d' % (size, step_i)] = cell
    return out


# ------------------------------------------------------------------ main
def main():
    c = weapon_cache('flamethrower')
    with Timer('flame plates'):
        cloud = frames_of(c, CLOUD, 0)
        burning = frames_of(c, BURNING, 0)
        pistol = [frames_of(c, PISTOL_FLASH, s)[0] for s in (11, 12, 13)]
        ar = [frames_of(c, AR_FLASH, s)[0] for s in (4, 5, 6)]
        char_plate = c.image(c.tag('bitm', CHAR_PLATE), 0).convert('RGBA')
    with Timer('flame cells'):
        stream = stream_puffs(cloud, burning)
        nozzle = nozzle_burst(cloud, burning, pistol, ar)
        tp = third_person_stream(cloud, burning)
        decals = char_decals(char_plate)
    cells = {}
    canvas = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    for i, im in enumerate(stream):
        cells['stream_%d' % i] = dict(x=i * 16, y=0, w=16, h=16); place(canvas, im, i * 16, 0)
    for i, im in enumerate(nozzle):
        cells['nozzle_%d' % i] = dict(x=i * 48, y=16, w=48, h=48); place(canvas, im, i * 48, 16)
    for i, im in enumerate(tp):
        cells['tp_stream_%d' % i] = dict(x=i * 32, y=64, w=32, h=16); place(canvas, im, i * 32, 64)
    x = 0
    for i in range(3):
        n = 'flame_char_16_f%d' % i
        cells[n] = dict(x=x, y=80, w=16, h=16); place(canvas, decals[n], x, 80); x += 16
    for i in range(3):
        n = 'flame_char_32_f%d' % i
        cells[n] = dict(x=x, y=80, w=32, h=32); place(canvas, decals[n], x, 80); x += 32
    with Timer('flame palette'):
        (final,), pal = pixel.quantise([canvas], LIMIT)
    pixel.save(final, out_path('sprites/flame.png'))

    # decal tag values
    import struct
    dt = c.tag('deca', CHAR_DECAL)
    f = c.fields('Decal')
    rd = lambda k, fmt: list(struct.unpack(fmt, c.read(dt.address + f[k], struct.calcsize(fmt))))
    decal_info = dict(tag=CHAR_DECAL, map=CHAR_PLATE, radius=rd('radius', '<2f'), lifetime_s=rd('lifetime', '<2f'),
                      decay_s=rd('decay time', '<2f'), intensity=rd('intensity', '<2f'),
                      blend='double multiply (bakes as opaque dark marks)', emissive=False,
                      fade_cells={'16': ['flame_char_16_f0', 'flame_char_16_f1', 'flame_char_16_f2'],
                                  '32': ['flame_char_32_f0', 'flame_char_32_f1', 'flame_char_32_f2']},
                      hot_step='none: the tag has no glow chain; f0/f1/f2 are coverage fade steps only',
                      source_effect=r'weapons\flamethrower\effects\flame char (decal + burning flame x10-15 r 0.15-0.30)')
    data = dict(
        image='sprites/flame.png', size=[W, H], colours=len(pixel.opaque_colours(final)), cells=cells,
        sequences=dict(stream=['stream_%d' % i for i in range(8)], nozzle=['nozzle_%d' % i for i in range(6)],
                       tp_stream=['tp_stream_%d' % i for i in range(6)]),
        decals=dict(flame_char=decal_info),
        timing=dict(stream_ticks_per_frame=4, stream_note='burning flame plate animates at 15 fps (2 ticks/frame); a puff lives 1 s (30 ticks) = 8 frames x ~4 ticks',
                    nozzle_ticks_per_frame=3, nozzle_note='flash h flame lifespan 0.5-1.0 s; 6 frames over ~18 ticks, loop while firing',
                    tp_stream_ticks_per_frame=2, tp_stream_note='phase-shifted puffs travelling along the jet; loop 6 frames'),
        world_scale=dict(stream_puff_radius_units=[0.10, 0.25], nozzle_radius_units=[0.3, 0.7], jet_velocity_units_per_s=0.12,
                         projectile_timer_s=[1.3, 8.0], danger_radius_units=0.4, collision_radius_units=0.5, max_range_units=16.0,
                         char_radius_units=[0.15, 0.30], note='16 px stream cell = one puff at r 0.25; 48 px nozzle cell = r ~0.7 at the fp marker depth; 32x16 tp segment = ~1.0 unit of jet'),
        sources=dict(cache=c.name, weapon=r'weapons\flamethrower\flamethrower', projectile=r'weapons\flamethrower\flame',
                     firing_effect=r'weapons\flamethrower\effects\flame thrower jet',
                     burn_effect=r'weapons\flamethrower\effects\burning (nozzle_flame particles on burning flame, smoke on smoke warthog gun)',
                     plates={'cloud fire': CLOUD + ' seq 0 (60 frames, 36x36)', 'burning flame': BURNING + ' seq 0 (9 frames)',
                             'jet streaks': PISTOL_FLASH + ' seq 11-13', 'fp star': AR_FLASH + ' seq 4-6', 'char': CHAR_PLATE},
                     blend='all flame layers framebuffer blend 3 (additive); baked as opaque luminance-weighted cells'),
        reference='frame order/growth follows the particle tags (radius animation, lifespan); no outside art or rules',
        colours_note='plates used as authored (cloud fire, burning flame, flash h pistol/ar fp); only tag tints applied (flash h flame blue->white, fp flash flame grey 0.5); no invented colour ramps',
        additive=dict(stream=True, nozzle=True, tp_stream=True, decals=False))
    out_path('sprites/flame.json').write_text(json.dumps(data, indent=2) + '\n')
    print('    flame.png %dx%d, %d colours, %d cells' % (W, H, data['colours'], len(cells)))
    return data


if __name__ == '__main__':
    main()
