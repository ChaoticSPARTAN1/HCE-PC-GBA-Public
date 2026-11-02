"""Shared pixel-art helpers for the Quick Battle art generators.

Everything draws into an RGBA Pillow image with fully opaque pixels; alpha is
either 0 or 255. Colours are (r, g, b) tuples. The helpers are deliberately
small and "dumb" so each generator script reads like a drawing recipe.
"""
from __future__ import annotations

import os
from PIL import Image, ImageDraw

ART_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
TRANSPARENT = (0, 0, 0, 0)


def out_path(rel: str) -> str:
    path = os.path.join(ART_ROOT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return path


class Canvas:
    """Thin wrapper around an RGBA image with integer pixel ops."""

    def __init__(self, w: int, h: int, bg=None):
        self.w, self.h = w, h
        self.img = Image.new("RGBA", (w, h), TRANSPARENT if bg is None else (*bg, 255))
        self.px = self.img.load()

    # -- primitives ---------------------------------------------------------
    def put(self, x: int, y: int, c) -> None:
        if c is None:
            return
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[x, y] = (c[0], c[1], c[2], 255)

    def clear(self, x: int, y: int) -> None:
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[x, y] = TRANSPARENT

    def get(self, x: int, y: int):
        if 0 <= x < self.w and 0 <= y < self.h:
            p = self.px[x, y]
            return None if p[3] == 0 else p[:3]
        return None

    def opaque(self, x: int, y: int) -> bool:
        return self.get(x, y) is not None

    def rect(self, x: int, y: int, w: int, h: int, c) -> None:
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.put(xx, yy, c)

    def frame(self, x: int, y: int, w: int, h: int, c) -> None:
        for xx in range(x, x + w):
            self.put(xx, y, c)
            self.put(xx, y + h - 1, c)
        for yy in range(y, y + h):
            self.put(x, yy, c)
            self.put(x + w - 1, yy, c)

    def hline(self, x0: int, x1: int, y: int, c) -> None:
        if x1 < x0:
            x0, x1 = x1, x0
        for xx in range(x0, x1 + 1):
            self.put(xx, y, c)

    def vline(self, x: int, y0: int, y1: int, c) -> None:
        if y1 < y0:
            y0, y1 = y1, y0
        for yy in range(y0, y1 + 1):
            self.put(x, yy, c)

    def line(self, x0: int, y0: int, x1: int, y1: int, c) -> None:
        dx, dy = abs(x1 - x0), -abs(y1 - y0)
        sx = 1 if x0 < x1 else -1
        sy = 1 if y0 < y1 else -1
        err = dx + dy
        while True:
            self.put(x0, y0, c)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 >= dy:
                err += dy
                x0 += sx
            if e2 <= dx:
                err += dx
                y0 += sy

    def ellipse(self, cx: float, cy: float, rx: float, ry: float, c) -> None:
        """Filled ellipse centred on pixel centres (cx, cy)."""
        x0, x1 = int(cx - rx - 1), int(cx + rx + 1)
        y0, y1 = int(cy - ry - 1), int(cy + ry + 1)
        for yy in range(y0, y1 + 1):
            for xx in range(x0, x1 + 1):
                nx = (xx - cx) / rx if rx > 0 else 0
                ny = (yy - cy) / ry if ry > 0 else 0
                if nx * nx + ny * ny <= 1.0:
                    self.put(xx, yy, c)

    def disc(self, cx: float, cy: float, r: float, c) -> None:
        self.ellipse(cx, cy, r, r, c)

    def ring(self, cx: float, cy: float, r: float, c, thick: float = 1.0) -> None:
        x0, x1 = int(cx - r - 1), int(cx + r + 1)
        y0, y1 = int(cy - r - 1), int(cy + r + 1)
        for yy in range(y0, y1 + 1):
            for xx in range(x0, x1 + 1):
                d = ((xx - cx) ** 2 + (yy - cy) ** 2) ** 0.5
                if r - thick < d <= r:
                    self.put(xx, yy, c)

    def poly(self, pts, c) -> None:
        """Filled polygon via Pillow, then copied as opaque pixels."""
        mask = Image.new("L", (self.w, self.h), 0)
        ImageDraw.Draw(mask).polygon([(float(x), float(y)) for x, y in pts], fill=255)
        mp = mask.load()
        for yy in range(self.h):
            for xx in range(self.w):
                if mp[xx, yy]:
                    self.put(xx, yy, c)

    def blit(self, other: "Canvas", x: int, y: int, flip_x: bool = False) -> None:
        for yy in range(other.h):
            for xx in range(other.w):
                c = other.get(xx, yy)
                if c is not None:
                    sx = other.w - 1 - xx if flip_x else xx
                    self.put(x + sx, y + yy, c)

    def paste_region(self, other: "Canvas", sx: int, sy: int, w: int, h: int, dx: int, dy: int) -> None:
        for yy in range(h):
            for xx in range(w):
                c = other.get(sx + xx, sy + yy)
                if c is not None:
                    self.put(dx + xx, dy + yy, c)

    def shift(self, dx: int, dy: int) -> "Canvas":
        out = Canvas(self.w, self.h)
        out.blit(self, dx, dy)
        return out

    def flipped(self) -> "Canvas":
        out = Canvas(self.w, self.h)
        out.blit(self, 0, 0, flip_x=True)
        return out

    def outline(self, c, region=None, diagonal: bool = False) -> None:
        """Add a 1px outline of colour c around every opaque pixel (into transparent)."""
        if region is None:
            x0, y0, x1, y1 = 0, 0, self.w, self.h
        else:
            x0, y0, x1, y1 = region
        src = {(x, y) for y in range(y0, y1) for x in range(x0, x1) if self.opaque(x, y)}
        nbrs = [(1, 0), (-1, 0), (0, 1), (0, -1)]
        if diagonal:
            nbrs += [(1, 1), (-1, 1), (1, -1), (-1, -1)]
        for (x, y) in src:
            for dx, dy in nbrs:
                nx, ny = x + dx, y + dy
                if x0 <= nx < x1 and y0 <= ny < y1 and (nx, ny) not in src:
                    self.put(nx, ny, c)

    def sprite(self, rows, key, x: int = 0, y: int = 0) -> None:
        """Paint from a list of strings, mapping characters to colours via key.
        '.' or ' ' are transparent (skipped)."""
        for yy, row in enumerate(rows):
            for xx, ch in enumerate(row):
                if ch in ".  ":
                    continue
                c = key.get(ch)
                if c is not None:
                    self.put(x + xx, y + yy, c)

    def dither_rect(self, x: int, y: int, w: int, h: int, a, b, phase: int = 0) -> None:
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.put(xx, yy, a if (xx + yy + phase) % 2 == 0 else b)

    def count_colours(self) -> int:
        return len({self.get(x, y) for y in range(self.h) for x in range(self.w)} - {None})

    def colours(self):
        return {self.get(x, y) for y in range(self.h) for x in range(self.w)} - {None}

    def remap(self, mapping) -> None:
        for yy in range(self.h):
            for xx in range(self.w):
                c = self.get(xx, yy)
                if c in mapping:
                    self.put(xx, yy, mapping[c])

    def save(self, rel: str) -> str:
        path = out_path(rel)
        self.img.save(path)
        return path


# -- colour helpers -------------------------------------------------------------

def clamp(v: float) -> int:
    return max(0, min(255, int(round(v))))


def mix(a, b, t: float):
    return (clamp(a[0] + (b[0] - a[0]) * t), clamp(a[1] + (b[1] - a[1]) * t), clamp(a[2] + (b[2] - a[2]) * t))


def shade(c, f: float):
    """Multiply brightness (f<1 darker, f>1 lighter)."""
    return (clamp(c[0] * f), clamp(c[1] * f), clamp(c[2] * f))


def ramp(base, n: int = 4, dark=(10, 10, 20), light=(255, 255, 240)):
    """Return n colours from dark to light passing through base at the middle."""
    out = []
    for i in range(n):
        t = i / (n - 1)
        if t < 0.5:
            out.append(mix(mix(dark, base, 0.35), base, t * 2))
        else:
            out.append(mix(base, mix(light, base, 0.45), (t - 0.5) * 2))
    return out


def reduce_colours(canvas: Canvas, limit: int) -> Canvas:
    """Quantise the opaque pixels of canvas to at most `limit` colours (no dither).
    Transparent pixels stay transparent."""
    if canvas.count_colours() <= limit:
        return canvas
    rgb = Image.new("RGB", (canvas.w, canvas.h), (0, 0, 0))
    rp = rgb.load()
    for y in range(canvas.h):
        for x in range(canvas.w):
            c = canvas.get(x, y)
            if c is not None:
                rp[x, y] = c
    q = rgb.quantize(colors=limit, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).convert("RGB")
    qp = q.load()
    out = Canvas(canvas.w, canvas.h)
    for y in range(canvas.h):
        for x in range(canvas.w):
            if canvas.opaque(x, y):
                out.put(x, y, qp[x, y])
    return out


def snap_to_palette(canvas: Canvas, palette) -> None:
    """Replace every opaque pixel with the nearest colour from palette (in place)."""
    cache = {}
    for y in range(canvas.h):
        for x in range(canvas.w):
            c = canvas.get(x, y)
            if c is None or c in palette:
                continue
            if c not in cache:
                cache[c] = min(palette, key=lambda p: (p[0] - c[0]) ** 2 + (p[1] - c[1]) ** 2 + (p[2] - c[2]) ** 2)
            canvas.put(x, y, cache[c])


# -- team colour key (spec) -----------------------------------------------------
TEAM_LIGHT = (0xFF, 0x00, 0xFF)
TEAM_MID = (0xC0, 0x00, 0xC0)
TEAM_DARK = (0x80, 0x00, 0x80)
VISOR_GOLD = (0xF0, 0xB0, 0x20)
VISOR_GOLD_HI = (0xFF, 0xE0, 0x80)
OUTLINE = (0x10, 0x10, 0x18)
