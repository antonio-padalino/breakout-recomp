"""Redraw the game's font in the HD texture pages with a real typeface: Saira (SIL Open Font
License, third_party/fonts/Saira.ttf), at its widest and semi-bold, the closest free match to
the game's wide, rounded-square techno lettering (tested against Play, Exo 2, Oxanium,
Orbitron, Michroma, Kanit, Encode Sans Expanded, Bai Jamjuree and others).

The AI upscale (tools/hd_textures.py) sharpens the 12-16 pixel bitmap letters into something
crisper and thinner than the original; drawing the letters from outlines instead gives clean,
even strokes, and a slight softness keeps the original's mellow look.

The font lives in fixed grids (found on the original pages):
  <world>_tpage0  large font, 24x24 cells, 10 per row
  <world>_tpage8  medium font, 16x18 cells, 10 per row; small font below it, 12x12 cells,
                  20 per row, from y 183
  font9x10        small font, 9x10 cells, 20 per row (top left), over remains of the large font
Each glyph is drawn into the box the original glyph covers (so spacing, accents and the game's
own character widths are unchanged), on top of the page's packed HD texture; icons and button
prompts on the same pages keep their upscaled pictures.

Usage: python -I tools/hd_font.py   (after tools/hd_textures.py update; re-run after a re-pack)
"""
import glob
import os
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from hd_textures import write_dds  # noqa: E402

GFX = os.path.join(ROOT, "game", "installed", "Graphics", "graphics")
HD = os.path.join(ROOT, "game", "textures", "hd")
FONT = os.path.join(ROOT, "third_party", "fonts", "Saira.ttf")
WEIGHT, WIDTH = 620, 125
SOFT = 0.8                      # blur radius in HD pixels: the original's mellow edge

BIG_ROWS = ["ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZÀÁÂÃ", "ÄÅÆÇÈÉÊËÌÍ", "ÎÏÐÑÒÓÔÕÖØ", "ŒÙÚÛÜÝŸ¿¡",
            "1234567890", "!,.'-+\\/*%", "()&™@©?"]
SMALL_ROWS = ["ABCDEFGHIJ1234567890", "KLMNOPQRST!,.'-+\\/*%", "UVWXYZÀÁÂÃ()&™@©?", "ÄÅÆÇÈÉÊËÌÍ",
              "ÎÏÐÑÒÓÔÕÖØ", "ŒÙÚÛÜÝŸ¿¡"]


def grid(rows, x0, y0, cw, ch, only=None):
    """(char, cell rect) for a font grid; only: set of (row, col) to keep"""
    out = []
    for r, s in enumerate(rows):
        for c, chx in enumerate(s):
            if only is None or (r, c) in only:
                out.append((chx, (x0 + c * cw, y0 + r * ch, x0 + (c + 1) * cw, y0 + (r + 1) * ch)))
    return out


def layouts(key):
    if key.endswith("_tpage0"):
        return grid(BIG_ROWS, 0, 0, 24, 24)
    if key.endswith("_tpage8"):
        return grid(BIG_ROWS, 0, 0, 16, 18) + grid(SMALL_ROWS, 0, 183, 12, 12)
    if key == "font9x10":
        big = {(r, c) for r in range(3, 9) for c in range(10)} | {(r, c) for r in range(3) for c in (8, 9)}
        return grid(SMALL_ROWS, 0, 1, 9, 10) + grid(BIG_ROWS, 0, 0, 24, 24, big)
    return []


def font(size):
    f = ImageFont.truetype(FONT, size)
    axes = f.get_variation_axes()
    vals = []
    for a in axes:
        n = a["name"] if isinstance(a["name"], str) else a["name"].decode()
        v = WEIGHT if n.lower().startswith("weight") else WIDTH if n.lower().startswith("width") else a["default"]
        vals.append(max(a["minimum"], min(a["maximum"], v)))
    f.set_variation_by_axes(vals)
    return f


BIGF = font(400)


