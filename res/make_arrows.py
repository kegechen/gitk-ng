"""Generates res/chevron-down.png (+ @2x): the drop-down arrow of combo boxes (see Theme.cpp)."""
import os
from PIL import Image, ImageDraw

GREY = (138, 138, 138, 255)  # reads on both the light and the dark theme


def chevron(px):
    k = 8  # supersampling
    s = px * k
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    w = max(1.25, px / 7) * k
    pts = [(s * 0.18, s * 0.36), (s * 0.5, s * 0.66), (s * 0.82, s * 0.36)]
    d.line(pts, fill=GREY, width=int(w), joint="curve")
    for x, y in (pts[0], pts[2]):  # round caps
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=GREY)
    return img.resize((px, px), Image.LANCZOS)


here = os.path.dirname(os.path.abspath(__file__))
chevron(10).save(os.path.join(here, "chevron-down.png"))
chevron(20).save(os.path.join(here, "chevron-down@2x.png"))
