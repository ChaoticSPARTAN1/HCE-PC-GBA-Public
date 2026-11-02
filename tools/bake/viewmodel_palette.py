"""Retain small, actually rendered source material hues in a native OBJ bank."""
from collections import Counter
import hashlib

import pixel

REVISION = 'visible-source-material-colors-v1'


def capture(frame, ss):
    image, _ = pixel.downsample(frame, ss, threshold=.45, edge_darken=.2)
    width, height = image.size
    eligible = bytearray(width * height)
    for y in range(height):
        for x in range(width):
            count = 0
            for dy in range(ss):
                start = (y * ss + dy) * frame.w + x * ss
                count += sum(frame.source_surface[start + dx] and frame.e[start + dx] <= .001
                             for dx in range(ss))
            eligible[y * width + x] = count >= (ss * ss + 1) // 2
    return image, bytes(eligible)


def anchors(image, capture_data, sources):
    if capture_data is None:
        return []
    before, mask = capture_data
    if before.size != image.size or len(mask) != image.width * image.height:
        raise ValueError('Source material palette mask dimensions changed')
    pixels = list(image.convert('RGBA').getdata())
    prior = list(before.convert('RGBA').getdata())
    rows, seen = [], set()
    for source in sources:
        tint = source['perpendicular_tint']
        lo, hi = min(tint), max(tint)
        if hi <= 0 or hi - lo < hi * .2:
            continue
        major = [i for i, c in enumerate(tint) if c >= hi - (hi - lo) * .2]
        minor = [i for i in range(3) if i not in major]
        if not minor:
            continue
        candidates = Counter()
        for index, (p, old) in enumerate(zip(pixels, prior)):
            if (not mask[index] or not p[3] or p[:3] in pixel.TEAM_KEYS.values() or
                    max(abs(p[i] - old[i]) for i in range(3)) > 1):
                continue
            native = tuple(v >> 3 for v in p[:3])
            if min(native[i] for i in major) > max(native[i] for i in minor):
                candidates[p[:3]] += 1
        if not candidates:
            continue
        # The medoid is an actual rendered source pixel, never a new tint.
        def cost(color):
            return sum(n * sum(w * (a - b) ** 2 for w, a, b in zip((3, 4, 2), color, other))
                       for other, n in candidates.items()), color
        color = min(candidates, key=cost)
        if color in seen:
            continue
        seen.add(color)
        coordinate = next(i for i, p in enumerate(pixels) if mask[i] and p[:3] == color and p[3] and
                          max(abs(p[k] - prior[i][k]) for k in range(3)) <= 1)
        rows.append(dict(rgb=list(color), shader=source['shader'],
                         source_pixel=[coordinate % image.width, coordinate // image.width],
                         source_perpendicular_tint=list(tint), eligible_source_pixels=sum(candidates.values()),
                         rule='Visible source reflective body, native hue class; actual rendered weighted medoid; no hand, armor or glow pixels',
                         source_image_rgba_sha256=hashlib.sha256(image.convert('RGBA').tobytes()).hexdigest()))
    return rows


def proof(image, capture_data, selected, idle, out_path):
    from PIL import Image
    before, mask = capture_data
    pixels, prior = list(image.convert('RGBA').getdata()), list(before.convert('RGBA').getdata())
    eligible = bytes(255 if mask[i] and p[3] and p[:3] not in pixel.TEAM_KEYS.values() and
                     max(abs(p[k] - prior[i][k]) for k in range(3)) <= 1 else 0
                     for i, p in enumerate(pixels))
    stem = idle.stem
    source = out_path('weapons/' + stem + '_palette_source.png')
    mask_file = out_path('weapons/' + stem + '_palette_mask.png')
    image.save(source)
    Image.frombytes('L', image.size, eligible).save(mask_file)
    with Image.open(idle) as saved:
        actual = saved.convert('RGBA')
    for row in selected:
        point = tuple(row['source_pixel'])
        if actual.getpixel(point) != tuple(row['rgb']) + (255,):
            raise ValueError('Source material representative was lost before the color proof was written')
    return dict(schema='visible-source-material-proof-v1', source_image_file=source.name,
                source_mask_file=mask_file.name,
                source_image_file_sha256=hashlib.sha256(source.read_bytes()).hexdigest(),
                source_mask_file_sha256=hashlib.sha256(mask_file.read_bytes()).hexdigest(),
                source_image_rgba_sha256=hashlib.sha256(image.convert('RGBA').tobytes()).hexdigest(),
                source_mask_pixels_sha256=hashlib.sha256(eligible).hexdigest(),
                idle_file_sha256=hashlib.sha256(idle.read_bytes()).hexdigest())


def quantise(images, count, reserved, key_maps, selected=()):
    colors = [tuple(row['rgb']) for row in selected]
    if len(colors) > 2 or len(reserved) + len(colors) >= count:
        raise ValueError('Too many source material palette colors')
    return pixel.quantise(images, count, reserved=[*reserved, *colors], key_maps=key_maps)
