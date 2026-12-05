"""Steam library art for the recompiled Breakout, made from the game's own artwork, upscaled 4x.

Sources (from the installed game, game/installed/Graphics/graphics):
  frontend.bmp  the 640x480 title painting (dragon, brick creature, stone BREAKOUT, the ball),
                with the publisher logos painted out (the clouds filled in from around them)
  breakout.bmp  the comic BREAKOUT logo of the game's menus (white background -> transparent)
Upscaled with Real-ESRGAN (third_party/realesrgan: x4plus for the painting, x4plus-anime for
the logo), then composed into:
  out/capsule.png  600x900   library grid (portrait)
  out/wide.png     920x430   wide capsule (recent games, horizontal grid)
  out/hero.png     1920x620  banner at the top of the game's page
  out/logo.png               transparent logo over the hero
  out/icon.png     256x256   the ball, for the shortcut, and assets/breakout.ico for the exe

Usage: python -I tools/steam_art.py [out_dir]   (default game/steam_art; game/ is git-ignored:
the art is derived from the game's copyrighted files, so it stays out of the repository)
"""
import os
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GFX = os.path.join(ROOT, "game", "installed", "Graphics", "graphics")
ESRGAN = os.path.join(ROOT, "third_party", "realesrgan", "realesrgan-ncnn-vulkan.exe")

# publisher logo boxes on frontend.bmp (x0, y0, x1, y1, inclusive; measured from their colours)
LOGO_BOXES = [(35, 304, 118, 419), (196, 373, 452, 417), (516, 315, 593, 417)]
MARGIN = 6                                             # their anti-aliased edges