def glyph(ch, w, h):
    """coverage of ch fitted to w x h (rendered large, scaled down: even anti-aliasing)"""
    im = Image.new("L", (1200, 1200), 0)
    ImageDraw.Draw(im).text((300, 300), ch, font=BIGF, fill=255)
    box = im.getbbox()
    if not box:
        return np.zeros((h, w), np.float32)
    g = im.crop(box).resize((w, h), Image.LANCZOS)
    if SOFT:
        pad = Image.new("L", (w + 4, h + 4), 0)
        pad.paste(g, (2, 2))
        g = pad.filter(ImageFilter.GaussianBlur(SOFT)).crop((2, 2, w + 2, h + 2))
    return np.clip(np.asarray(g, np.float32) / 255, 0, 1)


INK, WHITE = 16 / 255, 248 / 255           # the original's outline and letter greys


def outline(cov, r):
    """coverage grown by r pixels with a round pen: where the dark outline is opaque"""
    out = cov.copy()
    h, w = cov.shape
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            d = (dx * dx + dy * dy) ** 0.5
            if d > r + 0.5:
                continue
            k = min(1.0, r + 0.5 - d)                  # a soft rim at the pen's edge
            sh = np.zeros_like(cov)
            sh[max(0, dy):h + min(0, dy), max(0, dx):w + min(0, dx)] = \
                cov[max(0, -dy):h + min(0, -dy), max(0, -dx):w + min(0, -dx)]
            out = np.maximum(out, sh * k)
    return np.clip(out * 1.5, 0, 1)


def read_dds(path):
    d = open(path, "rb").read()
    h, w = struct.unpack_from("<II", d, 12)
    a = np.frombuffer(d, np.uint8, w * h * 4, 128).reshape(h, w, 4)
    return a[..., [2, 1, 0, 3]].astype(np.float32) / 255           # RGBA


def mips(img):
    levels = [img]
    while max(levels[-1].shape[:2]) > 1:
        lv = levels[-1]
        hh, ww = max(lv.shape[0] // 2, 1), max(lv.shape[1] // 2, 1)
        levels.append(np.asarray(Image.fromarray((lv * 255 + 0.5).astype(np.uint8), "RGBA").resize(
            (ww, hh), Image.BOX), np.float32) / 255)
    return [(lv * 255 + 0.5).astype(np.uint8) for lv in levels]


def page_source(key):
    if key == "font9x10":
        return os.path.join(GFX, "FONT9X10.bmp")
    world, tp = key.split("_")
    return os.path.join(GFX, world, tp + ".bmp")


def main():
    keys = [os.path.basename(p)[:-4] for p in glob.glob(os.path.join(HD, "*.dds"))]
    keys = sorted(k for k in keys if layouts(k))
    if not keys:
        sys.exit("no packed font pages in game/textures/hd: run tools/hd_textures.py update first")
    for key in keys:
        src = np.asarray(Image.open(page_source(key)).convert("L"), np.float32) / 255
        hd = read_dds(os.path.join(HD, key + ".dds"))
        S = hd.shape[0] // src.shape[0]
        n = 0
        for ch, (x0, y0, x1, y1) in layouts(key):
            cell = src[y0:y1, x0:x1]
            ys, xs = np.where(cell > 0)
            if not len(ys):
                continue
            # the original box includes the glyph's 1-pixel dark outline (grey 16, opaque: the
            # black rim around the game's text); the letter fills the box inside it
            gx0, gy0, gx1, gy1 = x0 + xs.min(), y0 + ys.min(), x0 + xs.max() + 1, y0 + ys.max() + 1
            if gx1 - gx0 < 3 or gy1 - gy0 < 3:
                continue
            gw, gh = (gx1 - gx0) * S, (gy1 - gy0) * S
            cov = np.zeros((gh, gw), np.float32)
            cov[S:gh - S, S:gw - S] = glyph(ch, gw - 2 * S, gh - 2 * S)
            ring = outline(cov, S)
            hd[y0 * S:y1 * S, x0 * S:x1 * S] = 0                     # the whole cell: no AI remains
            region = hd[gy0 * S:gy1 * S, gx0 * S:gx1 * S]
            grey = INK + (WHITE - INK) * cov
            region[..., 0] = region[..., 1] = region[..., 2] = grey
            region[..., 3] = np.where(ring < 0.04, 0, ring)
            n += 1
        write_dds(os.path.join(HD, key + ".dds"), mips(hd))
        print(f"{key}: {n} glyphs")


if __name__ == "__main__":
    main()
