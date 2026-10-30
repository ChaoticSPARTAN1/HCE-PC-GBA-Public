"""First-person melee frames: 4 frames of each weapon's fp 'first-person melee' clip
(a base clip in all ten graphs) rendered at the game's 240x160 framing with the
original fp hands; no muzzle flash. Writes weapons/<name>_melee_<k>.png and
weapons/melee.json.
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import halo, pixel  # noqa: E402
import bake_viewmodels as bv  # noqa: E402
import fp_hands  # noqa: E402
from common import WEAPONS, weapon_cache, weapon_fp, out_path, Timer  # noqa: E402

PHASES = (0.15, 0.35, 0.55, 0.80)
KEYS = [(255, 0, 255), (192, 0, 192), (128, 0, 128)]


def hands_have_keys():
    return 'key=' in Path(fp_hands.__file__).read_text()


def posed(cache, mt, graph, parts, clip, index):
    """Source weapon posed by the clip + original hands (local copy of bake_viewmodels.posed_frame)."""
    out = halo.skin_parts(parts, halo.posed_matrices(cache, mt, graph, clip, index))
    out += fp_hands.build_hands(cache, graph, clip, index)
    return out


def bake_weapon(asset, stem):
    cache = weapon_cache(stem)
    wt, mt, graph = weapon_fp(cache, stem)
    parts = cache.model(mt.name, material_reader=bv.material_reader)
    clip = cache.clip(graph, 'first-person melee')
    kind = 'overlay' if isinstance(clip, halo.Overlay) else 'base'
    if kind == 'overlay':
        idle = cache.clip(graph, 'first-person idle')
    frames = [min(clip.count - 1, int(round(clip.count * p))) for p in PHASES]
    images, key_maps, names = [], [], []
    for k, index in enumerate(frames):
        if kind == 'overlay':
            scene = halo.skin_parts(parts, halo.posed_matrices(cache, mt, graph, idle, 0, overlays=[(clip, index)]))
            scene += fp_hands.build_hands(cache, graph, idle, 0)
        else:
            scene = posed(cache, mt, graph, parts, clip, index)
        bv.set_view_stem(stem)
        cam, frame = bv.render_screen(scene)
        im, km = pixel.downsample(frame, bv.SS, threshold=0.45, edge_darken=0.2)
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
    union = set()
    for im in quantised:
        union |= pixel.opaque_colours(im)
    return dict(clip='first-person melee', kind=kind, frame_count=clip.count, frames_used=frames,
                view_offset=bv.VIEW_OFFSET.get(stem), files=[n.split('/')[-1] for n in names], ticks_per_frame=[max(1, round((b - a))) for a, b in zip([0] + frames[:-1], frames)],
                clip_ticks=clip.count, colours=len(union), team_keys=keyed, source=cache.name)


def main(only=None):
    report = {}
    for asset, stem in WEAPONS:
        if only and asset not in only:
            continue
        with Timer('melee ' + asset):
            report[asset] = bake_weapon(asset, stem)
    out_path('weapons/melee.json').write_text(json.dumps(dict(
        note='4 frames per weapon sampled at %s of the fp melee clip; clip_ticks = source frame count at 30 Hz; '
             'ticks_per_frame = source frames between the sampled frames' % (PHASES,),
        weapons=report), indent=2) + '\n')
    for a, r in report.items():
        print('%s %s %s frames %s of %d, %d colours%s' % ('PASS' if r['colours'] <= 15 else 'FAIL', a, r['kind'], r['frames_used'], r['frame_count'], r['colours'], ' (team keys)' if r['team_keys'] else ''))
    return report


if __name__ == '__main__':
    main(sys.argv[1:] or None)
