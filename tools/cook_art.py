"""Cook original art (art/) into GBA formats: build/gen/art_data.c.

World sprites use the world palette written by cook_battle_creek.py. HUD,
font and viewmodels become 4bpp OBJ tiles with their own 16-colour banks.
Menu backgrounds become 8bpp Mode 4 bitmaps with their own palettes.
Missing art files fall back to simple placeholders so the ROM still builds.
"""
import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
ART = ROOT / 'art'
BAKED = ROOT / 'assets-local' / 'baked'   # baker output from the user's owned disc data; wins per file
OUT = ROOT / 'build' / 'gen'

TEAM_KEYS = {(255, 0, 255): 1, (192, 0, 192): 2, (128, 0, 128): 3}
SKY_GRADIENT = [(int(40 + 150 * t), int(80 + 140 * t), int(150 + 95 * t))
                for t in [i / 14 for i in range(15)]]
TEAM_RAMPS = [
    [(110, 170, 255), (60, 110, 220), (30, 60, 150), (15, 30, 80)],     # blue
    [(255, 110, 100), (210, 50, 40), (140, 25, 20), (70, 12, 10)],      # red
    [(130, 240, 110), (60, 180, 50), (30, 110, 25), (15, 55, 12)],      # green
    [(255, 220, 90), (215, 165, 30), (140, 100, 15), (70, 50, 8)],      # gold
]
# Pickup kind = index here; the first 10 equal the game's weapon ids (game.c W_*).
# Map placements name items by these tag stems (the PC fuel rod gun tag is plasma_cannon).
PICKUP_KINDS = ['pistol', 'assault rifle', 'sniper rifle', 'rocket launcher', 'needler', 'plasma rifle',
                'shotgun', 'plasma pistol', 'plasma_cannon', 'flamethrower',
                'frag grenade', 'plasma grenade', 'health pack', 'over shield', 'active camouflage']
WEAPONS = ['pistol', 'assault_rifle', 'sniper_rifle', 'rocket_launcher', 'needler', 'plasma_rifle',
           'shotgun', 'plasma_pistol', 'fuel_rod', 'flamethrower']
MENU_TEXT = [(255, 255, 255), (120, 220, 255), (150, 160, 170), (20, 30, 45), (255, 220, 90), (255, 90, 80)]


def load(path, size, placeholder):
    p = BAKED / path if (BAKED / path).is_file() else ART / path
    if p.is_file():
        im = Image.open(p).convert('RGBA')
        if im.size == size:
            return im, True
        print('warning: %s is %s, expected %s; using placeholder' % (path, im.size, size))
    im = Image.new('RGBA', size, (0, 0, 0, 0))
    placeholder(ImageDraw.Draw(im), size)
    return im, False


# ------------------------------------------------------------- placeholders
def ph_soldier(d, size):
    """Neutral placeholder: a plain team-coloured box figure per cell."""
    for row in range(5):
        for col in range(8):
            x, y = col * 24, row * 32
            if row == 4:
                d.rectangle([x + 2, y + 24, x + 21, y + 30], fill=(90, 100, 80, 255))
                continue
            d.rectangle([x + 6, y + 3, x + 17, y + 30], fill=(255, 0, 255, 255))
            d.rectangle([x + 6, y + 3, x + 17, y + 6], fill=(192, 0, 192, 255))
            d.rectangle([x + 6, y + 27, x + 17, y + 30], fill=(128, 0, 128, 255))


def ph_strip(colours):
    def f(d, size):
        for i, c in enumerate(colours):
            d.rectangle([i * 16 + 3, 5, i * 16 + 12, 11], fill=c + (255,))
    return f


def ph_effects(d, size):
    for i in range(8):
        r = 2 + i
        d.ellipse([i * 16 + 8 - r, 8 - r, i * 16 + 8 + r, 8 + r], fill=(255, 200 - i * 20, 60, 255))
    for i, c in enumerate([(255, 170, 60), (255, 170, 60), (90, 200, 255), (90, 200, 255), (255, 120, 220), (255, 120, 220), (255, 255, 200), (255, 255, 200)]):
        d.rectangle([i * 16 + 6, 22, i * 16 + 9, 25], fill=c + (255,))
    for i in range(8):
        d.rectangle([i * 16 + 6, 38, i * 16 + 9, 41], fill=(120, 160, 90, 255) if i < 2 else (200, 230, 255, 255))


def ph_hud(d, size):
    d.rectangle([0, 32, 31, 63], outline=(80, 200, 255, 255))
    for i in range(6):
        x = 32 + i * 16
        d.ellipse([x + 3, 35, x + 12, 44], outline=(80, 200, 255, 255))
    for i in range(10):
        d.text((i * 8, -1), str(i), fill=(160, 230, 255, 255))
    for i, c in enumerate([(80, 200, 255)] * 4 + [(90, 220, 120)] * 4):
        d.rectangle([i * 8, 9, i * 8 + 7, 14], fill=c + (255,) if i % 4 in (1,) else c + (255,))


def ph_weapon(colour):
    def f(d, size):
        d.polygon([(40, 63), (55, 30), (95, 22), (95, 63)], fill=colour + (255,))
        d.rectangle([60, 36, 72, 63], fill=(200, 170, 130, 255))
    return f


