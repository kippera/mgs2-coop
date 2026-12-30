#!/usr/bin/env python3
"""The controller on the menu's CONTROLS page, traced from an outline drawing (black on white, 1600 x 1200, not in the repository):
padpic.py DRAWING [PREVIEW.png] writes src/padpic.bin (packed) and src/padpic.h (where each button is).
Three layers of 1024 x 672, one above the other: the line drawing, the buttons filled in, and the signs on the buttons. Alpha only. Needs rsvg-convert, Pillow, numpy."""
import subprocess, sys, os, io
import numpy as np
from PIL import Image, ImageDraw, ImageFilter
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")
X0, Y0, CW, CH = 188, 182, 1224, 804        # the part of the drawing that is used
W, H = 1024, 672
im = Image.open(sys.argv[1]).convert("L"); assert im.size == (1600, 1200)
d = ImageDraw.Draw(im)
for box in ((560, 90, 1040, 256), (685, 372, 915, 428), (734, 428, 866, 522)): d.rectangle(box, fill=255)   # the lettering in the middle
# name: a point in the button, the sign on it
def t(x, y, s, size): return f'<text x="{x}" y="{y}" font-family="Noto Sans" font-weight="700" font-size="{size}" text-anchor="middle" fill="COL" letter-spacing="1">{s}</text>'
def s(p): return f'<path d="{p}" fill="none" stroke="COL" stroke-width="7" stroke-linejoin="round" stroke-linecap="round"/>'
B = {
    "TRIANGLE": ((1155, 407), s("M1155,385 L1176,421 L1134,421 Z")), "CIRCLE": ((1243, 496), s("M1223,496 a20,20 0 1 0 40,0 a20,20 0 1 0 -40,0 Z")),
    "CROSS": ((1155, 583), s("M1138,566 L1172,600 M1172,566 L1138,600")), "SQUARE": ((1067, 496), s("M1049,478 H1085 V514 H1049 Z")),
    "UP": ((444, 430), ""), "RIGHT": ((510, 496), ""), "DOWN": ((444, 560), ""), "LEFT": ((380, 496), ""),
    "L2": ((444, 232), t(444, 214, "L2", 34)), "L1": ((444, 275), t(444, 288, "L1", 34)), "R2": ((1155, 232), t(1155, 214, "R2", 34)), "R1": ((1155, 275), t(1155, 288, "R1", 34)),
    "SELECT": ((691, 495), ""), "START": ((905, 495), ""), "L3": ((621, 669), t(621, 682, "L3", 38)), "R3": ((978, 669), t(978, 682, "R3", 38)),
}
NAMES = t(691, 458, "SELECT", 25) + t(909, 458, "START", 25)   # beside the button
LOW = 603   # L2 and R2 lie so close to L1 and R1 that their filled ones are kept this much lower (504 in the picture)
TAG = {"L2": 444, "R2": 1155}   # hardly to be seen on the pad: their names light up too
GROW = {"L2": 5, "R2": 5, "L1": 5, "R1": 5}   # the others have a double line round them, or stand alone
def render(body):
    svg = f'<svg xmlns="http://www.w3.org/2000/svg" width="1600" height="1200"><rect width="1600" height="1200" fill="#000"/>{body.replace("COL", "#fff")}</svg>'
    return np.asarray(Image.open(io.BytesIO(subprocess.run(["rsvg-convert"], input=svg.encode(), stdout=subprocess.PIPE, check=True).stdout)).convert("L")).astype(int)
line = 255 - np.asarray(im).astype(int); line[line < 24] = 0
white = im.point(lambda v: 255 if v > 150 else 0)
lit = np.zeros((1200, 1600), int); boxes = []
for n, (at, label) in B.items():
    f = white.copy(); ImageDraw.floodfill(f, at, 128); m = f.point(lambda v: 255 if v == 128 else 0)
    area = int((np.asarray(m) > 0).sum()); assert 300 < area < 40000, (n, area)   # a gap in the outline would fill the whole pad
    q = GROW.get(n, 6); a0 = np.asarray(m); a = a0.copy()
    for dy in range(-q, q + 1):
        for dx in range(-q, q + 1):
            if dx * dx + dy * dy <= q * q + 1: a = np.maximum(a, np.roll(a0, (dy, dx), (0, 1)))
    m = Image.fromarray(a)
    if n in TAG: ImageDraw.Draw(m).rounded_rectangle((TAG[n] - 34, 184, TAG[n] + 34, 219), 8, fill=255)
    a = np.asarray(m.filter(ImageFilter.GaussianBlur(1))).astype(int); ys, xs = np.nonzero(a > 8); boxes.append((xs.min(), ys.min(), xs.max() + 1, ys.max() + 1))
    lit = np.maximum(lit, np.roll(a, LOW, 0) if n in TAG else a)
signs = render("".join(l for _, l in B.values()))
def cut(a): return Image.fromarray(a.clip(0, 255).astype("uint8")).crop((X0, Y0, X0 + CW, Y0 + CH)).resize((W, H), Image.LANCZOS)
out = Image.new("L", (W, H * 3)); out.paste(cut(np.maximum(line, render(NAMES))), (0, 0)); out.paste(cut(lit), (0, H)); out.paste(cut(signs), (0, H * 2))
if len(sys.argv) > 2: out.save(sys.argv[2])
b = out.point(lambda v: v >> 4 << 4 | v >> 4).tobytes(); pk = bytearray(); i = 0   # 16 steps are enough
while i < len(b):
    j = i
    while j < len(b) and b[j] == b[i] and j - i < 4096: j += 1
    k = j - i - 1; pk += bytes([b[i] & 0xF0 | k >> 8, k & 255]); i = j
open(os.path.join(SRC, "padpic.bin"), "wb").write(pk)
sx, sy = W / CW, H / CH
with open(os.path.join(SRC, "padpic.h"), "w") as f:
    f.write("// Made by tools/padpic.py: the controller of the CONTROLS page. Runs of two bytes: alpha (4 bits), length - 1 (12 bits)\n#pragma once\n")
    f.write(f"constexpr int kPadW = {W}, kPadH = {H};   // the drawing; below it, at the same places, the buttons filled in, then the signs on them\n")
    f.write("enum : unsigned { " + ", ".join(f"PB_{n} = 1u << {i}" for i, n in enumerate(B)) + " };\n")
    f.write("constexpr short kPadBox[][4] = {" + ", ".join("{%d, %d, %d, %d}" % ((x0 - X0) * sx - 2, max((y0 - Y0) * sy - 2, 0), (x1 - X0) * sx + 2, (y1 - Y0) * sy + 2) for x0, y0, x1, y1 in boxes) + "};\n")
    f.write(f"constexpr unsigned kPadLow = PB_L2 | PB_R2; constexpr int kPadLowBy = {LOW * H // CH};   // these filled ones lie lower still\n")
print(len(pk), "bytes", len(B), "buttons")
