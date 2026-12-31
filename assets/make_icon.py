"""Draws the Cadence app icon: a disc cut by one leaning line, its halves slipped by one step.
Flat white on black. Usage: make_icon.py cadence.ico [preview.png]
The same shape is drawn as vectors in src/app2/widgets.cpp (ui::logo)."""
import sys
import numpy as np
from PIL import Image

LEAN, GAP, SLIP, R = 0.42, 0.085, 0.13, 0.70  # unit square, y down

def mark(x, y, gap):
    u = (x + LEAN * y) / np.hypot(1, LEAN)
    g = gap / np.hypot(1, LEAN)
    return np.minimum(np.maximum(np.hypot(x, y + SLIP) - R, u + g), np.maximum(np.hypot(x, y - SLIP) - R, -u + g))

def draw(n):
    ss = 8 if n <= 64 else 4
    N = n * ss
    c = (np.arange(N) + 0.5) / N * 2 - 1
    x, y = np.meshgrid(c, c)
    px = 2.0 / N
    small = n <= 24
    h, r = (1.0, 0.40) if small else (0.92, 0.42)
    qx, qy = np.abs(x) - h + r, np.abs(y) - h + r
    tile = np.minimum(np.maximum(qx, qy), 0) + np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) - r
    s = 0.86 if small else 0.70
    m = np.clip(0.5 - mark(x / s, y / s, 0.115 if small else GAP) * s / px, 0, 1)
    a = np.clip(0.5 - tile / px, 0, 1)
    ink = 0.045 + (1.0 - 0.045) * m
    small_img = lambda v: v.reshape(n, ss, n, ss).mean((1, 3))
    al = small_img(a)
    v = small_img(ink * a) / np.maximum(al, 1e-6)
    out = np.stack([v, v, v, al], 2)
    return Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), "RGBA")

sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
ims = [draw(s) for s in sizes]
ims[-1].save(sys.argv[1], format="ICO", sizes=[(s, s) for s in sizes], append_images=ims[:-1])
if len(sys.argv) > 2:
    p = Image.new("RGBA", (720, 300), (240, 242, 246, 255)); p.paste((40, 44, 52, 255), (360, 0, 720, 300))
    for ox in (0, 360):
        p.alpha_composite(ims[-1].resize((200, 200), Image.LANCZOS), (ox + 20, 50))
        yy = 50
        for i in (5, 3, 2, 0): p.alpha_composite(ims[i], (ox + 250, yy)); yy += sizes[i] + 16
    p.save(sys.argv[2])
