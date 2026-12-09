#!/usr/bin/env python3
"""Build the EPDC boot splash (imx/tolino-splash.pgm) from any image.

Composites on white, converts to gray (ITU-R 601 luma), scales to a fraction
of the 758 px portrait width, dithers to the panel's 16 gray levels and
writes a binary PGM (P5). The driver centers it on the 758x1024 screen.

usage: make-splash-pgm.py <image> <out.pgm> [width-fraction, default 0.42]
"""
import sys
from PIL import Image

W, H = 758, 1024


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    frac = float(sys.argv[3]) if len(sys.argv) == 4 else 0.42
    im = Image.open(sys.argv[1]).convert("RGBA")
    bg = Image.new("RGBA", im.size, (255, 255, 255, 255))
    bg.alpha_composite(im)
    g = bg.convert("L")
    tw = int(W * frac)
    th = round(g.height * tw / g.width)
    if th > H:
        th, tw = H, round(g.width * H / g.height)
    g = g.resize((tw, th), Image.LANCZOS)
    pal = Image.new("P", (1, 1))
    pal.putpalette(sum([[v * 17] * 3 for v in range(16)], []) + [0] * 720)
    q = g.convert("RGB").quantize(palette=pal, dither=Image.FLOYDSTEINBERG).convert("L")
    with open(sys.argv[2], "wb") as f:
        f.write(b"P5\n%d %d\n255\n" % (tw, th) + q.tobytes())
    print("splash: %dx%d" % (tw, th))


if __name__ == "__main__":
    main()
