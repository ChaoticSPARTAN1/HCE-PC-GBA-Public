"""Validate source first-person melee outputs used by cooker, check_baked, and installer."""
import hashlib
import json
from pathlib import Path
from PIL import Image

WEAPONS = (
    'pistol', 'assault_rifle', 'sniper_rifle', 'rocket_launcher', 'needler',
    'plasma_rifle', 'shotgun', 'plasma_pistol', 'fuel_rod', 'flamethrower',
)
SCHEMA = 'hce-gba-fp-melee-v2'
MELEE_FRAMES = 8
KEYS = {(255, 0, 255), (192, 0, 192), (128, 0, 128)}


def load(baked):
    folder = Path(baked) / 'weapons'
    manifest_path = folder / 'melee.json'
    data = json.loads(manifest_path.read_text())
    if data.get('schema') != SCHEMA or data.get('frames_per_weapon') != MELEE_FRAMES:
        raise ValueError('Stale or incomplete first-person melee manifest; run tools/bake/bake_melee.py')
    weapons = data.get('weapons', {})
    if set(weapons) != set(WEAPONS):
        raise ValueError('Incomplete first-person melee weapon table')
    for name in WEAPONS:
        row = weapons[name]
        files = row.get('files', [])
        frames = row.get('frames_used', [])
        ticks = row.get('display_ticks', [])
        clip_ticks = row.get('clip_ticks', 0)
        masks = row.get('source_armor_masks_sha256', {})
        hashes = row.get('outputs_sha256', {})
        hands = row.get('hands', {})
        if (row.get('schema') != SCHEMA or not row.get('armor_mask_exact') or
                hands.get('procedural_fallback') is not False or
                hands.get('geometry') != 'owned first-person hands, full source geometry' or
                not hands.get('model') or len(hands.get('geometry_sha256', '')) != 64 or
                len(files) != MELEE_FRAMES or len(frames) != MELEE_FRAMES or len(ticks) != MELEE_FRAMES or
                len(set(frames)) != MELEE_FRAMES or frames != sorted(frames) or
                len(set(ticks)) != MELEE_FRAMES or ticks != sorted(ticks) or
                not 8 <= clip_ticks <= 255 or ticks[0] != 0 or ticks[-1] >= clip_ticks or
                set(masks) != set(files) or set(hashes) != set(files)):
            raise ValueError('Invalid source melee contract entry: ' + name)
        expected_files = ['%s_melee_%d.png' % (name, i) for i in range(MELEE_FRAMES)]
        if files != expected_files:
            raise ValueError('Unexpected melee frame filenames: ' + name)
        for fname in files:
            path = folder / fname
            if not path.is_file():
                raise ValueError('Missing source melee frame: ' + fname)
            if hashlib.sha256(path.read_bytes()).hexdigest() != hashes[fname]:
                raise ValueError('Stale source melee frame hash: ' + fname)
            with Image.open(path) as im:
                rgba = im.convert('RGBA')
                if rgba.size != (240, 160):
                    raise ValueError('Invalid source melee frame dimensions: ' + fname)
                pixels = list(rgba.getdata())
                op = sum(1 for p in pixels if p[3] > 0)
                if op < 1200:
                    raise ValueError('Blank or clipped source melee frame: %s (%d px)' % (fname, op))
                mask = bytes(bool(p[3] and p[:3] in KEYS) for p in pixels)
                if hashlib.sha256(mask).hexdigest() != masks[fname]:
                    raise ValueError('Source melee armor mask mismatch: ' + fname)
    return data
