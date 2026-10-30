"""Per-weapon world soldier sheets: sprites/soldier_<weapon>.png (256x336).

8 columns = facings (column 0 faces the camera, +45 degrees clockwise seen from
above per column) x 7 rows of 32x48 cells: idle, walk1-4, fire, dead. The
figure is the ORIGINAL soldier (soldier.py) driven by the owned disc's
multiplayer biped animation channels (stand <class> idle / move-front, missile
fire-1, landing-dead); it holds the disc's world weapon model in its right hand.
<= 48 colours per sheet including the exact team keys; lighting is the
viewmodel rig so world and first-person art match.

    python -B tools/bake/bake_soldier_weapons.py [weapon ...] [--debug]
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from PIL import Image  # noqa: E402

import halo, raster, pixel, soldier  # noqa: E402
import bake_viewmodels  # noqa: E402
import muzzle  # noqa: E402
from common import WEAPONS, MUZZLE_FLASH, BIPED_CLASS, weapon_cache, out_path, Timer  # noqa: E402

CELL = (32, 48)
COLS, ROWS = 8, 8   # idle, walk1-4, fire, dead, melee
SS = 4
KEYS = [(255, 0, 255), (192, 0, 192), (128, 0, 128)]
FOV = math.radians(28)
PITCH = math.radians(12)
RIG = bake_viewmodels.RIG

# weapon stem -> source animation class (common.BIPED_CLASS) and the weapon grip offset in the
# right-hand frame (x fwd, y left, z up). Models with a 'right hand' marker use it directly.
CLASS = BIPED_CLASS
GRIP = {'pistol': (0.0, 0.0, -0.01), 'assault rifle': (-0.02, 0.0, -0.025), 'sniper rifle': (-0.03, 0.0, -0.025),
        'rocket launcher': (-0.08, 0.0, -0.02), 'needler': (-0.01, 0.0, -0.02), 'plasma rifle': (-0.01, 0.0, -0.02),
        'shotgun': (-0.03, 0.0, -0.022), 'plasma pistol': (0.0, 0.0, -0.012),
        'plasma_cannon': (0.0, 0.0, 0.0), 'flamethrower': (-0.012, 0.001, -0.02)}   # cannon attaches by its 'right hand' marker
# weapons whose fire effect is a stream from the muzzle rather than a flash
STREAM = {'flamethrower': (3, -0.25, 0.055)}   # stamps, origin shift along the aim (the nozzle marker sits 1.4 m out, beyond the cell), spacing
# the flame stance's hand points ~41 degrees down; pitch the hip-held flamethrower back up to level
HOLD_PITCH = {'flamethrower': math.radians(-41)}
WALK_FRAMES = 4
# Biped melee clips (type-2 replacement animations in characters\cyborg\cyborg), per weapon stem.
MELEE_CLIPS = {'pistol': 'stand pistol hp melee', 'assault rifle': 'stand rifle ar melee', 'sniper rifle': 'stand rifle sr melee',
               'rocket launcher': 'stand missile rl melee', 'needler': 'stand pistol ne melee', 'plasma rifle': 'stand rifle pr melee',
               'shotgun': 'stand rifle sg melee', 'plasma pistol': 'stand pistol pp melee', 'plasma_cannon': 'zstand cannon melee',
               'flamethrower': 'zstand flame melee'}
MELEE_PHASE = 0.4   # fraction of the swing sampled for the single melee row (mid-strike)


def hand_matrix(world, offset):
    m = world['bip01 r hand']
    t = halo.transform_point(m, offset)
    return (m[0][:3] + (t[0],), m[1][:3] + (t[1],), m[2][:3] + (t[2],), (0, 0, 0, 1))


class Rows:
    """Pose list per row for one weapon class."""

    def __init__(self, driver, cls, stem=None):
        self.d = driver
        self.cls = cls
        prefix = 'stand' if driver.has_clip('stand %s idle' % cls) else 'zstand'   # PC classes: zstand cannon/flame
        self.idle = '%s %s idle' % (prefix, cls)
        self.move = '%s %s move-front' % (prefix, cls)
        self.fire_clip = '%s %s fire-1' % (prefix, cls) if driver.has_clip('%s %s fire-1' % (prefix, cls)) else None
        self.dead = 'stand landing-dead'
        # per-weapon melee clips are type-2 replacement animations over the stance
        self.melee = MELEE_CLIPS.get(stem) if stem else None
        if self.melee and not driver.has_clip_any(self.melee):
            self.melee = None
        self.melee_frame = None

    def poses(self):
        out = [('idle', self.d.pose(self.idle, 0))]
        n = self.d.clip(self.move).count
        for i in range(WALK_FRAMES):
            out.append(('walk%d' % (i + 1), self.d.pose(self.move, (i * n) // WALK_FRAMES)))
        if self.fire_clip:
            c = self.d.clip(self.fire_clip)
            out.append(('fire', self.d.pose(self.fire_clip, min(3, c.count - 1))))
        else:
            out.append(('fire', self.d.pose(self.idle, 0, soldier.FIRE_TWEAKS.get(self.cls, soldier.FIRE_TWEAKS['rifle']))))
        c = self.d.clip(self.dead)
        out.append(('dead', self.d.pose(self.dead, c.count - 1)))
        if self.melee:
            ov = self.d.replacement(self.melee)
            self.melee_frame = int(ov.count * MELEE_PHASE)
            out.append(('melee', self.d.pose_replaced(self.idle, 0, self.melee, self.melee_frame)))
        else:
            out.append(('melee', self.d.pose(self.idle, 0, soldier.FIRE_TWEAKS.get(self.cls, soldier.FIRE_TWEAKS['rifle']))))
        return out


def camera(distance, look, pitch, size):
    eye = (distance * math.cos(pitch), 0.0, look[2] + distance * math.sin(pitch))
    eye = (eye[0] + look[0], look[1], eye[2])
    basis = raster.look_at(eye, look)
    return raster.Camera(eye, basis, FOV, size)


def render_cell(parts, facing, row, marker=None, flash=None, cache=None, stream=None, aim=None, stem=None):
    rot = soldier.rot_z4(-facing * math.pi / 4)
    parts = [soldier.transform_part4(p, rot) for p in parts]
    if marker is not None:
        marker = halo.transform_point(rot, marker)
    if aim is not None:
        aim = halo.transform_vector(rot, aim)
    if stream is not None:
        stream = [halo.transform_point(rot, p) for p in stream]
    size = (CELL[0] * SS, CELL[1] * SS)
    if row == 'dead':
        cam = camera(2.85, (0.0, 0.0, 0.03), math.radians(50), size)
    else:
        cam = camera(1.55, (0.0, 0.0, 0.335), PITCH, size)
    frame, _ = raster.render(parts, cam, RIG, key_lookup=lambda m: m.get('key') or 0)
    raster.glow(frame, radius=6, gain=0.8, spill=0.6, cell=2)
    im, km = pixel.downsample(frame, SS, threshold=0.5, edge_darken=0.3)
    if flash and stream and cache is not None:
        # flame stream: the source flame plate stamped along the aim line, growing with distance
        for i, p in enumerate(stream):
            im = bake_viewmodels.add_flash(im, cache, (flash[0], flash[1], flash[2] * (0.9 + 0.45 * i)), p, cam, 0.3)
    elif flash and marker is not None and cache is not None:
        # the weapon's real firing-effect flash (muzzle.py), projected at the held weapon's marker
        im = muzzle.composite(im, cache, stem, marker, aim or (1.0, 0.0, 0.0), cam, SS, max_px=48, visual=1.0, min_px=1)
    return im, km


def _invert_rigid(m):
    r = [[m[i][j] for j in range(3)] for i in range(3)]
    t = [m[i][3] for i in range(3)]
    inv_t = [-(r[0][i] * t[0] + r[1][i] * t[1] + r[2][i] * t[2]) for i in range(3)]
    return tuple(tuple(r[j][i] for j in range(3)) + (inv_t[i],) for i in range(3)) + ((0, 0, 0, 1),)


def weapon_parts(cache, stem):
    """World weapon parts in a hand-relative frame: if the model has a 'right hand' marker its
    frame is mapped onto the hand bone (the source's attachment rule); else GRIP offsets apply."""
    tag = cache.tag('mode', 'weapons\\%s\\%s' % (stem, stem))
    parts = cache.model(tag.name, material_reader=bake_viewmodels.material_reader)
    parts = halo.skin_parts(parts, halo.bind_pose(cache, tag))
    markers = cache.markers(tag)
    trigger = next((m['translation'] for m in markers if m['name'] == 'primary trigger'), None)
    rh = next((m for m in markers if m['name'] == 'right hand'), None)
    if stem in HOLD_PITCH:
        # level the barrel: rotate about the weapon's y axis before parenting to the hand
        a = HOLD_PITCH[stem]
        c, sn = math.cos(a), math.sin(a)
        fix = ((c, 0.0, sn, 0.0), (0.0, 1.0, 0.0, 0.0), (-sn, 0.0, c, 0.0), (0, 0, 0, 1))
        parts = [soldier.transform_part4(p, fix) for p in parts]
        if trigger:
            trigger = halo.transform_point(fix, trigger)
        aim = halo.transform_vector(fix, (1.0, 0.0, 0.0))
        rh = None
    if rh is not None:
        fix = _invert_rigid(halo.orientation(rh['rotation'], rh['translation']))
        parts = [soldier.transform_part4(p, fix) for p in parts]
        if trigger:
            trigger = halo.transform_point(fix, trigger)
        aim = halo.transform_vector(fix, (1.0, 0.0, 0.0))
    weapon_parts.aim = aim if (rh is not None or stem in HOLD_PITCH) else (1.0, 0.0, 0.0)
    return parts, trigger


def bake_sheet(cache, driver, asset, stem, debug=False):
    wparts, trigger = weapon_parts(cache, stem)
    rows_obj = Rows(driver, CLASS[stem], stem)
    rows = rows_obj.poses()
    cells = []
    keys = []
    for row, world in rows:
        hm = hand_matrix(world, GRIP[stem])
        parts = soldier.build_from_rig(world) + [soldier.transform_part4(p, hm) for p in wparts]
        marker = halo.transform_point(hm, trigger) if trigger else None
        stream = None   # the flame jet is the projectile's effect (engine-drawn), not baked into the sheet
        for facing in range(COLS):
            im, km = render_cell(parts, facing, row, marker if row == 'fire' else None,
                                 MUZZLE_FLASH.get(stem) if row == 'fire' else None, cache, stream,
                                 aim=halo.transform_vector(hm, weapon_parts.aim) if row == 'fire' else None, stem=stem)
            cells.append(im)
            keys.append(km)
        if debug:
            break

    def boost(c):
        gold = c[0] > 150 and c[1] > 100 and c[2] < 110 and c[0] - c[2] > 80
        return 30.0 if gold else 1.0
    pal = pixel.build_palette(cells, 48, KEYS, keys, weight_boost=boost)
    quant = [pixel.apply_palette(im, pal, km) for im, km in zip(cells, keys)]
    sheet = Image.new('RGBA', (CELL[0] * COLS, CELL[1] * ROWS), (0, 0, 0, 0))
    for i, im in enumerate(quant):
        sheet.paste(im, ((i % COLS) * CELL[0], (i // COLS) * CELL[1]))
    name = 'sprites/soldier_%s.png' % asset
    if debug:
        name = 'preview/debug_soldier_%s.png' % asset
    pixel.save(sheet, out_path(name))
    cols = pixel.opaque_colours(sheet)
    return dict(file=name, colours=len(cols), keys=all(k in cols for k in KEYS), size=sheet.size,
                clips=[rows_obj.idle, rows_obj.move, rows_obj.fire_clip or 'idle + FIRE_TWEAKS', 'stand landing-dead',
                       ('%s (replacement) frame %d' % (rows_obj.melee, rows_obj.melee_frame)) if rows_obj.melee else 'melee: idle + tweaks'])


def main(argv):
    debug = '--debug' in argv
    only = [a for a in argv if not a.startswith('--')]
    drivers = {}
    report = {}
    for asset, stem in WEAPONS:
        if only and asset not in only:
            continue
        cache = weapon_cache(stem)   # beavercreek, or the normalized PC map for PC-only weapons
        if cache.name not in drivers:
            drivers[cache.name] = soldier.Driver(cache)
        with Timer('soldier sheet ' + asset):
            report[asset] = bake_sheet(cache, drivers[cache.name], asset, stem, debug)
    for asset, r in report.items():
        ok = r['size'] == (256, 384) and r['colours'] <= 48 and r['keys']
        print('%s %s %dx%d %d colours keys=%s clips=%s' % ('PASS' if ok else 'FAIL', r['file'], *r['size'], r['colours'], r['keys'], r['clips']))
    return report


if __name__ == '__main__':
    main(sys.argv[1:])
