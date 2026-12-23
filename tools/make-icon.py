#!/usr/bin/env python3
"""Draw the ZeroDrop app icon set: a drop falling into ripples, on blue.

The CardputerZero spec asks for a 256x256 icon; APPLaunch itself draws app
icons at 100px (centred tile) and 80px (side tiles), so all three are produced.
Full-bleed and square: the launcher applies its own shape.

    python3 tools/make-icon.py
"""
from PIL import Image, ImageDraw
import math
import os

OUT = [("zerodrop.png", 256), ("zerodrop_100.png", 100), ("zerodrop_80.png", 80)]
N = 1024
repo = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")

top, bottom = (58, 160, 255), (10, 84, 214)
image = Image.new("RGB", (N, N))
draw = ImageDraw.Draw(image)
for y in range(N):
    t = y / (N - 1)
    draw.line([(0, y), (N, y)], fill=tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)))

# Ripples: flattened ellipses under the drop, fainter outwards.
cx, water = N / 2, 790
for rx, width, alpha in ((420, 34, 95), (285, 38, 165), (150, 150, 255)):
    layer = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    ImageDraw.Draw(layer).ellipse([cx - rx, water - rx * 0.36, cx + rx, water + rx * 0.36],
                                  outline=(255, 255, 255, alpha), width=width)
    image.paste(Image.alpha_composite(image.convert("RGBA"), layer).convert("RGB"))

# The drop: a circle with tangents to a point above it.
r, cy, tip = 162, 440, 90
a = math.acos(r / (cy - tip))
arc = [(cx + r * math.sin(t), cy - r * math.cos(t))
       for t in (a + (2 * math.pi - 2 * a) * i / 200 for i in range(201))]
draw = ImageDraw.Draw(image)
draw.polygon([(cx, tip)] + arc, fill="white")
# A highlight, so it reads as water and not as a map pin.
draw.arc([cx - 100, cy - 100, cx + 100, cy + 100], 100, 172, fill=(120, 188, 255), width=30)

for name, size in OUT:
    image.resize((size, size), Image.LANCZOS).save(os.path.join(repo, "assets/images", name))
    print("wrote", name, size)
