"""Generates the Mocha brand mark assets in the chunky pixel-block style of Matcha's icons.

The Mark: a block-built "M" with a soft mocha gradient, a darker 3D bottom lip and a soft shadow,
with a little coffee cup on the left shoulder and a pixel cat perched on the right shoulder.

Produces:
  assets/mocha_mark.png  - coloured mark on transparency (512x512), used by the in-UI brand mark
  assets/mocha.ico       - multi-size window/exe/loader icon (mark on a latte rounded square)
  assets/mocha_icon_preview.png - composite preview of the icon on a soft backdrop (for review)

Run from the project root:  python tools/make_mocha_mark.py
"""
from __future__ import annotations

import os

from PIL import Image, ImageDraw, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "assets")

SS = 4  # supersample factor

# The block grid of the M: 5 columns x 7 rows of square cells. Bars are full height, the centre
# valley dips two rows deep, and the middle stem hangs two rows below the bridge.
M_GRID = [
    "X...X",
    "XX.XX",
    "XXXXX",
    "X.X.X",
    "X.X.X",
    "X...X",
    "X...X",
]

# Mocha gradient (top -> bottom) for the M body, bottom lip and soft shadow.
M_TOP = (0xD4, 0x9B, 0x66)
M_BOTTOM = (0x8C, 0x55, 0x31)
LIP_COLOR = (0x4E, 0x2B, 0x18)
SHADOW_COLOR = (0x2A, 0x17, 0x0D)

BG_TOP = (0xEC, 0xD6, 0xB8)
BG_BOTTOM = (0xCC, 0xA2, 0x78)
DOT_COLOR = (0xB4, 0x84, 0x5A)

# Pixel-art sprites: one character is one sprite pixel, '.' is transparent.
CAT_PALETTE = {
    "O": (0x3A, 0x25, 0x1A),  # outline
    "W": (0xFC, 0xF7, 0xEF),  # white fur
    "T": (0xD9, 0x8C, 0x4C),  # tan patch
    "P": (0xF3, 0xA8, 0xB4),  # pink cheek
    "E": (0x5E, 0x2A, 0x20),  # eyes
    "N": (0xB8, 0x6A, 0x5A),  # nose / mouth
}
CAT_ROWS = [
    "..OO....OO..",
    ".OTTO..OOWO.",
    ".OTTTOOWWWO.",
    "OWTWWWWWWWWO",
    "OWWWWWWWWWWO",
    "OWEWWWWWWEWO",
    "OWPWWNNWWPWO",
    ".OWWWNNWWWO.",
    "..OWWWWWWO..",
    "...OOOOOO...",
]

CUP_PALETTE = {
    "O": (0x3A, 0x25, 0x1A),  # outline
    "W": (0xFC, 0xF7, 0xEF),  # porcelain
    "C": (0x6E, 0x41, 0x26),  # coffee
    "F": (0xE8, 0xC8, 0xA0),  # crema highlight
    "S": (0xFC, 0xF7, 0xEF),  # steam
}
CUP_ROWS = [
    "....S..S....",
    "...S....S...",
    "....S..S....",
    "..OOOOOOOO..",
    ".OWFFFFFFWO.",
    ".OWCCCCCCWOO",
    ".OWCCCCCCW.W",
    "..OWCCCCW.O.",
    "..OWCCCCWO..",
    "...OWWWWO...",
    "....OOOO....",
]


def _sprite(rows, palette, big, x, y, px):
    """Draws a tiny sprite onto `big` with one sprite pixel = px pixels."""
    draw = ImageDraw.Draw(big)
    for ry, row in enumerate(rows):
        for rx, ch in enumerate(row):
            col = palette.get(ch)
            if col is None:
                continue
            x0 = x + rx * px
            y0 = y + ry * px
            draw.rectangle((x0, y0, x0 + px - 1, y0 + px - 1), fill=col + (255,))
    return draw


