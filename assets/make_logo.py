"""Writes the logo for the GitHub page: logo-light.svg (black, for light pages), logo-dark.svg (white)
and social-preview.png (1280x640 link preview). Same shape as make_icon.py. Usage: make_logo.py"""
import os
from math import sqrt
from PIL import Image, ImageDraw, ImageFont

LEAN, GAP, SLIP, R = 0.42, 0.085, 0.13, 0.70  # as in make_icon.py: unit square, y down
HERE = os.path.dirname(os.path.abspath(__file__))
INK, WHITE = "#0b0b0b", "#ffffff"

def chord(side):
    """Where the cut line x + LEAN*y = side*GAP meets the half disc centred on (0, side*SLIP)."""
    k, cy = side * GAP, side * SLIP
    a, b, c = 1 + LEAN * LEAN, -2 * (k * LEAN + cy), k * k + cy * cy - R * R
    d = sqrt(b * b - 4 * a * c)
    return [(k - LEAN * y, y) for y in ((-b - d) / (2 * a), (-b + d) / (2 * a))]  # top, bottom

def svg(color):
    m, s = 0.86, 64 / (0.86 * 2)  # crop to the mark plus a small margin
    p = lambda q: f"{(q[0] + m) * s:.3f} {(q[1] + m) * s:.3f}"
    (lt, lb), (rt, rb) = chord(-1), chord(1)
    r = f"{R * s:.3f}"
    d = f"M{p(lt)}A{r} {r} 0 0 0 {p(lb)}ZM{p(rb)}A{r} {r} 0 0 0 {p(rt)}Z"
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" role="img" aria-label="Cadence"><path fill="{color}" d="{d}"/></svg>\n'

def mark_mask(n, ss=4):
    N = n * ss
    im = Image.new("L", (N, N), 0)
    px = im.load()
    for j in range(N):
        y = ((j + 0.5) / N * 2 - 1) * 0.86
        for i in range(N):
            x = ((i + 0.5) / N * 2 - 1) * 0.86
            u = x + LEAN * y
            if (u <= -GAP and x * x + (y + SLIP) ** 2 <= R * R) or (u >= GAP and x * x + (y - SLIP) ** 2 <= R * R):
                px[i, j] = 255
    return im.resize((n, n), Image.LANCZOS)

def preview():
    im = Image.new("RGB", (1280, 640), INK)
    font = lambda f, s: ImageFont.truetype(os.path.join(HERE, "..", "third_party", "inter", f), s)
    im.paste(WHITE, (130, 180), mark_mask(280))
    d = ImageDraw.Draw(im)
    d.text((490, 318), "Cadence", font=font("InterDisplay-SemiBold.ttf", 132), fill=WHITE, anchor="ls")
    d.text((496, 394), "Even frame pacing for Windows games", font=font("Inter-Regular.ttf", 38), fill="#a6a6a6", anchor="ls")
    return im

for name, color in (("logo-light.svg", INK), ("logo-dark.svg", WHITE)):
    with open(os.path.join(HERE, name), "w", encoding="utf-8", newline="\n") as f: f.write(svg(color))
preview().save(os.path.join(HERE, "social-preview.png"), optimize=True)
