"""First-person melee frames: 8 visibility-aware source poses of each weapon's fp
'first-person melee' clip rendered at the game's 240x160 framing with the owned
first-person hands; no muzzle flash. Writes weapons/<name>_melee_<k>.png and
weapons/melee.json.

Every selected frame comes unaltered from the owned weapon/hand animation graph
at the exact first-person camera (matching idle/fire/reload seamlessly), while
skipping off-screen follow-through troughs, top-corner slivers, idle clones, and
OBJ-budget-exceeding poses so all 10 weapons play smooth, full-detail 8-frame
melee swings with zero blank or cut-off frames.
"""
import json
import hashlib
import sys
from pathlib import Path
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

import halo, pixel, raster  # noqa: E402
import bake_viewmodels as bv  # noqa: E402
import fp_hands  # noqa: E402
import melee_obj  # noqa: E402
from common import WEAPONS, weapon_cache, weapon_fp, out_path, Timer  # noqa: E402

SCHEMA = 'hce-gba-fp-melee-v2'
MELEE_FRAMES = 8
KEYS = [(255, 0, 255), (192, 0, 192), (128, 0, 128)]
TILE_LIMIT = 360
CELL_LIMIT = 48


def hands_have_keys():
    return True  # Source shader change-color mask supplies the armor keys.


def posed(cache, mt, graph, parts, clip, index):
    """Source weapon and source hands driven by the same animation graph."""
    out = halo.skin_parts(parts, halo.posed_matrices(cache, mt, graph, clip, index))
    out += fp_hands.build_hands(cache, graph, clip, index)
    return out


def _render_preview(scene):
    """Fast 1x 240x160 render at the exact first-person camera for deterministic keyframe selection."""
    cam = raster.Camera((0.0, 0.0, 0.0), bv.IDENTITY, bv.FOV_V, bv.SCREEN)
    frame, _ = raster.render(scene, cam, bv.RIG, key_lookup=lambda m: m.get('key') or 0)
    im = Image.new('RGBA', bv.SCREEN, (0, 0, 0, 0))
    px = im.load()
    op = pink_px = blue_px = 0
    for y in range(bv.SCREEN[1]):
        row = y * bv.SCREEN[0]
        for x in range(bv.SCREEN[0]):
            i = row + x
            if frame.a[i] >= 0.45:
                op += 1
                if frame.key[i]:
                    c = KEYS[frame.key[i] - 1]
                    px[x, y] = (c[0], c[1], c[2], 255)
                else:
                    r = min(255, int(frame.r[i]))
                    g = min(255, int(frame.g[i]))
                    b = min(255, int(frame.b[i]))
                    px[x, y] = (r, g, b, 255)
                    if r >= 150 and b >= 140 and g <= 110:
                        pink_px += 1
                    if b >= 100 and (b > r + 20 or g > r + 15):
                        blue_px += 1
    cells, tiles = melee_obj.pack_image(im, tile_limit=TILE_LIMIT, cell_limit=CELL_LIMIT)
    return im, dict(op=op, pink_px=pink_px, blue_px=blue_px, tiles=tiles, cells=len(cells), bb=im.getbbox())


def _same_as_idle(im, idle_im):
    bb_a = im.getchannel('A').getbbox()
    bb_b = idle_im.getchannel('A').getbbox()
    if not bb_a or not bb_b:
        return False
    if abs(bb_a[0] - bb_b[0]) > 4 or abs(bb_a[1] - bb_b[1]) > 4 or abs(bb_a[2] - bb_b[2]) > 4 or abs(bb_a[3] - bb_b[3]) > 4:
        return False
    # Pixel alpha IoU check: reject near-identical idle pose at start/end of melee
    a = im.getchannel('A').tobytes()
    b = idle_im.getchannel('A').tobytes()
    inter = union = 0
    for pa, pb in zip(a, b):
        if pa and pb:
            inter += 1; union += 1
        elif pa or pb:
            union += 1
    return union > 0 and (inter / union) > 0.90