def upscale(img, model):
    with tempfile.TemporaryDirectory() as d:
        src, dst = os.path.join(d, "in.png"), os.path.join(d, "out.png")
        img.save(src)
        subprocess.run([ESRGAN, "-i", src, "-o", dst, "-n", model, "-s", "4"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=os.path.dirname(ESRGAN))
        return Image.open(dst).convert(img.mode).copy()


def fill_holes(rgb, mask):
    """push-pull: the masked pixels from ever coarser averages of the known ones"""
    a = rgb.astype(np.float64)
    w = (~mask).astype(np.float64)
    levels = []
    while min(a.shape[:2]) > 2:
        levels.append((a, w))
        h2, w2 = (a.shape[0] + 1) // 2, (a.shape[1] + 1) // 2
        pa = np.zeros((h2 * 2, w2 * 2, 3)); pw = np.zeros((h2 * 2, w2 * 2))
        pa[:a.shape[0], :a.shape[1]] = a * w[..., None]; pw[:a.shape[0], :a.shape[1]] = w
        sa = pa.reshape(h2, 2, w2, 2, 3).sum((1, 3)); sw = pw.reshape(h2, 2, w2, 2).sum((1, 3))
        a = np.where(sw[..., None] > 0, sa / np.maximum(sw, 1e-9)[..., None], 0)
        w = np.minimum(sw, 1.0)
    for fa, fw in reversed(levels):
        up = np.repeat(np.repeat(a, 2, 0), 2, 1)[:fa.shape[0], :fa.shape[1]]
        up = np.asarray(Image.fromarray(np.clip(up, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1)),
                        dtype=np.float64)
        a = fa * fw[..., None] + up * (1 - fw[..., None])
    return a


def cloud_noise(h, w, seed=7):
    """fractal value noise in -1..1: soft cloud texture"""
    rng = np.random.default_rng(seed)
    out = np.zeros((h, w))
    amp, total = 1.0, 0.0
    for cells in (3, 6, 12, 24, 48):
        g = rng.random((cells, int(cells * w / h) + 1)) * 255
        out += amp * (np.asarray(Image.fromarray(g.astype(np.uint8)).resize((w, h), Image.BICUBIC), dtype=np.float64) / 127.5 - 1)
        total += amp
        amp *= 0.55
    return out / total


KEEP_H = 352      # the painting above the logos' lower parts: all the art needs


def clean_painting():
    """frontend.bmp down to KEEP_H rows, the tops of the publisher logos that reach into them
    replaced by the sky just above, mirrored (soft edges)"""
    img = Image.open(os.path.join(GFX, "frontend.bmp")).convert("RGB")
    rgb = np.asarray(img).astype(np.float64)
    out = rgb.copy()
    F = 8                                              # feather
    for x0, y0, x1, y1 in LOGO_BOXES:
        x0, y0, x1 = x0 - MARGIN, y0 - MARGIN, x1 + MARGIN
        if y0 >= KEEP_H:
            continue
        for y in range(y0 - F, KEEP_H):
            src = max(0, 2 * y0 - y - 1)               # mirrored about the box top
            for x in range(max(0, x0 - F), min(640, x1 + F + 1)):
                wy = min(1.0, (y - (y0 - F)) / F)
                wx = min(1.0, (x - (x0 - F)) / F, ((x1 + F) - x) / F)
                w = max(0.0, min(wy, wx))
                out[y, x] = rgb[y, x] * (1 - w) + rgb[src, x] * w
    soft = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(2))
    m = np.zeros(rgb.shape[:2])
    for x0, y0, x1, y1 in LOGO_BOXES:
        m[y0 - MARGIN:y1 + MARGIN, x0 - MARGIN:x1 + MARGIN] = 1
    m = np.asarray(Image.fromarray((m * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(4)), dtype=np.float64)[..., None] / 255
    out = out * (1 - m) + np.asarray(soft, dtype=np.float64) * m   # mirrored sky a little softer, as the clouds are
    return Image.fromarray(np.clip(out[:KEEP_H], 0, 255).astype(np.uint8))


def logo_rgba():
    img = Image.open(os.path.join(GFX, "breakout.bmp")).convert("RGB")
    rgb = np.asarray(img).astype(int)
    h, w = rgb.shape[:2]
    white = (rgb.min(2) > 225)
    bg = np.zeros((h, w), bool)                        # flood fill the white from the borders
    stack = [(y, x) for y in range(h) for x in (0, w - 1)] + [(y, x) for x in range(w) for y in (0, h - 1)]
    while stack:
        y, x = stack.pop()
        if 0 <= y < h and 0 <= x < w and white[y, x] and not bg[y, x]:
            bg[y, x] = True
            stack += [(y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)]
    big = upscale(img, "realesrgan-x4plus-anime")
    alpha = Image.fromarray(((~bg) * 255).astype(np.uint8)).resize(big.size, Image.BILINEAR)
    alpha = alpha.filter(ImageFilter.GaussianBlur(1.5)).point(lambda v: 0 if v < 70 else 255 if v > 185 else (v - 70) * 255 // 115)
    rgba = big.convert("RGBA")
    rgba.putalpha(alpha)
    return rgba.crop(rgba.getbbox())


def sky(paint, w, h):
    """a night sky of soft clouds in the painting's colours (its deep blue, its lavender clouds)"""
    a = np.asarray(paint, dtype=np.float64)
    deep = a[:30, :, :].reshape(-1, 3).mean(0)                  # the dark blue across the top
    cloud = a[60:200, 560:640, :].reshape(-1, 3)                # clouds right of the creatures
    cloud = cloud[cloud.sum(1) > np.percentile(cloud.sum(1), 70)].mean(0)
    n = cloud_noise(h, w, seed=3)
    t = np.clip(0.45 + 0.9 * n, 0, 1)[..., None]
    t = t * t * (3 - 2 * t)
    col = deep * (1 - t) + cloud * t
    yy = np.linspace(0, 1, h)[:, None, None]
    col *= 0.85 - 0.35 * np.abs(yy - 0.5) * 2 * 0.8               # darker towards top and bottom
    return Image.fromarray(np.clip(col, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(2))


def mirror_extend(img, top, bottom):
    """img with `top` / `bottom` pixels added: the edge rows mirrored, blurred and darkened"""
    w, h = img.size
    out = Image.new("RGB", (w, h + top + bottom))
    out.paste(img, (0, top))
    for n, flip_src, at, dark in ((top, img.crop((0, 0, w, top)), 0, "top"), (bottom, img.crop((0, h - bottom, w, h)), top + h, "bottom")):
        if n <= 0:
            continue
        m = flip_src.transpose(Image.FLIP_TOP_BOTTOM).filter(ImageFilter.GaussianBlur(10))
        a = np.asarray(m, dtype=np.float64)
        ramp = np.linspace(1.0, 0.45, n)[:, None, None] if dark == "bottom" else np.linspace(0.45, 1.0, n)[:, None, None]
        out.paste(Image.fromarray((a * ramp).astype(np.uint8)), (0, at))
    # soften the seams
    blur = out.filter(ImageFilter.GaussianBlur(4))
    mask = Image.new("L", out.size, 0)
    for y in (top, top + h):
        mask.paste(255, (0, max(0, y - 6), w, min(out.size[1], y + 6)))
    return Image.composite(blur, out, mask.filter(ImageFilter.GaussianBlur(3)))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "game", "steam_art")
    os.makedirs(out, exist_ok=True)
    paint = clean_painting()
    paint.save(os.path.join(out, "painting_clean.png"))
    big = upscale(paint, "realesrgan-x4plus")          # 2560 x 1408
    big.save(os.path.join(out, "painting_4x.png"))
    S = 4

    # wide capsule 920x430: the whole title group
    y0 = 36
    wide = big.crop((0, y0 * S, 640 * S, int((y0 + 640 * 430 / 920) * S))).resize((920, 430), Image.LANCZOS)
    wide.save(os.path.join(out, "wide.png"))

    # hero 1920x620: the creatures above the title, which the logo replaces
    y0 = 14
    hero = big.crop((0, y0 * S, 640 * S, int((y0 + 640 * 620 / 1920) * S))).resize((1920, 620), Image.LANCZOS)
    hero.save(os.path.join(out, "hero.png"))

    # portrait capsule 600x900: the title group over a blurred, darkened wider view of the
    # painting, faded in at the top and bottom
    x0, x1 = 92, 548
    part = big.crop((x0 * S, 0, x1 * S, KEEP_H * S))
    ph = round(600 * part.size[1] / part.size[0])
    part = part.resize((600, ph), Image.LANCZOS)
    bg = sky(paint, 600, 900)
    top = 220
    fade = np.ones((ph, 600))
    r = np.arange(70) / 70.0
    fade[:70] *= (r * r * (3 - 2 * r))[:, None]
    fade[-90:] *= (1 - np.arange(90) / 90.0)[:, None] ** 1.5
    cap = bg.copy()
    cap.paste(part, (0, top), Image.fromarray((fade * 255).astype(np.uint8)))
    cap.save(os.path.join(out, "capsule.png"))

    logo = logo_rgba()
    logo.save(os.path.join(out, "logo.png"))

    # icon: the glass ball with the face, from the middle of the stone title
    ball = ball_icon(big)
    ball.save(os.path.join(out, "icon.png"))
    os.makedirs(os.path.join(ROOT, "assets"), exist_ok=True)
    ball.save(os.path.join(ROOT, "assets", "breakout.ico"), sizes=[(256, 256), (64, 64), (48, 48), (32, 32), (16, 16)])
    print("art in", out)


def ball_icon(big, S=4):
    """the ball (an ellipse around (293, 290.5), radii 48 x 42 on the 640x480 painting), cut out
    of the upscaled painting, 256x256 with a transparent background"""
    cx, cy, rx, ry = 293 * S, 290.5 * S, 48 * S, 42 * S
    box = (int(cx - rx), int(cy - ry), int(cx + rx), int(cy + ry))
    part = big.crop(box).convert("RGBA")
    k = 4                                              # antialiased edge: drawn 4x, scaled down
    m = Image.new("L", (part.size[0] * k, part.size[1] * k), 0)
    from PIL import ImageDraw
    ImageDraw.Draw(m).ellipse((k, k, m.size[0] - k, m.size[1] - k), fill=255)
    part.putalpha(m.resize(part.size, Image.LANCZOS))
    scale = 248 / max(part.size)
    part = part.resize((round(part.size[0] * scale), round(part.size[1] * scale)), Image.LANCZOS)
    icon = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
    icon.paste(part, ((256 - part.size[0]) // 2, (256 - part.size[1]) // 2), part)
    return icon


if __name__ == "__main__":
    main()
