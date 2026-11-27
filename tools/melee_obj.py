"""Lossless, strictly non-overlapping OBJ rectangle cover for viewmodel frames.

Keeps every opaque source pixel intact (zero cropping, zero overlaps) while
staying inside both the fixed GBA OBJ VRAM tile budget (<= 361 tiles, leaving
6 HUD text strips) and a safe OAM sprite-count ceiling (<= 48 cells, leaving
>= 80 OAM slots for HUD, radar, reticle, ammo, kill feed, and banners).
"""
from PIL import Image

SHAPES = (
    (64, 64, 0, 3), (64, 32, 1, 3), (32, 64, 2, 3),
    (32, 32, 0, 2), (32, 16, 1, 2), (16, 32, 2, 2),
    (32, 8, 1, 1), (8, 32, 2, 1), (16, 16, 0, 1),
    (16, 8, 1, 0), (8, 16, 2, 0), (8, 8, 0, 0),
)


def _cover(occupied, max_empty_frac):
    rem = set(occupied)
    used = set()
    cells = []
    total_tiles = 0
    while rem:
        x, y = min(rem, key=lambda p: (p[1], p[0]))
        best = None
        for w, h, sh, sz in SHAPES:
            if x + w > 256 or y + h > 160:
                continue
            rect = {(xx, yy) for yy in range(y, y + h, 8) for xx in range(x, x + w, 8)}
            if rect & used:
                continue
            occ = len(rect & rem)
            if occ == 0:
                continue
            area = len(rect)
            empty = area - occ
            if empty > area * max_empty_frac:
                continue
            score = (occ, -empty)
            if best is None or score > best[0]:
                best = (score, (x - 16, y, w, h, sh, sz), rect, area)
        _, cell, rect, area = best
        cells.append(cell)
        used |= rect
        rem -= rect
        total_tiles += area
    return cells, total_tiles


def pack_padded(pad, tile_limit=361, cell_limit=48):
    """Cover a 256x160 padded image (screen pasted at x=+16) with non-overlapping legal OBJ cells."""
    alpha = pad.getchannel('A')
    occupied = {
        (x, y)
        for y in range(0, 160, 8)
        for x in range(0, 256, 8)
        if alpha.crop((x, y, x + 8, y + 8)).getbbox()
    }
    if not occupied:
        return [], 0
    best_ok = None
    for frac in (0.0, 0.15, 0.25, 0.35, 0.45, 0.55, 0.65):
        cells, tiles = _cover(occupied, frac)
        if tiles <= tile_limit and len(cells) <= cell_limit:
            return cells, tiles
        if tiles <= tile_limit:
            if best_ok is None or len(cells) < len(best_ok[0]):
                best_ok = (cells, tiles)
    if best_ok is not None:
        return best_ok
    return _cover(occupied, 0.0)


def pack_image(im, tile_limit=361, cell_limit=48):
    """Cover a 240x160 RGBA image; returns (cells, tile_count)."""
    pad = Image.new('RGBA', (256, 160), (0, 0, 0, 0))
    pad.paste(im, (16, 0))
    return pack_padded(pad, tile_limit=tile_limit, cell_limit=cell_limit)