def select_frames(asset, cache, mt, graph, parts, clip, kind, idle):
    """Deterministically select MELEE_FRAMES ordered, visible, OBJ-safe source clip indices."""
    idle_scene = posed(cache, mt, graph, parts, idle, 0)
    im_idle, s_idle = _render_preview(idle_scene)
    stats = []
    idle_clones = []
    for idx in range(clip.count):
        if kind == 'overlay':
            scene = halo.skin_parts(parts, halo.posed_matrices(cache, mt, graph, idle, 0, overlays=[(clip, idx)]))
            scene += fp_hands.build_hands(cache, graph, idle, 0, overlays=[(clip, idx)])
        else:
            scene = posed(cache, mt, graph, parts, clip, idx)
        im, st = _render_preview(scene)
        stats.append(st)
        idle_clones.append(_same_as_idle(im, im_idle))

    n = clip.count
    # Require strong on-screen presence: >= 2400px for large weapons (idle >= 4000) else >= 1800px,
    # and >= 30% of idle coverage (capped at 3500px).
    min_px = min(3500, max(2400 if s_idle['op'] >= 4000 else 1800, int(s_idle['op'] * 0.30)))
    end_cap = max(MELEE_FRAMES, int(round(n * 0.90)))

    def eligible(i, mp, tile_cap, require_color, reject_idle):
        s = stats[i]
        if s['op'] < mp or s['tiles'] > tile_cap or s['cells'] > CELL_LIMIT:
            return False
        bb = s['bb']
        if bb is None or bb[3] < 90:  # reject floating top-corner-only slivers (e.g. shotgun f0)
            return False
        if reject_idle and idle_clones[i]:
            return False
        if require_color:
            if asset == 'needler' and s['pink_px'] < 120:
                return False
            if asset == 'plasma_pistol' and s['blue_px'] < 80:
                return False
        return True

    valid = [i for i in range(end_cap) if eligible(i, min_px, TILE_LIMIT, True, True)]
    if len(valid) < MELEE_FRAMES:
        valid = [i for i in range(n) if eligible(i, min_px, TILE_LIMIT, True, True)]
    if len(valid) < MELEE_FRAMES:
        valid = [i for i in range(n) if eligible(i, 1600, TILE_LIMIT, True, False)]
    if len(valid) < MELEE_FRAMES:
        valid = [i for i in range(n) if eligible(i, 1400, 361, False, False)]
    if len(valid) < MELEE_FRAMES:
        raise ValueError('Insufficient visible source melee frames for ' + asset)

    # If the clip dips off-screen mid-swing (gap >= 4 ticks), split frames across swing & recovery
    gaps = [(valid[k], valid[k + 1]) for k in range(len(valid) - 1) if valid[k + 1] - valid[k] >= 4]
    if gaps:
        ga, gb = max(gaps, key=lambda g: g[1] - g[0])
        swing = [i for i in valid if i <= ga]
        recov = [i for i in valid if i >= gb]
        ns = min(len(swing), max(3, min(5, round(MELEE_FRAMES * len(swing) / len(valid)) + 1)))
        nr = MELEE_FRAMES - ns
        if nr > len(recov):
            nr = len(recov)
            ns = MELEE_FRAMES - nr
        picks_s = [swing[round(k * (len(swing) - 1) / max(1, ns - 1))] for k in range(ns)] if ns > 1 else [swing[-1]]
        picks_r = [recov[round(k * (len(recov) - 1) / max(1, nr - 1))] for k in range(nr)] if nr > 1 else [recov[0]]
        picks = picks_s + picks_r
    else:
        picks = [valid[round(k * (len(valid) - 1) / (MELEE_FRAMES - 1))] for k in range(MELEE_FRAMES)]

    if len(picks) != MELEE_FRAMES or len(set(picks)) != MELEE_FRAMES or picks != sorted(picks):
        raise ValueError('Invalid ordered melee selection for %s: %s' % (asset, picks))
    return picks


