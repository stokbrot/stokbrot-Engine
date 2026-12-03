#!/usr/bin/env python3
"""Builds resources/stokbrot.ico (the icon of the editor, the player and the launcher) from a square picture.

    python tools/make_icon.py SOURCE.jpg

Small sizes use a tighter crop so the loaf stays readable at 16 px; every size gets rounded corners.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
SIZES = (16, 24, 32, 48, 64, 128, 256)


def frame(src, size):
    w, h = src.size
    margin = 0.24 if size <= 32 else 0.16  # fraction of the picture cut away on each side
    box = (int(w * margin), int(h * margin), int(w * (1 - margin)), int(h * (1 - margin)))
    img = src.crop(box).resize((size, size), Image.LANCZOS if size >= 64 else Image.BOX).convert("RGBA")
    scale = 4  # draw the mask large and shrink it: smooth corners
    mask = Image.new("L", (size * scale, size * scale), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, size * scale - 1, size * scale - 1), radius=int(size * scale * 0.2), fill=255)
    img.putalpha(mask.resize((size, size), Image.LANCZOS))
    return img


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    src = Image.open(sys.argv[1]).convert("RGB")
    images = [frame(src, s) for s in SIZES]
    out = ROOT / "resources" / "stokbrot.ico"
    images[-1].save(out, format="ICO", sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    images[-1].save(ROOT / "resources" / "stokbrot_256.png")
    print("wrote", out)


if __name__ == "__main__":
    main()
