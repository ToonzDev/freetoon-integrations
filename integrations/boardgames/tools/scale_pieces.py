"""Scales the 64x64 chess pieces (pieces/*.png) to the sizes the screens draw
them at, into pieces/<size>/. LVGL's own zoom is bilinear without averaging,
which makes small pieces ragged; these are scaled once, with Lanczos.

Sizes: Toon 2 board 52, promotion 58, captured 22, menu 15;
       Toon 1 board 40, promotion 42, captured 17, menu 12.
Run with Pillow:  python tools/scale_pieces.py
"""
import os
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "pieces")
SIZES = [52, 58, 22, 15, 40, 42, 17, 12]

for size in SIZES:
    out = os.path.join(SRC, str(size))
    os.makedirs(out, exist_ok=True)
    for name in sorted(os.listdir(SRC)):
        if not name.endswith(".png"):
            continue
        im = Image.open(os.path.join(SRC, name)).convert("RGBA")
        im.resize((size, size), Image.LANCZOS).save(os.path.join(out, name), optimize=True)
print("done")