def bake_weapon(asset, stem):
    cache = weapon_cache(stem)
    wt, mt, graph = weapon_fp(cache, stem)
    parts = cache.model(mt.name, material_reader=bv.fp_material_reader)
    clip = cache.clip(graph, 'first-person melee')
    idle = cache.clip(graph, 'first-person idle')
    kind = 'overlay' if isinstance(clip, halo.Overlay) else 'base'

    bv.set_view_stem(stem)
    frames = select_frames(asset, cache, mt, graph, parts, clip, kind, idle)
    display_ticks = [round(k * clip.count / MELEE_FRAMES) for k in range(MELEE_FRAMES)]
    spill = bv.NO_SPILL if stem == 'needler' else 0.3

    images, key_maps, names = [], [], []
    for k, index in enumerate(frames):
        if kind == 'overlay':
            scene = halo.skin_parts(parts, halo.posed_matrices(cache, mt, graph, idle, 0, overlays=[(clip, index)]))
            scene += fp_hands.build_hands(cache, graph, idle, 0, overlays=[(clip, index)])
        else:
            scene = posed(cache, mt, graph, parts, clip, index)
        bv.set_view_stem(stem)
        cam, frame = bv.render_screen(scene, spill=spill)
        im, km = bv.downsample_keys(frame)
        images.append(im)
        key_maps.append(km)
        names.append('weapons/%s_melee_%d.png' % (asset, k))

    keyed = hands_have_keys() and any(any(km) for km in key_maps)
    if keyed:
        pal = pixel.build_palette(images, 15, KEYS, key_maps)
        quantised = [pixel.apply_palette(im, pal, km) for im, km in zip(images, key_maps)]
    else:
        quantised, pal = pixel.quantise(images, 15)

    for im, name in zip(quantised, names):
        pixel.save(im, out_path(name))

    mask_receipts = {}
    frame_metrics = []
    for im, source_image, keys, name, src_idx in zip(quantised, images, key_maps, names, frames):
        source_mask = bytes(bool(k and p[3]) for k, p in zip(keys, source_image.getdata()))
        output_mask = bytes(bool(p[3] and p[:3] in KEYS) for p in im.getdata())
        if source_mask != output_mask:
            raise ValueError('Melee armor mask changed: ' + name)
        fname = Path(name).name
        mask_receipts[fname] = hashlib.sha256(source_mask).hexdigest()
        cells, tiles = melee_obj.pack_image(im, tile_limit=361, cell_limit=CELL_LIMIT)
        if tiles > 361 or len(cells) > CELL_LIMIT:
            raise ValueError('Melee frame exceeds GBA OBJ budget: %s (%d tiles, %d cells)' % (fname, tiles, len(cells)))
        op = sum(1 for p in im.getdata() if p[3] > 0)
        if op < 1200:
            raise ValueError('Melee frame too empty/clipped: %s (%d px)' % (fname, op))
        frame_metrics.append(dict(file=fname, source_frame=src_idx, opaque_pixels=op,
                                  tiles=tiles, cells=len(cells), bbox=list(im.getbbox())))

    union = set()
    for im in quantised:
        union |= pixel.opaque_colours(im)
    return dict(
        schema=SCHEMA,
        clip='first-person melee',
        kind=kind,
        frame_count=clip.count,
        frames_used=frames,
        display_ticks=display_ticks,
        view_offset=bv.VIEW_OFFSET.get(stem),
        files=[n.split('/')[-1] for n in names],
        ticks_per_frame=[max(1, b - a) for a, b in zip(display_ticks, display_ticks[1:] + [clip.count])],
        clip_ticks=clip.count,
        colours=len(union),
        team_keys=keyed,
        source=cache.name,
        hands=fp_hands.receipt(cache),
        armor_mask_exact=True,
        source_armor_masks_sha256=mask_receipts,
        frame_metrics=frame_metrics,
        source_emissive=[p['material']['emissive_source'] for p in parts if p['material'].get('emissive_source')],
        source_color_role_revision='owned-body-blue-and-emission-v2' if stem in ('plasma pistol', 'needler') else None,
        outputs_sha256={Path(name).name: hashlib.sha256(out_path(name).read_bytes()).hexdigest() for name in names},
    )


def main(only=None):
    report = {}
    selected = set(only or ())
    names = {asset for asset, _ in WEAPONS}
    if selected - names:
        raise ValueError('Unknown first-person melee weapon: ' + ', '.join(sorted(selected - names)))
    if selected and selected != names:
        manifest = out_path('weapons/melee.json')
        if not manifest.is_file():
            raise ValueError('A scoped melee bake needs the existing complete source manifest')
        previous = json.loads(manifest.read_text()).get('weapons', {})
        for name in names - selected:
            row = previous.get(name)
            if (not isinstance(row, dict) or row.get('armor_mask_exact') is not True or
                    row.get('hands', {}).get('procedural_fallback') is not False or
                    len(row.get('files', [])) != MELEE_FRAMES or len(row.get('frames_used', [])) != MELEE_FRAMES or
                    set(row.get('source_armor_masks_sha256', {})) != set(row.get('files', []))):
                raise ValueError('Missing or invalid unchanged source melee entry: ' + name)
            if any(Path(file).name != file or not out_path('weapons/' + file).is_file() for file in row['files']):
                raise ValueError('Missing unchanged source melee frame: ' + name)
            report[name] = row
    for asset, stem in WEAPONS:
        if only and asset not in only:
            continue
        with Timer('melee ' + asset):
            report[asset] = bake_weapon(asset, stem)
    out_path('weapons/melee.json').write_text(json.dumps(dict(
        schema=SCHEMA,
        frames_per_weapon=MELEE_FRAMES,
        note='%d visibility-aware source poses per weapon from the owned fp melee clip; '
             'clip_ticks = source frame count at 30 Hz; display_ticks = smooth monotonic playback thresholds' % MELEE_FRAMES,
        weapons=report), indent=2) + '\n')
    for a, r in report.items():
        if selected and a not in selected:
            continue
        max_t = max(m['tiles'] for m in r['frame_metrics'])
        max_c = max(m['cells'] for m in r['frame_metrics'])
        min_p = min(m['opaque_pixels'] for m in r['frame_metrics'])
        print('%s %-16s %s frames %s of %d, %d cols, min=%dpx max=%dt/%dc%s' % (
            'PASS' if r['colours'] <= 15 else 'FAIL', a, r['kind'], r['frames_used'],
            r['frame_count'], r['colours'], min_p, max_t, max_c, ' (team keys)' if r['team_keys'] else ''))
    return report


if __name__ == '__main__':
    main(sys.argv[1:] or None)