def _vertical_gradient(size, top, bottom):
    grad = Image.new("RGBA", (1, size), (0, 0, 0, 0))
    px = grad.load()
    for y in range(size):
        t = y / max(size - 1, 1)
        px[0, y] = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
    return grad.resize((size, size))


def _m_geometry(size, margin=0.10):
    """Returns (cell, x0, y0, content_size) for the M grid fitted in a square of `size`."""
    cols = len(M_GRID[0])
    rows = len(M_GRID)
    content = size * (1.0 - 2.0 * margin)
    cell = content / max(cols, rows)
    x0 = (size - cols * cell) * 0.5
    y0 = (size - rows * cell) * 0.5
    return cell, x0, y0


def _m_mask(size, cell, x0, y0, radius_frac=0.12):
    """Silhouette mask of the M: raw block union, rounded by blur-threshold."""
    mask = Image.new("L", (size, size), 0)
    draw = ImageDraw.Draw(mask)
    pad = 0.02 * cell
    for ry, row in enumerate(M_GRID):
        for rx, ch in enumerate(row):
            if ch != "X":
                continue
            xa = x0 + rx * cell - pad
            ya = y0 + ry * cell - pad
            draw.rectangle((xa, ya, xa + cell + 2 * pad, ya + cell + 2 * pad), fill=255)
    if radius_frac > 0.0:
        blur = max(1.0, cell * radius_frac)
        mask = mask.filter(ImageFilter.GaussianBlur(blur))
        mask = mask.point(lambda v: 255 if v >= 128 else 0)
        mask = mask.filter(ImageFilter.GaussianBlur(max(0.6, cell * 0.015)))
    return mask


def _paste_masked(layer, color_layer, mask, tint=None):
    """Composites `color_layer` (or flat tint) onto `layer` through `mask`."""
    if tint is not None:
        color_layer = Image.new("RGBA", layer.size, tint + (255,))
    alpha = Image.composite(color_layer.getchannel("A"), Image.new("L", layer.size, 0), mask)
    piece = color_layer.copy()
    piece.putalpha(alpha)
    layer.alpha_composite(piece)


def _mascots(size, cell, x0, y0):
    """Coffee cup on the left shoulder, pixel cat on the right shoulder, on transparency."""
    layer = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    sprite_px = max(1, int(round(cell * 0.135)))

    cup_w = len(CUP_ROWS[0]) * sprite_px
    cup_h = len(CUP_ROWS) * sprite_px
    cat_w = len(CAT_ROWS[0]) * sprite_px
    cat_h = len(CAT_ROWS) * sprite_px

    # Left shoulder: cup sits on the left bar's top-left, nudged out a little like the leaf.
    cup_x = x0 - cell * 0.35
    cup_y = y0 - cup_h + cell * 0.28
    _sprite(CUP_ROWS, CUP_PALETTE, layer, cup_x, cup_y, sprite_px)

    # Right shoulder: the cat sits on the right bar's top.
    right_bar_x = x0 + 4 * cell
    cat_x = right_bar_x + cell * 0.5 - cat_w * 0.5
    cat_y = y0 - cat_h + cell * 0.34
    _sprite(CAT_ROWS, CAT_PALETTE, layer, cat_x, cat_y, sprite_px)
    return layer


