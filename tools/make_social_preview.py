"""Generates assets/social_preview.png, the 1280x640 link-preview card for the GitHub repo.

Dark navy card in the menu's palette, the Mocha app icon on the left, the wordmark on the right.
Upload it at GitHub -> repository Settings -> Social preview.

Run from the project root:  python tools/make_social_preview.py
"""
from __future__ import annotations

import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_mocha_mark import icon  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "assets")

W, H = 1280, 640
BG_TOP = (0x23, 0x25, 0x2E)
BG_BOTTOM = (0x15, 0x17, 0x1E)
ACCENT = (0xA8, 0x3A, 0x8C)
TEXT = (0xF4, 0xF4, 0xF7)
MUTED = (0xB4, 0xB6, 0xC2)

FONT_BOLD = r"C:\Windows\Fonts\segoeuib.ttf"
FONT_REG = r"C:\Windows\Fonts\segoeui.ttf"


def card() -> Image.Image:
    base = Image.new("RGB", (W, H), BG_BOTTOM)
    grad = Image.new("RGB", (W, H))
    top = Image.new("RGB", (1, H))
    for y in range(H):
        t = y / (H - 1)
        top.putpixel((0, y), tuple(int(BG_TOP[i] + (BG_BOTTOM[i] - BG_TOP[i]) * t) for i in range(3)))
    grad = top.resize((W, H))
    base.paste(grad, (0, 0))

    # Soft accent glow behind the mark.
    glow = Image.new("L", (W, H), 0)
    ImageDraw.Draw(glow).ellipse((-120, -60, 620, 700), fill=255)
    glow = glow.filter(ImageFilter.GaussianBlur(110)).point(lambda v: int(v * 0.22))
    accent = Image.new("RGB", (W, H), ACCENT)
    base = Image.composite(accent, base, glow)

    out = base.convert("RGBA")

    # App icon on the left.
    ic = icon(400).convert("RGBA")
    shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    sh = Image.new("RGBA", (ic.width, ic.height), (0, 0, 0, 150))
    shadow.paste(sh, (100, 130), ic.getchannel("A"))
    shadow = shadow.filter(ImageFilter.GaussianBlur(26))
    out.alpha_composite(shadow)
    out.alpha_composite(ic, (100, 120))

    draw = ImageDraw.Draw(out)
    title_font = ImageFont.truetype(FONT_BOLD, 168)
    sub_font = ImageFont.truetype(FONT_REG, 46)
    tag_font = ImageFont.truetype(FONT_BOLD, 28)

    # Vertically centred text block on the right.
    tx = 590
    title = "Mocha"
    sub = "Roblox External"
    draw.text((tx, 178), title, font=title_font, fill=TEXT)
    draw.text((tx + 6, 382), sub, font=sub_font, fill=MUTED)

    # Small feature chips.
    chips = ["ESP", "Silent Aim", "Aimbot"]
    x = tx + 6
    y = 476
    for label in chips:
        tw = draw.textlength(label, font=tag_font)
        pad = 24
        box = (x, y, x + tw + pad * 2, y + 56)
        draw.rounded_rectangle(box, radius=28, outline=(0xD8, 0x6A, 0xB8), width=3,
                               fill=(0x2A, 0x1D, 0x2E))
        draw.text((x + pad, y + 11), label, font=tag_font, fill=(0xF0, 0xC7, 0xE6))
        x = box[2] + 18

    return out.convert("RGB")


def main() -> None:
    os.makedirs(ASSETS, exist_ok=True)
    path = os.path.join(ASSETS, "social_preview.png")
    img = card()
    img.save(path, optimize=True)
    print(f"wrote {path} ({img.width}x{img.height}, {os.path.getsize(path)} bytes)")


if __name__ == "__main__":
    main()