def ph_font(d, size):
    for i in range(96):
        ch = chr(32 + i)
        d.text(((i % 16) * 8, (i // 16) * 8 - 2), ch, fill=(255, 255, 255, 255))


def ph_bg(colour):
    def f(d, size):
        for y in range(size[1]):
            t = y / size[1]
            d.line([(0, y), (size[0], y)], fill=(int(colour[0] * (1 - t * .6)), int(colour[1] * (1 - t * .6)), int(colour[2] * (1 - t * .6)), 255))
        if size == (240, 160):
            d.text((90, 30), 'HCE+PC GBA', fill=(255, 255, 255, 255))
    return f


def find(path):
    """Baked file wins over authored art; None if neither exists."""
    for root in (BAKED, ART):
        if (root / path).is_file():
            return Image.open(root / path).convert('RGBA')
    return None


def regrid(im, cols, rows, cw, ch, ncw, nch):
    """Rescale every cell of a sheet to a new cell size (nearest), keeping layout."""
    out = Image.new('RGBA', (cols * ncw, rows * nch), (0, 0, 0, 0))
    for r in range(rows):
        for c in range(cols):
            cell = im.crop((c * cw, r * ch, c * cw + cw, r * ch + ch)).resize((ncw, nch), Image.NEAREST)
            out.paste(cell, (c * ncw, r * nch))
    return out


SOLDIER_W, SOLDIER_H = 32, 48    # cell; rows: idle, walk 1-4, fire, dead


def soldier_sheet(weapon):
    im = find('sprites/soldier_%s.png' % weapon)
    if im is not None and im.size == (8 * SOLDIER_W, 7 * SOLDIER_H):
        return im
    # Fallback: the older single sheet (idle, walk A, walk B, fire, dead) in the new layout.
    old = load('sprites/soldier.png', (192, 160), ph_soldier)[0]
    old = regrid(old, 8, 5, 24, 32, SOLDIER_W, SOLDIER_H)
    out = Image.new('RGBA', (8 * SOLDIER_W, 7 * SOLDIER_H), (0, 0, 0, 0))
    for new_row, old_row in enumerate([0, 1, 2, 1, 2, 3, 4]):
        out.paste(old.crop((0, old_row * SOLDIER_H, 8 * SOLDIER_W, (old_row + 1) * SOLDIER_H)), (0, new_row * SOLDIER_H))
    return out


def sized(path, size, cols, old_size, old_cell):
    im = find(path)
    if im is not None and im.size == size:
        return im
    if im is not None and im.size == old_size:
        return regrid(im, cols, 1, old_cell[0], old_cell[1], size[0] // cols, size[1])
    return Image.new('RGBA', size, (0, 0, 0, 0))


def pickups_sheet():
    """12 cells of 32x24: pistol, AR, sniper, RL, needler, PR, frag, plasma grenade,
    shotgun, plasma pistol, fuel rod, flamethrower. Older 8-cell sheets fill the first 8."""
    im = find('sprites/pickups.png')
    if im is not None and im.size == (384, 24):
        return im
    out = Image.new('RGBA', (384, 24), (0, 0, 0, 0))
    if im is not None and im.size == (256, 24):
        out.paste(im, (0, 0))
    elif im is not None and im.size == (128, 16):
        out.paste(regrid(im, 8, 1, 16, 16, 32, 24), (0, 0))
    return out


def world_sprite_images():
    """(name, image) pairs of world-space sprites, used for palette sampling."""
    out = [('soldier_' + w, soldier_sheet(w)) for w in WEAPONS]
    eff2 = find('sprites/effects2.png')
    out += [
        ('pickups', pickups_sheet()),
        ('effects2', eff2 if eff2 is not None and eff2.size == (128, 48) else Image.new('RGBA', (128, 48), (0, 0, 0, 0))),
        ('powerups', load('sprites/powerups.png', (64, 16), ph_strip([(240, 240, 240), (100, 255, 120), (160, 120, 255), (200, 170, 70)]))[0]),
        ('effects', load('sprites/effects.png', (128, 64), ph_effects)[0]),
        # glowing powerups (2 pulse frames each: health, overshield, camo, ammo)
        ('powerups_glow', sized('sprites/powerups_glow.png', (192, 24), 8, (128, 16), (16, 16))),
        # overshield shell overlay (8 facings x 2 pulses, 32x48, rows 0-1), shield / overshield
        # hit flares (16x16 at y 96) and overshield charge sparkles (16x16 at y 112)
        ('powerfx', sized('sprites/powerfx.png', (256, 144), 8, (256, 144), (32, 144))),
        # impact / explosion sequences (impacts.json): frag and plasma grenade blasts, dirt column, clods, ...
        ('impacts', sized('sprites/impacts.png', (256, 288), 8, (256, 288), (32, 288))),
        # needler supercombine blast (8 frames of 32x32, then pops and shards; supercombine.json)
        ('supercombine', sized('sprites/supercombine.png', (256, 48), 8, (256, 48), (32, 48))),
        # surface decals (decals.json): bullet holes, burns, scorches; 3 ordered-dither fade steps each
        ('decals', sized('sprites/decals.png', (256, 112), 8, (256, 112), (32, 112))),
    ]
    return out


# ------------------------------------------------------------------ streaks
# Oriented streaks (render.arm.c render_streak): one record per type, in this
# order (game.c uses the ST_* defines). sprites/streaks.json from the baker
# (head colour, tail gradient, length, width in world units) wins per field;
# these built-in values stand in until it exists.
STREAK_TYPES = [('AR', 'ar_tracer'), ('PISTOL', 'pistol_tracer'), ('SNIPER', 'sniper_trail'), ('ROCKET', 'rocket'),
                ('PLASMA_RIFLE', 'plasma_rifle_bolt'), ('PLASMA_PISTOL', 'plasma_pistol_bolt'), ('OVERCHARGE', 'overcharge_bolt'),
                ('NEEDLE', 'needle'), ('FUELROD', 'fuel_rod_bolt'), ('FLAME', 'flame'), ('PELLET', 'shotgun_pellet'),
                ('FRAG', 'frag_trail'), ('PNADE', 'plasma_grenade')]
STREAK_DEFAULTS = {
    'ar_tracer': dict(head=(255, 240, 170), tail=[(255, 200, 90), (200, 130, 50), (110, 70, 30)], length=0.45, width=0.03),
    'pistol_tracer': dict(head=(255, 240, 200), tail=[(255, 230, 170), (200, 170, 110), (90, 70, 40)], length=0.35, width=0.03),
    'sniper_trail': dict(head=(255, 255, 255), tail=[(210, 225, 255), (150, 170, 220), (90, 100, 140)], length=1.5, width=0.05),
    'rocket': dict(head=(255, 230, 150), tail=[(255, 170, 60), (150, 140, 130), (90, 90, 90)], length=1.5, width=0.12),
    'plasma_rifle_bolt': dict(head=(190, 255, 255), tail=[(80, 200, 255), (40, 120, 255), (20, 50, 160)], length=0.5, width=0.1),
    'plasma_pistol_bolt': dict(head=(120, 255, 130), tail=[(60, 230, 90), (20, 150, 60), (10, 70, 40)], length=0.3, width=0.08),
    'overcharge_bolt': dict(head=(220, 255, 230), tail=[(100, 255, 140), (40, 200, 90), (20, 110, 50)], length=0.7, width=0.22),
    'needle': dict(head=(255, 120, 240), tail=[(255, 80, 220), (200, 50, 190), (110, 30, 120)], length=0.35, width=0.05),
    'fuel_rod_bolt': dict(head=(170, 255, 110), tail=[(110, 255, 60), (60, 190, 30), (30, 100, 20)], length=0.8, width=0.18),
    'flame': dict(head=(255, 220, 90), tail=[(255, 150, 30), (210, 60, 10), (70, 40, 35)], length=0.45, width=0.35),
    'shotgun_pellet': dict(head=(255, 230, 180), tail=[(230, 200, 140), (150, 120, 70), (60, 45, 25)], length=0.2, width=0.025),
    # grenades (no baked streak types: CE draws a smoke contrail on the frag, a glow on the plasma grenade)
    'frag_trail': dict(head=(200, 200, 190), tail=[(170, 170, 165), (120, 120, 118), (70, 70, 70)], length=1.0, width=0.06),
    'plasma_grenade': dict(head=(225, 240, 255), tail=[(110, 170, 255), (50, 100, 255), (20, 40, 160)], length=0.8, width=0.14),
}
# Glowing types get a rim (edge pixels in the first tail colour, core in the
# head colour); fade = the tail fraction (of 256) that dithers out.
STREAK_GLOW = {'plasma_rifle_bolt', 'plasma_pistol_bolt', 'overcharge_bolt', 'needle', 'fuel_rod_bolt', 'plasma_grenade'}
STREAK_FADE = {'sniper_trail': 0, 'rocket': 150, 'flame': 190, 'needle': 200, 'ar_tracer': 80, 'pistol_tracer': 80, 'frag_trail': 170}
STREAK_BRIGHT_HEAD = {'rocket'}
# Tracers are drawn over a whole tick of travel (several units): keep their
# gradient near the bright stops so the line does not go dark olive at once.
STREAK_BIAS = {'ar_tracer': 2.5, 'pistol_tracer': 2.0, 'shotgun_pellet': 2.0, 'sniper_trail': 1.5}
STREAK_MIN_LENGTH = {'rocket': 2.0, 'needle': 0.3}   # smoke trail and shard must read at 120x80 (world units)
STREAK_MIN_WIDTH = {'rocket': 0.1, 'flame': 0.25}   # world widths below these read as hairlines at 120x80


def streak_specs():
    """{name: dict(head, tail, length, width)}, and which names came from the bake."""
    out = {k: dict(v) for k, v in STREAK_DEFAULTS.items()}
    baked = []
    path = BAKED / 'sprites' / 'streaks.json'
    if path.is_file():
        try:
            data = json.loads(path.read_text())
        except ValueError:
            data = {}
        table = data.get('streaks', data) if isinstance(data, dict) else {}
        for name, spec in table.items():
            if name not in out or not isinstance(spec, dict):
                continue
            o = out[name]
            head = spec.get('head') or spec.get('head_colour') or spec.get('head_rgb')
            tail = spec.get('tail') or spec.get('tail_gradient') or spec.get('gradient')
            if head and len(head) >= 3:
                o['head'] = tuple(int(c) for c in head[:3])
            if tail and all(len(c) >= 3 for c in tail):
                o['tail'] = [tuple(int(v) for v in c[:3]) for c in tail]
            for k in ('length', 'width'):
                if isinstance(spec.get(k), (int, float)) and spec[k] > 0:
                    o[k] = float(spec[k])
            baked.append(name)
    return out, baked


def streak_swatches():
    """One image of every streak colour, for the world palette's saturated block."""
    specs, _ = streak_specs()
    cols = []
    for sp in specs.values():
        cols += [sp['head']] * 24 + [c for c in sp['tail'][:2] for _ in range(12)]
    im = Image.new('RGBA', (len(cols), 1))
    im.putdata([c + (255,) for c in cols])
    return im


def streak_gradient(spec, n=8, bias=1.0):
    """n colours head -> tail: the head, then the tail stops spread over the rest
    (bias > 1 stays near the first stops longer)."""
    stops = spec['tail']
    out = [tuple(spec['head'])]
    for i in range(1, n):
        pos = ((i - 1) / max(1, n - 2)) ** bias * (len(stops) - 1)
        k = min(len(stops) - 2, int(pos)) if len(stops) > 1 else 0
        f = pos - k if len(stops) > 1 else 0.0
        a, b = stops[k], stops[min(len(stops) - 1, k + 1)]
        out.append(tuple(int(round(a[j] + (b[j] - a[j]) * f)) for j in range(3)))
    return out


# ------------------------------------------------------------------ helpers
def bgr555(c):
    r, g, b = c[:3]
    return ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3)


def make_bank(images, limit=15):
    """Shared 16-colour bank for a set of images; index 0 transparent."""
    colours = []
    for im in images:
        for r, g, b, a in im.getdata():
            if a and (r, g, b) not in colours:
                colours.append((r, g, b))
    if len(colours) > limit:
        merged = Image.new('RGB', (len(colours), 1)); merged.putdata(colours)
        q = merged.quantize(colors=limit, method=Image.Quantize.MEDIANCUT)
        p = q.getpalette()
        colours = [tuple(p[i * 3:i * 3 + 3]) for i in range(limit)]
    return colours


def index_of(bank, rgb):
    best, bi = 1 << 30, 0
    for i, c in enumerate(bank):
        d = sum((a - b) ** 2 for a, b in zip(c, rgb))
        if d < best:
            best, bi = d, i
    return bi + 1


def meter_record(j, present):
    """[source, flags, empty, band1..band4] for hud.c: source 0 none, 1 heat,
    2 battery (fill = battery left, i.e. Halo's inverted age), 3 charge; flags
    bit 0 = flash at overheat. Each band's lit colour is lerp(min, max) at the
    band's fill position times the tint, as the baked gauge json describes."""
    if not present:
        return [0] * 7
    j = j or {}

    def col(v, d):
        if isinstance(v, str) and v.startswith(chr(35)):
            return tuple(int(v[i:i + 2], 16) for i in (1, 3, 5))
        if isinstance(v, (list, tuple)) and len(v) >= 3:
            return tuple(int(c) for c in v[:3])
        if isinstance(v, dict) and 'rgb' in v:
            return col(v['rgb'], d)
        return d
    src = str(j.get('source', 'heat')).lower()
    srcs = {'heat': 1, 'battery': 2, 'charge': 3}
    fl = j.get('flags', [])
    if isinstance(fl, dict):
        flags = ' '.join(k for k, v in fl.items() if v)
    elif isinstance(fl, (list, tuple)):
        flags = ' '.join(str(x) for x in fl)
    else:
        flags = str(fl)
    lo, hi = col(j.get('min'), (90, 200, 255)), col(j.get('max'), (255, 70, 40))
    tint = col(j.get('tint'), (255, 255, 255))
    bands = []
    for b in range(4):
        t = b / 3
        bands.append(bgr555(tuple(min(255, int((lo[k] + (hi[k] - lo[k]) * t) * tint[k] / 255)) for k in range(3))))
    return [next((v for k, v in srcs.items() if k in src), 1), 1 if 'flash' in flags.lower() else 0,
            bgr555(col(j.get('empty'), (40, 40, 48)))] + bands


def tiles_4bpp(im, bank, x0, y0, w, h, meter=None):
    """Row-major 8x8 tiles of a region, 4bpp packed as u32 words. Opaque pixels
    where the meter image's red channel is 1..4 take bank entries 12..15."""
    words = []
    px = im.load()
    mp = meter.load() if meter is not None else None
    for ty in range(h // 8):
        for tx in range(w // 8):
            for y in range(8):
                word = 0
                for x in range(8):
                    r, g, b, a = px[x0 + tx * 8 + x, y0 + ty * 8 + y]
                    v = index_of(bank, (r, g, b)) if a else 0
                    if a and mp is not None:
                        m = mp[x0 + tx * 8 + x, y0 + ty * 8 + y]
                        if m[3] and 1 <= m[0] <= 4:
                            v = 11 + m[0]
                    word |= v << (x * 4)
                words.append(word)
    return words


class CWriter:
    def __init__(self):
        self.parts, self.header = [], []

    def array(self, ctype, name, values, per_line=16):
        self.parts.append('const %s %s[%d] __attribute__((aligned(4))) = {' % (ctype, name, len(values)))
        for i in range(0, len(values), per_line):
            self.parts.append('  ' + ','.join(str(v) for v in values[i:i + per_line]) + ',')
        self.parts.append('};')
        self.header.append('extern const %s %s[%d];' % (ctype, name, len(values)))

    def define(self, name, value):
        self.header.append('#define %s %s' % (name, value))


def bitmap_8bpp(images, reserve):
    """Quantise images to one palette of 256-len(reserve) colours + reserve."""
    n = 256 - len(reserve)
    w = sum(im.width for im in images); h = max(im.height for im in images)
    sheet = Image.new('RGB', (w, h))
    x = 0
    for im in images:
        sheet.paste(im.convert('RGB'), (x, 0)); x += im.width
    q = sheet.quantize(colors=n, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[:n * 3]
    palette = [tuple(pal[i * 3:i * 3 + 3]) for i in range(len(pal) // 3)]
    while len(palette) < n:
        palette.append((0, 0, 0))
    out = []
    x = 0
    for im in images:
        part = q.crop((x, 0, x + im.width, im.height)); x += im.width
        out.append(list(part.getdata()))
    return palette + reserve, out


def ar_screen(w):
    """Assault rifle ammo/compass screen (optional bake): weapons/assault_rifle_screen.json
    (idle/fire positions of the two digits and the arrow in the 240x160 frame, cell
    sizes, LCD colours), assault_rifle_digits.png (glyphs 0-9 in a row) and
    assault_rifle_arrow.png (N rotations in a row). Cooked as 4bpp tiles in one
    OBJ bank (<= 3 colours); hud.c streams the shown glyphs into a 3-cell block.
    Absent or unreadable: AR_SCREEN 0 and hud.c draws nothing."""
    jp = BAKED / 'weapons' / 'assault_rifle_screen.json'
    dg, ar = find('weapons/assault_rifle_digits.png'), find('weapons/assault_rifle_arrow.png')
    try:
        if not jp.is_file() or dg is None or ar is None:
            raise ValueError('not baked')
        j = json.loads(jp.read_text())

        def pick(d, *names, default=None):
            for n in names:
                if isinstance(d, dict) and n in d:
                    return d[n]
            return default

        def xy(v):
            if isinstance(v, dict):
                return int(round(v.get('x', 0))), int(round(v.get('y', 0)))
            return int(round(v[0])), int(round(v[1]))
        dcell = pick(j, 'digit_cell', 'digit_size', 'digit', default=None)
        dw, dh = xy(dcell) if dcell is not None else (dg.width // 10, dg.height)
        nrot = int(pick(j, 'arrow_frames', 'arrow_rotations', 'rotations', default=0)) or max(1, ar.width // ar.height)
        acell = pick(j, 'arrow_cell', 'arrow_size', default=None)
        aw, ah = xy(acell) if acell is not None else (ar.width // nrot, ar.height)
        pos = []
        for state in ('idle', 'fire'):
            st = pick(pick(j, 'frames', 'positions', default={}), state, default=None) or pick(j, state, default=None) or {}
            digs = pick(st, 'digits', 'digit', default=None)
            if digs is None:
                digs = [pick(st, 'digit0', 'tens'), pick(st, 'digit1', 'ones')]
            digs = [d.get('box', d) if isinstance(d, dict) else d for d in digs]   # baked: {'role', 'corners', 'box'}
            arrow = pick(st, 'arrow', 'compass')
            arrow = arrow.get('box', arrow) if isinstance(arrow, dict) else arrow
            (d0x, d0y), (d1x, d1y), (axx, ayy) = xy(digs[0]), xy(digs[1]), xy(arrow)
            pos += [d0x, d0y, d1x, d1y, axx, ayy]
        if max(dw, dh, aw, ah) > 16:
            raise ValueError('cells larger than 16 px')
        cols = pick(j, 'colors', 'colours', 'lcd_colors', 'lcd', default=None)
        imgs = [dg, ar]
        bank = make_bank(imgs, limit=3)
        if isinstance(cols, dict):                # LCD colours: the glyph inks (the screen backing is in the viewmodel)
            cols = [cols[k] for k in ('digit', 'arrow', 'outline') if k in cols]
        if isinstance(cols, (list, tuple)) and cols and all(isinstance(c, (list, tuple)) for c in cols):
            bank = [tuple(int(v) for v in c[:3]) for c in cols[:3]]

        def cell_size(cw, ch):        # OBJ shape/size covering the cell (8 or 16 px sides)
            tw, th = (8 if cw <= 8 else 16), (8 if ch <= 8 else 16)
            return tw, th
        dtw, dth = cell_size(dw, dh); atw, ath = cell_size(aw, ah)

        def glyphs(im, n, cw, ch, tw, th):
            out = []
            for i in range(n):
                cellim = Image.new('RGBA', (tw, th), (0, 0, 0, 0))
                cellim.paste(im.crop((i * cw, 0, i * cw + cw, ch)), (0, 0))
                out += tiles_4bpp(cellim, bank, 0, 0, tw, th)
            return out
        dt = glyphs(dg, 10, dw, dh, dtw, dth); at = glyphs(ar, nrot, aw, ah, atw, ath)
        shape = lambda tw, th: (0 if tw == th else 1 if tw > th else 2, 0 if tw * th <= 64 else 1 if tw * th == 256 else 0)
        dsh, dsz = shape(dtw, dth); ash, asz = shape(atw, ath)
        w.define('AR_SCREEN', 1)
        w.define('AR_DIGIT_TILES', dtw * dth // 64); w.define('AR_ARROW_TILES', atw * ath // 64)
        w.define('AR_DIGIT_SHAPE', dsh); w.define('AR_DIGIT_SIZE', dsz)
        w.define('AR_ARROW_SHAPE', ash); w.define('AR_ARROW_SIZE', asz)
        w.define('AR_ARROW_ROTS', nrot)
        w.array('unsigned int', 'ar_digit_tiles', dt, 8)
        w.array('unsigned int', 'ar_arrow_tiles', at, 8)
        w.array('short', 'ar_screen_pos', pos)            # idle: d0 x,y, d1 x,y, arrow x,y; then fire
        w.array('unsigned short', 'ar_screen_pal', [0] + [bgr555(c) for c in bank] + [0] * (15 - len(bank)))
        print('ar screen: %dx%d digits, %d arrow rotations %dx%d' % (dw, dh, nrot, aw, ah))
        return True
    except (ValueError, KeyError, TypeError, IndexError) as e:
        w.define('AR_SCREEN', 0)
        print('ar screen: off (%s)' % e)
        return False


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    w = CWriter()
    report = {}

    # ---- world sprites into the world palette
    wp = json.loads((OUT / 'world_palette.json').read_text())
    palette = [tuple(c) for c in wp]
    meta = OUT / 'world_palette_meta.json'
    tex0 = json.loads(meta.read_text()).get('tex0', 32) if meta.is_file() else 32   # skip the unlit sky range
    cache = {}

    def nearest(rgb):
        if rgb in cache:
            return cache[rgb]
        best, bi = 1 << 30, tex0
        for i in range(tex0, 256):
            pr, pg, pb = palette[i]
            d = 2 * (pr - rgb[0]) ** 2 + 4 * (pg - rgb[1]) ** 2 + 3 * (pb - rgb[2]) ** 2
            if d < best:
                best, bi = d, i
        cache[rgb] = bi
        return bi

    for name, im in world_sprite_images():
        data = []
        for r, g, b, a in im.getdata():
            if not a:
                data.append(0)
            elif (r, g, b) in TEAM_KEYS:
                data.append(TEAM_KEYS[(r, g, b)])
            else:
                data.append(nearest((r, g, b)))
        w.array('unsigned char', 'spr_' + name, data, 32)
        w.define('SPR_%s_W' % name.upper(), im.width)
    # Seated riders (tools/bake/bake_soldier_seated.py): 8 facings x 8 seat poses, 32x48. Not a
    # palette input (world_sprite_images feeds the map cook's palette): the soldier sheets' colours
    # are already there, so this sheet takes the nearest entries and never forces a world re-cook.
    seated = find('sprites/soldier_seated.png')
    if seated is None or seated.size != (256, 384):
        seated = Image.new('RGBA', (256, 384), (0, 0, 0, 0))
    data = [0 if not a else TEAM_KEYS[(r, g, b)] if (r, g, b) in TEAM_KEYS else nearest((r, g, b)) for r, g, b, a in seated.getdata()]
    w.array('unsigned char', 'spr_soldier_seated', data, 32)
    w.define('SPR_SOLDIER_SEATED_W', seated.width)
    # seated rows: how far below the seat marker each row's ground line is (world Q8)
    sj = ROOT / 'assets-local' / 'baked' / 'sprites' / 'soldier_seated.json'
    rows = json.loads(sj.read_text())['rows'] if sj.is_file() else []
    w.array('short', 'seated_lift8', [int(round(r['lift'] * 256)) for r in rows] or [0] * 8, 8)

    # Active camo: the refracted scene times the globals tint (sprites/powerfx.json
    # camo.tint), as a map from palette index to the nearest index of the tinted colour.
    tint = (215, 214, 233)
    try:
        tint = tuple(json.loads((BAKED / 'sprites' / 'powerfx.json').read_text())['camo']['tint'])
    except (OSError, KeyError, ValueError, TypeError):
        pass
    w.array('unsigned char', 'camo_tint', [nearest(tuple(c * t // 255 for c, t in zip(palette[i], tint))) for i in range(256)], 32)
    report['camo_tint'] = list(tint)

    # ---- impact decals and debris (sprites/decals.json, sprites/impacts.json). Kinds in
    # this order (game.c DC_*): fade cells f0 (full), f1 (2/3), f2 (1/3) per state.
    decal_kinds = [('BULLET_DIRT', 'bullet_dirt', 'mark'), ('BULLET_STONE', 'bullet_stone', 'mark'),
                   ('BULLET_METAL', 'bullet_metal', 'mark'), ('NEEDLE', 'needle_mark', 'mark'),
                   ('PLASMA', 'plasma_burn', 'hot'), ('PLASMA_GREEN', 'plasma_green_burn', 'hot'),
                   ('OVERCHARGE', 'overcharge_burn', 'hot'), ('FUELROD', 'fuelrod_scorch', 'hot'),
                   ('EXPLOSION', 'explosion_scorch', 'mark'), ('PNADE', 'plasma_grenade_scorch', 'hot'),
                   ('FLAME', 'flame_char', 'mark')]
    try:
        dj = json.loads((BAKED / 'sprites' / 'decals.json').read_text())
    except (OSError, ValueError):
        dj = {}
    dinfo, dtime = [], []
    for i, (cname, key, first) in enumerate(decal_kinds):
        d = (dj.get('decals') or {}).get(key) or {}
        cells = dj.get('cells') or {}
        fc = d.get('fade_cells') or {}
        rec = []
        for state in (first, 'cool' if first == 'hot' else first):
            names = fc.get(state) or []
            for f in range(3):
                c = cells.get(names[f]) if f < len(names) else None
                rec += [c['x'], c['y']] if c else [0, 0]
        sz = (d.get('size') or [8, 8])[0]
        rw = d.get('radius_world') or [0.1, 0.1]
        dinfo += rec + [sz, int(round((rw[0] + rw[1]) / 2 * 256))]
        life = (d.get('lifetime_s') or [180, 180])[0]
        decay = (d.get('decay_s') or [20, 20])[0]
        glow = max([g.get('lifetime_s', [0])[0] for g in d.get('glow') or []] or [0])
        dtime += [int(life * 30), max(1, int(decay * 30)), int(glow * 30)]
        w.define('DC_%s' % cname, i)
    w.define('DC_KINDS', len(decal_kinds))
    w.array('unsigned short', 'decal_info', dinfo, 14)   # per kind: hot/mark f0..f2 x,y, cool f0..f2 x,y, cell size, radius Q8
    w.array('unsigned short', 'decal_time', dtime, 3)    # per kind: lifetime, decay (fade) and glow (hot) ticks
    impact_seqs = ['plasma_splash', 'pp_impact', 'bullet_sparks', 'bullet_dust', 'overcharge_impact', 'dirt_puff',
                   'dust_kick', 'metal_sparks', 'water_ripple', 'water_splash', 'dirt_clods', 'explosion_column',
                   'grenade_dust', 'rocket_explosion', 'fuelrod_explosion']
    try:
        ij = json.loads((BAKED / 'sprites' / 'impacts.json').read_text())
    except (OSError, ValueError):
        ij = {}
    iseq = []
    for i, name in enumerate(impact_seqs):
        seq = (ij.get('sequences') or {}).get(name) or []
        c = (ij.get('cells') or {}).get(seq[0]) if seq else None
        hz = (ij.get('frame_rate_hz') or {}).get(name, 15)
        iseq += [c['x'], c['y'], c['w'], len(seq) | (max(1, int(round(30.0 / hz))) << 8)] if c else [0, 0, 16, 1 | (2 << 8)]
        w.define('IM_%s' % name.upper(), i)
    w.array('unsigned short', 'impact_seq', iseq, 4)     # per sequence: x, y, cell size, frames | ticks per frame << 8
    report['decal_kinds'] = len(decal_kinds)

    # ---- streak styles: 16 bytes per type. 0-7 palette indices head -> tail,
    # 8 rim (0 = none), 9 fade (tail fraction of 256 that dithers out),
    # 10/11 head/tail width (world Q8), 12-13 length (world Q8), 14 flags (1 baked), 15 pad.
    specs, baked_streaks = streak_specs()
    rec = []
    for i, (enum, name) in enumerate(STREAK_TYPES):
        sp = specs[name]
        if name in STREAK_BRIGHT_HEAD:            # the hull is ~1 px at 120x80: lead with the hot exhaust
            sp = dict(sp, head=tuple(min(255, int(c * 1.1 + 40)) for c in sp['tail'][0]))
        cols = [nearest(c) for c in streak_gradient(sp, bias=STREAK_BIAS.get(name, 1.0))]
        width = max(sp['width'], STREAK_MIN_WIDTH.get(name, 0.0))
        wh = max(1, min(255, int(round(width * 256))))
        wt = max(1, wh // 3)
        ln = max(16, min(65535, int(round(max(sp['length'], STREAK_MIN_LENGTH.get(name, 0.0)) * 256))))
        rim = nearest(sp['tail'][0]) if name in STREAK_GLOW else 0
        rec += cols + [rim, STREAK_FADE.get(name, 128), wh, wt, ln & 255, ln >> 8, 1 if name in baked_streaks else 0, 0]
        w.define('ST_' + enum, i)
    w.array('unsigned char', 'streak_style', rec, 16)
    w.define('STREAK_REC', 16)
    w.define('STREAK_TYPES', len(STREAK_TYPES))
    w.define('STREAK_BAKED', len(baked_streaks))
    report['streaks'] = len(baked_streaks) > 0

    # ---- HUD: common tiles stay resident; each weapon's icon (2 tiles), reticle (4)
    # and on-target reticle (4) are a 10-tile block loaded on weapon change (hud.c).
    hud = find('hud/hud.png')
    real = hud is not None and hud.width == 128 and hud.height in (64, 96, 112, 128)   # the sheet grows downwards
    if not real:
        hud = load('hud/hud.png', (128, 64), ph_hud)[0]
    if hud.height < 128:
        pad = Image.new('RGBA', (128, 128), (0, 0, 0, 0)); pad.paste(hud, (0, 0)); hud = pad
    report['hud'] = real
    layout_path = BAKED / 'hud' / 'hud.json' if (BAKED / 'hud' / 'hud.png').is_file() else ART / 'hud' / 'hud.json'
    layout = json.loads(layout_path.read_text()) if layout_path.is_file() and real else {}
    layout = dict(layout.get('elements', layout))
    aliases = {'slash': 'digit_slash', 'shield_l': 'shield_left', 'shield_r': 'shield_right',
               'health_l': 'health_left', 'health_r': 'health_right', 'frag': 'grenade_frag',
               'plasma_nade': 'grenade_plasma', 'radar': 'motion_tracker'}
    for ours, theirs in aliases.items():
        if theirs in layout:
            layout[ours] = layout[theirs]
    default = {'digits': [0, 0, 96, 8], 'slash': [80, 0, 8, 8], 'shield_l': [0, 8, 8, 8], 'shield_full': [8, 8, 8, 8],
               'shield_empty': [16, 8, 8, 8], 'shield_r': [24, 8, 8, 8], 'health_l': [32, 8, 8, 8], 'health_full': [40, 8, 8, 8],
               'health_empty': [48, 8, 8, 8], 'health_r': [56, 8, 8, 8], 'frag': [0, 16, 8, 8], 'plasma_nade': [8, 16, 8, 8],
               'radar': [0, 32, 32, 32]}
    for i, n in enumerate(WEAPONS):
        default['icon_' + n] = [16 + i * 16, 16, 16, 8]
        default['reticle_' + n] = [32 + i * 16, 32, 16, 16]
        default['reticle_%s_hit' % n] = [32 + i * 16, 48, 16, 16]
    for n in WEAPONS:                         # weapons the sheet lacks reuse the pistol's art
        for k in ('icon_' + n, 'reticle_' + n, 'reticle_%s_hit' % n):
            if k not in default:
                default[k] = default[k.replace(n, 'pistol')]
    rects = {}
    for k, v in default.items():
        r = layout.get(k, v)
        if isinstance(r, dict):
            r = [r.get('x', v[0]), r.get('y', v[1]), r.get('w', v[2]), r.get('h', v[3])]
        rects[k] = r
    # digits: allow per-digit rects or one strip
    if 'digits' not in layout and all(('digit_%d' % i) in layout for i in range(10)):
        rects['digits'] = None
    hud_bank = make_bank([hud])
    tiles = []
    offsets = {}
    per_weapon = {}
    for key in sorted(rects):
        r = rects[key]
        if key.startswith('icon_') or key.startswith('reticle_'):
            x, y, ww, hh = r
            per_weapon[key] = tiles_4bpp(hud, hud_bank, x, y, ww, hh)
            continue
        if key == 'digits':
            offsets['digits'] = len(tiles) // 8
            for i in range(10):
                rr = layout.get('digit_%d' % i)
                if rr is not None:
                    rr = [rr['x'], rr['y'], rr['w'], rr['h']] if isinstance(rr, dict) else rr
                else:
                    rr = [r[0] + i * 8, r[1], 8, 8] if r else [i * 8, 0, 8, 8]
                tiles += tiles_4bpp(hud, hud_bank, rr[0], rr[1], 8, 8)
            continue
        x, y, ww, hh = r
        offsets[key] = len(tiles) // 8
        tiles += tiles_4bpp(hud, hud_bank, x, y, ww, hh)
    w.array('unsigned int', 'obj_hud_tiles', tiles, 8)
    w.array('unsigned short', 'obj_hud_pal', [0] + [bgr555(c) for c in hud_bank] + [0] * (15 - len(hud_bank)))
    # Shield bar layers as palette banks over the same tiles (no extra tiles:
    # the text strips need them). CE draws overshield layer i (vitality - i,
    # clamped) over the bar in a fixed colour: layer 1 red, layer 2 green; the
    # baker's shield_oc1/oc2_full pieces give the pixels, mapped onto the
    # shield_full tile's palette indices. Bank 3: low-shield flash on the empty
    # segments (hud/shield_colors.json background_flashing).
    base_pal = [0] + [bgr555(c) for c in hud_bank] + [0] * (15 - len(hud_bank))
    hpx = hud.load()

    def remap(src_rect, dst_rect, rgb_fallback):
        pal = list(base_pal)
        x0, y0 = dst_rect[0], dst_rect[1]
        votes = {}
        for yy in range(8):
            for xx in range(8):
                d = hpx[x0 + xx, y0 + yy]
                if not d[3]:
                    continue
                i = index_of(hud_bank, d[:3])
                if src_rect:
                    sp = hpx[src_rect[0] + xx, src_rect[1] + yy]
                    c = sp[:3] if sp[3] else None
                else:
                    lum = max(d[:3]) / 255.0
                    c = tuple(int(v * (0.35 + 0.65 * lum)) for v in rgb_fallback)
                if c:
                    votes.setdefault(i, []).append(c)
        for i, cs in votes.items():
            pal[i] = bgr555(max(set(cs), key=cs.count))
        return pal
    oc = []
    for name, rgb in (('shield_oc1_full', (255, 0, 0)), ('shield_oc2_full', (0, 255, 0))):
        r = layout.get(name)
        if isinstance(r, dict):
            r = [r['x'], r['y'], r['w'], r['h']]
        oc += remap(r, rects['shield_full'], rgb)
    flash = (255, 85, 43)
    sc = BAKED / 'hud' / 'shield_colors.json'
    if sc.is_file():
        try:
            flash = tuple(json.loads(sc.read_text())['hud']['cyborg_mp']['flash']['background_flashing']['rgb'])
        except (KeyError, ValueError, TypeError):
            pass
    oc += remap(None, rects['shield_empty'], flash)
    w.array('unsigned short', 'hud_shield_layer_pal', oc)   # 3 banks of 16: overshield layer 1, layer 2, low-shield flash
    report['shield_layers'] = bool(layout.get('shield_oc1_full'))
    for k, v in offsets.items():
        w.define('HUD_T_%s' % k.upper(), v)
    wt = []
    for n in WEAPONS:                         # [weapon][icon 2, reticle 4, reticle_hit 4] tiles
        wt += per_weapon['icon_' + n] + per_weapon['reticle_' + n] + per_weapon['reticle_%s_hit' % n]
    w.array('unsigned int', 'obj_hud_wpn_tiles', wt, 8)
    w.define('HUD_WPN_TILES', 10)
    # Kill-feed icons (16x8, 2 tiles each) after the 10 weapon icons; missing ones stay blank.
    kill_names = ['kill_melee', 'kill_frag', 'kill_plasma_stick', 'kill_explosion', 'kill_fall', 'kill_suicide', 'kill_headshot']
    kt = []
    for k in kill_names:
        r = layout.get(k)
        if isinstance(r, dict):
            kt += tiles_4bpp(hud, hud_bank, r['x'], r['y'], 16, 8)
        else:
            kt += [0] * 16
    w.array('unsigned int', 'obj_hud_kill_tiles', kt, 8)
    for i, k in enumerate(kill_names):
        w.define('ICON_%s' % k.upper(), 10 + i)            # icon ids: 0..9 weapons, then these
    # HUD bank entries for the small-font text colours (nearest to the wanted RGB).
    want = {'WHITE': (255, 255, 255), 'BLUE': (60, 170, 255), 'GOLD': (244, 204, 64), 'RED': (224, 52, 40),
            'GREY': (136, 144, 156), 'CYAN': (88, 212, 240)}
    for k, rgb in want.items():
        w.define('HUD_C_%s' % k, index_of(hud_bank, rgb))

    # ---- small proportional HUD font (hud/font_small.png + .json): one row of
    # glyphs, cell_height rows. Rows are cooked as bit strips; per ASCII 32..127
    # glyph x, width and advance. Without the bake, the 8x8 font stands in.
    fj = BAKED / 'hud' / 'font_small.json'
    fim = find('hud/font_small.png')
    if fj.is_file() and fim is not None:
        meta = json.loads(fj.read_text())
        ch_h = int(meta.get('cell_height', fim.height)); sp = int(meta.get('space_advance', 2))
        gl = meta.get('glyphs', {})
        src = fim
    else:
        f8 = load('menu/font8.png', (128, 48), ph_font)[0]
        src = Image.new('RGBA', (96 * 6, 6), (0, 0, 0, 0))
        gl = {}
        for i in range(64):
            src.paste(f8.crop(((i % 16) * 8, (i // 16) * 8 + 1, (i % 16) * 8 + 6, (i // 16) * 8 + 7)), (i * 6, 0))
            gl[chr(32 + i)] = {'x': i * 6, 'w': 6, 'advance': 6}
        ch_h, sp = 6, 4
    sw = (src.width + 7) // 8 * 8
    spx = src.load()
    rows = []
    for y in range(ch_h):
        for bx in range(0, sw, 8):
            v = 0
            for b in range(8):
                x = bx + b
                if x < src.width and spx[x, y][3] and sum(spx[x, y][:3]) > 200:
                    v |= 1 << b
            rows.append(v)
    gtab = []
    for c in range(32, 128):
        g = gl.get(chr(c)) or gl.get(chr(c).upper())
        gtab += [g['x'], g['w'], g['advance']] if g else [0, 0, sp]
    w.define('FONT_SMALL_H', ch_h)
    w.define('FONT_SMALL_STRIDE', sw // 8)
    w.array('unsigned char', 'font_small_bits', rows)
    w.array('unsigned short', 'font_small_glyph', gtab)          # [ch - 32][x, w, advance]

    # ---- font (OBJ 4bpp + 1bpp for bitmap text)
    font, real = load('menu/font8.png', (128, 48), ph_font)
    report['font'] = real
    glyph_bits = []
    font_tiles = []
    px = font.load()
    for i in range(96):
        gx, gy = (i % 16) * 8, (i // 16) * 8
        for y in range(8):
            bits = 0
            word = 0
            for x in range(8):
                on = px[gx + x, gy + y][3] > 0 and sum(px[gx + x, gy + y][:3]) > 200
                bits |= on << x
                word |= (1 if on else 0) << (x * 4)
            glyph_bits.append(bits)
            if i < 64:                            # OBJ font: ASCII 32..95 (obj_text uppercases)
                font_tiles.append(word)
    w.array('unsigned char', 'font_bits', glyph_bits)
    w.array('unsigned int', 'obj_font_tiles', font_tiles, 8)

    # ---- viewmodels: full-screen 240x160 renders at the source FP framing, cut
    # into 32x32 OBJ cells on a grid anchored to the bottom-right corner. Each
    # frame (idle, fire, and charge for the plasma pistol) keeps its own list of
    # non-empty cells, and only the shown frame is resident (hud.c swaps it), so
    # nothing is dropped: the budget is the largest single frame (VM_MAX_CELLS).
    max_cells = 0
    firsts, counts, ptr_lines = [], [], []
    meter_info = []
    state_first, state_count, state_weapon, state_map = [], [], -1, []
    for name in WEAPONS:
        frames = []
        for suffix in ('', '_fire', '_charge'):
            im = find('weapons/%s%s.png' % (name, suffix))
            if im is None:
                if suffix == '_charge':
                    break
                im = Image.new('RGBA', (96, 64), (0, 0, 0, 0)); ph_weapon((90, 95, 80))(ImageDraw.Draw(im), (96, 64))
            if im.size != (240, 160):        # older 96x64 bakes sit in the bottom-right corner
                full = Image.new('RGBA', (240, 160), (0, 0, 0, 0)); full.paste(im, (240 - im.width, 160 - im.height)); im = full
            frames.append(im)
        report['weapon_' + name] = find('weapons/%s.png' % name) is not None
        # Heat / battery / charge meter (optional bake): weapons/<name>_meter.png,
        # red channel = band 1..4 aligned to the viewmodel. Those pixels take
        # bank entries 12..15 (hud.c recolours them live); the gun keeps 1..11.
        # Per-frame masks <name>[_fire|_charge]_meter.png fall back to the idle one.
        meters = []
        for suffix in ('', '_fire', '_charge')[:len(frames)]:
            m = find('weapons/%s%s_meter.png' % (name, suffix)) or find('weapons/%s_meter.png' % name)
            if m is not None and m.size == (240, 160):
                pad = Image.new('RGBA', (256, 160), (0, 0, 0, 0)); pad.paste(m, (16, 0)); m = pad
            else:
                m = None
            meters.append(m)
        has_meter = any(m is not None for m in meters)
        mj = BAKED / 'weapons' / ('%s_meter.json' % name)
        meter_info.append(meter_record(json.loads(mj.read_text()) if has_meter and mj.is_file() else None, has_meter))
        if has_meter:
            print('viewmodel %-16s meter: %s' % (name, meter_info[-1]))
        # Needler magazine states (weapons/needler_<n>.png, needler_fire_<n>.png and
        # needler_ammo.json state_for_rounds): the crystals deplete with the
        # rounds loaded. Distinct states are extra idle/fire frame pairs.
        state_imgs, state_of = [], []
        nj = BAKED / 'weapons' / ('%s_ammo.json' % name)
        if nj.is_file():
            sfr = json.loads(nj.read_text()).get('state_for_rounds', [])
            distinct = sorted(set(sfr))
            for st in distinct:
                pair = [find('weapons/%s_%d.png' % (name, st)), find('weapons/%s_fire_%d.png' % (name, st))]
                if any(im is None or im.size != (240, 160) for im in pair):
                    state_imgs = []; break
                state_imgs += pair
            if state_imgs:
                state_of = [distinct.index(v) for v in sfr]
        bank = make_bank(frames + state_imgs, limit=11 if has_meter else 15)
        words, cells_xy = [], []
        fr_first, fr_count = [], []
        all_frames = frames + state_imgs
        for fi, f in enumerate(all_frames):
            mpad = meters[fi] if fi < len(meters) else None
            pad = Image.new('RGBA', (256, 160), (0, 0, 0, 0)); pad.paste(f, (16, 0))   # x0 may be -16
            cells = []
            for gy in range(5):
                for gx in range(8):
                    x0, y0 = 240 - 32 * (8 - gx), gy * 32
                    if any(px[3] for px in pad.crop((x0 + 16, y0, x0 + 48, y0 + 32)).getdata()):
                        cells.append((x0, y0))
            if fi >= len(frames):
                state_first.append(len(cells_xy) // 2); state_count.append(len(cells))
            else:
                fr_first.append(len(cells_xy) // 2); fr_count.append(len(cells))
            max_cells = max(max_cells, len(cells))
            for x0, y0 in cells:
                words += tiles_4bpp(pad, bank, x0 + 16, y0, 32, 32, mpad)
                cells_xy += [x0, y0]
        while len(fr_first) < 3:              # no charge frame: show the fire frame
            fr_first.append(fr_first[1]); fr_count.append(fr_count[1])
        firsts += fr_first; counts += fr_count
        if state_of:
            state_weapon = WEAPONS.index(name); state_map = state_of
            print('viewmodel %-16s %d magazine states, cells %s' % (name, len(state_imgs) // 2, state_count))
        print('viewmodel %-16s cells per frame %s' % (name, fr_count[:len(frames)]))
        w.array('unsigned int', 'vm_%s_tiles' % name, words, 8)            # frames back to back, 128 words per cell
        w.array('short', 'vm_%s_cells' % name, cells_xy or [0, 0])
        w.array('unsigned short', 'vm_%s_pal' % name, [0] + [bgr555(c) for c in bank] + [0] * (15 - len(bank)))
    w.array('unsigned short', 'vm_meter', [v for r in meter_info for v in r])   # [weapon][source, flags, empty, band 1..4 colours]
    w.array('unsigned short', 'vm_frame_first', firsts)                   # [weapon][idle, fire, charge] first cell
    w.array('unsigned char', 'vm_frame_count', counts)
    # Magazine-state frames (needler): [state][idle, fire] first cell / count, and rounds -> state.
    w.define('VM_STATE_WEAPON', state_weapon)
    w.define('VM_STATE_ROUNDS', len(state_map))
    w.array('unsigned short', 'vm_state_first', state_first or [0])
    w.array('unsigned char', 'vm_state_count', state_count or [0])
    w.array('unsigned char', 'vm_state_of_rounds', state_map or [0])
    w.define('VM_WEAPONS', len(WEAPONS))
    ar_screen(w)
    w.define('VM_MAX_CELLS', max_cells)

    # ---- profile preview: the soldier's idle row at 2x (64x96) for all 8 facings
    # as 4bpp OBJ tiles. Armour keys become bank entries 1..3 so the menu can
    # recolour them live; everything else shares entries 4..15.
    sheet = soldier_sheet('assault_rifle')
    cells = [sheet.crop((c * SOLDIER_W, 0, (c + 1) * SOLDIER_W, SOLDIER_H)).resize((64, 96), Image.NEAREST) for c in range(8)]
    plain = [px[:3] for im in cells for px in im.getdata() if px[3] and px[:3] not in TEAM_KEYS]
    if plain:
        q = Image.new('RGB', (len(plain), 1)); q.putdata(plain)
        qp = q.quantize(colors=12, method=Image.Quantize.MEDIANCUT).getpalette()
        rest = [tuple(qp[i * 3:i * 3 + 3]) for i in range(min(12, len(qp) // 3))]
    else:
        rest = [(0, 0, 0)]
    keyidx = {(255, 0, 255): 1, (192, 0, 192): 2, (128, 0, 128): 3}

    def pidx(px):
        if not px[3]:
            return 0
        if px[:3] in keyidx:
            return keyidx[px[:3]]
        return 4 + min(range(len(rest)), key=lambda i: sum((a - b) ** 2 for a, b in zip(rest[i], px[:3])))
    words = []
    for im in cells:
        d = im.load()
        for ty in range(12):
            for tx in range(8):
                for y in range(8):
                    v = 0
                    for x in range(8):
                        v |= pidx(d[tx * 8 + x, ty * 8 + y]) << (x * 4)
                    words.append(v)
    w.array('unsigned int', 'profile_preview_tiles', words, 8)     # 8 facings x 96 tiles (8x12)
    w.array('unsigned short', 'profile_preview_pal', [0, 0, 0, 0] + [bgr555(c) for c in rest] + [0] * (12 - len(rest)))

    # ---- menu bitmaps
    title, r1 = load('menu/title_bg.png', (240, 160), ph_bg((40, 90, 170)))
    menu, r2 = load('menu/menu_bg.png', (240, 160), ph_bg((20, 40, 80)))
    preview, r3 = load('menu/map_battle_creek.png', (96, 64), ph_bg((90, 120, 70)))
    report.update(title=r1, menu_bg=r2, map_preview=r3)
    tpal, (tdata,) = bitmap_8bpp([title], MENU_TEXT)
    # Map cards for the setup screens: Battle Creek's, plus menu/map_<cook name>.png
    # for any other map (tools/bake/bake_menu.py); all share the menu palette.
    cards = [('beavercreek', preview)]
    for f in sorted((BAKED / 'menu').glob('map_*.png')) if (BAKED / 'menu').is_dir() else []:
        key = f.stem[4:]
        if key != 'battle_creek' and key.isalnum():
            cards.append((key, Image.open(f).convert('RGBA').resize((96, 64))))
    mpal, (mdata, *pcards) = bitmap_8bpp([menu] + [im for _, im in cards], MENU_TEXT)
    w.define('MENU_TEXT_BASE', 256 - len(MENU_TEXT))
    # Animated main-menu background (baked); falls back to the static menu art.
    frames = sorted((BAKED / 'menu').glob('main_anim_[0-9][0-9].png'))[:16]
    anim = [Image.open(f).convert('RGBA') for f in frames if Image.open(f).size == (240, 160)]
    report['menu_anim_frames'] = len(anim)
    lay = json.loads((BAKED / 'menu' / 'layout.json').read_text()) if (BAKED / 'menu' / 'layout.json').is_file() else {}
    text_cols = list(MENU_TEXT)
    if 'colors' in lay:
        # white stays white; cyan = item text, grey = dim, dark = highlight bar
        text_cols[1] = tuple(lay['colors']['text'])
        text_cols[2] = tuple(lay['colors'].get('dim', text_cols[2]))
        if 'highlight' in lay:
            text_cols[3] = tuple(lay['highlight']['color'])
    if anim and (BAKED / 'menu' / 'title_bg.png').is_file() and 'title' in lay:
        # Lift the title text off the baked title card (where it differs from frame 0)
        # and stamp it on every frame, as the Xbox menu keeps it on screen.
        t = Image.open(BAKED / 'menu' / 'title_bg.png').convert('RGB'); f0 = anim[0].convert('RGB')
        r = lay['title']; x0, y0 = max(0, r['x'] - 6), max(0, r['y'] - 6)
        x1, y1 = min(240, r['x'] + r['w'] + 6), min(160, r['y'] + r['h'] + 20)
        tp, fp = t.load(), f0.load()
        mask = [(x, y) for y in range(y0, y1) for x in range(x0, x1)
                if sum(abs(a - b) for a, b in zip(tp[x, y], fp[x, y])) > 60]
        for im in anim:
            px = im.load()
            for x, y in mask:
                px[x, y] = tp[x, y] + (255,)
        report['title_pixels'] = len(mask)
    if anim:
        apal, adata = bitmap_8bpp(anim, [tuple(c) for c in text_cols])
    else:
        apal, adata = tpal, [tdata]
    it = lay.get('items', {}); hl = lay.get('highlight', {})
    w.define('MENU_ITEM_X', it.get('x', 32)); w.define('MENU_ITEM_Y', it.get('y', 44))
    w.define('MENU_ITEM_DY', max(12, it.get('row_height', 18)))
    w.define('MENU_HL_X', hl.get('x', 12)); w.define('MENU_HL_W', hl.get('w', 216)); w.define('MENU_HL_H', hl.get('h', 16))
    w.define('MENU_BAKED_LAYOUT', 1 if lay else 0)
    w.define('MENU_ANIM_FRAMES', len(adata))
    w.array('unsigned short', 'menu_anim_pal', [bgr555(c) for c in apal])
    w.array('unsigned char', 'menu_anim_bitmap', [v for frame in adata for v in frame], 48)
    (OUT / 'menu_layout.json').write_text(json.dumps(lay, indent=2))
    w.array('unsigned short', 'title_pal', [bgr555(c) for c in tpal])
    w.array('unsigned char', 'title_bitmap', tdata, 48)
    w.array('unsigned short', 'menu_pal', [bgr555(c) for c in mpal])
    w.array('unsigned char', 'menu_bitmap', mdata, 48)
    for (key, _), pdata in zip(cards, pcards):
        w.array('unsigned char', 'map_preview_' + key, pdata, 48)

    (OUT / 'art_data.c').write_text('#include "art_data.h"\n' + '\n'.join(w.parts) + '\n')
    (OUT / 'art_data.h').write_text('#pragma once\n' + '\n'.join(w.header) + '\n')
    (OUT / 'art_report.json').write_text(json.dumps(report, indent=2))
    baked = sorted(str(p.relative_to(BAKED)) for p in BAKED.rglob('*.png')) if BAKED.is_dir() else []
    print('art: real files', sum(1 for v in report.values() if v), 'of', len(report), json.dumps(report), 'baked:', len(baked))


if __name__ == '__main__':
    main()