def mark(size=512):
    """Coloured Mocha mark on transparency: shadow, bottom lip, gradient M, mascots."""
    big = size * SS
    out = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    cell, x0, y0 = _m_geometry(big, margin=0.14)
    radius = 0.12

    # Soft shadow under the whole mark.
    mask = _m_mask(big, cell, x0, y0, radius)
    shadow = mask.filter(ImageFilter.GaussianBlur(cell * 0.16))
    shadow_layer = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    dark = Image.new("RGBA", (big, big), SHADOW_COLOR + (150,))
    _paste_masked(shadow_layer, dark, shadow)
    out.alpha_composite(shadow_layer)

    # 3D bottom lip: the silhouette shifted down, in the dark mocha shade.
    lift = cell * 0.10
    lip_mask = _m_mask(big, cell, x0, y0 + lift, radius)
    lip_layer = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    lip_tone = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    lip_grad = _vertical_gradient(big, tuple(min(255, c + 20) for c in LIP_COLOR), LIP_COLOR)
    _paste_masked(lip_layer, lip_grad, lip_mask)
    out.alpha_composite(lip_layer)

    # Main body: vertical mocha gradient.
    body_layer = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    grad = _vertical_gradient(big, M_TOP, M_BOTTOM)
    _paste_masked(body_layer, grad, mask)
    out.alpha_composite(body_layer)

    # Mascots sit on the shoulders, in front of the body.
    mascots = _mascots(big, cell, x0, y0)
    out.alpha_composite(mascots)

    return out.resize((size, size), Image.LANCZOS)


def icon_piece(base):
    """The icon at `base` pixels: rounded latte square, soft dots, mark with shadow."""
    layer = Image.new("RGBA", (base, base), (0, 0, 0, 0))
    bg = _vertical_gradient(base, BG_TOP, BG_BOTTOM)
    mask = Image.new("L", (base, base), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, base - 1, base - 1), radius=int(base * 0.22),
                                           fill=255)
    bg.putalpha(mask)
    layer.alpha_composite(bg)

    # Faint scattered dots, like the backdrop of the reference icon.
    dots = Image.new("RGBA", (base, base), (0, 0, 0, 0))
    dd = ImageDraw.Draw(dots)
    spots = [(0.16, 0.18, 0.075), (0.82, 0.14, 0.055), (0.88, 0.62, 0.085),
             (0.12, 0.74, 0.065), (0.62, 0.90, 0.050), (0.30, 0.44, 0.040),
             (0.74, 0.42, 0.035)]
    for sx, sy, sr in spots:
        r = base * sr
        cx = base * sx
        cy = base * sy
        dd.ellipse((cx - r, cy - r, cx + r, cy + r), fill=DOT_COLOR + (48,))
    dots.putalpha(Image.composite(dots.getchannel("A"), Image.new("L", (base, base), 0), mask))
    layer.alpha_composite(dots)

    m = mark(round(base * 0.98))
    layer.alpha_composite(m, ((base - m.width) // 2, (base - m.height) // 2))
    return layer


def icon(size=256):
    return icon_piece(size * SS).resize((size, size), Image.LANCZOS)


def preview():
    """Composite of the icon and mark on a soft latte backdrop, for review."""
    w, h = 1024, 512
    backdrop = _vertical_gradient(1024, BG_TOP, BG_BOTTOM).resize((w, h))
    out = backdrop.convert("RGBA")

    big_icon = icon(384)
    out.alpha_composite(big_icon, (64, (h - 384) // 2))

    m = mark(384)
    # Soft drop shadow under the plain mark on the right half.
    sh = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    shade = Image.new("RGBA", (384, 384), SHADOW_COLOR + (90,))
    sh.paste(shade, (576, (h - 384) // 2 + 12), m.getchannel("A"))
    sh = sh.filter(ImageFilter.GaussianBlur(10))
    out.alpha_composite(sh)
    out.alpha_composite(m, (576, (h - 384) // 2))

    # Small taskbar-size strip along the bottom.
    x = 64
    for s in (16, 24, 32, 48):
        small = icon(s)
        out.alpha_composite(small, (x, h - s - 10))
        x += s + 10
    return out.convert("RGB")


def main() -> None:
    os.makedirs(ASSETS, exist_ok=True)
    m = mark(512)
    m.save(os.path.join(ASSETS, "mocha_mark.png"))
    ico = icon(256)
    ico.save(os.path.join(ASSETS, "mocha.ico"), format="ICO",
             sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    preview().save(os.path.join(ASSETS, "mocha_icon_preview.png"))
    print("wrote assets/mocha_mark.png, assets/mocha.ico, assets/mocha_icon_preview.png")


if __name__ == "__main__":
    main()
