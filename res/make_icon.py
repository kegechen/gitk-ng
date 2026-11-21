"""Generates res/gitk-ng.ico (rounded tile with a small commit graph)."""
import os
from PIL import Image, ImageDraw

S = 1024  # supersampled canvas


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def render():
    top, bottom = (88, 101, 242), (162, 86, 232)
    grad = Image.new("RGB", (S, S))
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        gd.line([(0, y), (S, y)], fill=lerp(top, bottom, y / (S - 1)))
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([40, 40, S - 40, S - 40], radius=230, fill=255)
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    img.paste(grad, (0, 0), mask)

    d = ImageDraw.Draw(img)
    white = (255, 255, 255, 255)
    soft = (255, 255, 255, 170)
    w = 58
    x1, x2 = 380, 650
    # main line
    d.line([(x1, 230), (x1, 800)], fill=white, width=w)
    # branch: leaves the main line, runs parallel, merges back
    d.line([(x1, 330), (x2, 470)], fill=soft, width=w)
    d.line([(x2, 470), (x2, 560)], fill=soft, width=w)
    d.line([(x2, 560), (x1, 700)], fill=soft, width=w)
    r = 72
    for (cx, cy, c) in [(x1, 250, white), (x1, 520, white), (x1, 790, white), (x2, 470, soft), (x2, 560, soft)]:
        d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=c)
        d.ellipse([cx - r + 30, cy - r + 30, cx + r - 30, cy + r - 30], fill=lerp(top, bottom, cy / S) + (255,))
    return img


def main():
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gitk-ng.ico")
    big = render()
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    big.resize((256, 256), Image.LANCZOS).save(out, sizes=[(s, s) for s in sizes])
    print(out)


if __name__ == "__main__":
    main()
