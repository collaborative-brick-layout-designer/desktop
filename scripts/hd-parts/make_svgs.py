#!/usr/bin/env python3
"""Draws svg/Table, svg/Custom and svg/Road: parts that are plain shapes.

    python3 scripts/hd-parts/make_svgs.py     (needs fontTools and the Liberation fonts)

Everything is measured on the old pictures, in their pixels (8 a stud).
"""

import math
import os
import pathlib
import random

from fontTools.misc.transform import Transform
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = pathlib.Path(__file__).parent / "svg"
PX = 1 / 8  # a pixel of the old picture, in studs
FONT_DIRS = os.environ.get("HD_FONTS", "/usr/share/fonts").split(os.pathsep)

EDGE = 10  # the black edge
WOOD, WOOD_DARK, WOOD_LIGHT, GRAY = "#a57646", "#8c5f37", "#b88853", "#a09e9e"

# Name: size, what it says (Arial's place is taken by Liberation Sans, which
# has the same measures), each line with its box: left, top, right, bottom.
TABLES = {
    "Table64x64": ((512, 512), [("2x2", (96, 176, 414, 319))]),
    "Table96x32": ((768, 256), [("1x3", (230, 58, 539, 203))]),
    "Table96x64": ((768, 512), [("2x3", (225, 178, 544, 323))]),
    "Table96x96": ((768, 768), [("3x3", (220, 302, 537, 447))]),
    "Table96x192": ((1536, 768), [("3x6", (575, 301, 893, 446))]),
    "Table96x152": ((1219, 762), [("US Table", (225, 178, 1010, 324)), ("30” x 48”", (237, 434, 1009, 579))]),
    "table96x190": ((1524, 762), [("US Table", (415, 176, 1201, 322)), ("30” x 60”", (427, 432, 1201, 577))]),
    "Table96x228": ((1829, 762), [("US Table", (525, 189, 1312, 335)), ("30” x 72”", (545, 420, 1319, 566))]),
    "Table96x304": ((2438, 762), [("US Table", (794, 185, 1580, 331)), ("30” x 96”", (808, 424, 1581, 570))]),
    "Table125x75": ((1000, 600), [("Ikea Linnmon", (70, 176, 946, 284)), ("100cm x 60cm", (91, 340, 913, 434))]),
    "Table150x75": ((1200, 600), [("Ikea Linnmon", (143, 165, 1078, 280)), ("120cm x 60cm", (185, 344, 1007, 438))]),
    "Table187x93": ((1500, 750), [("EU Table", (421, 225, 1093, 331)), ("150cm x 75cm", (220, 421, 1321, 528))]),
    "Table204x102": ((1600, 800), [("EU Table", (408, 188, 1172, 330)), ("160cm x 80cm", (138, 451, 1376, 593))]),
    "Table204x128": ((1600, 1000), [("EU Table", (437, 304, 1206, 446)), ("160cm x 100cm", (130, 566, 1480, 709))]),
    "Table230x102": ((1800, 800), [("EU Table", (538, 178, 1305, 321)), ("180cm x 80cm", (269, 441, 1507, 584))]),
    "Table230x128": ((1800, 1000), [("EU Table", (542, 269, 1309, 412)), ("180cm x 100cm", (236, 531, 1583, 674))]),
    "Table256x128": ((2000, 1000), [("EU Table", (631, 276, 1396, 419)), ("200cm x 100cm", (310, 539, 1670, 682))]),
}


def num(v):
    s = f"{v:.3f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def rect(x0, y0, x1, y1, fill):
    return f'<rect x="{num(x0)}" y="{num(y0)}" width="{num(x1 - x0)}" height="{num(y1 - y0)}" fill="{fill}"/>'


_fonts = {}


def font(name):
    if name not in _fonts:
        found = [p for top in FONT_DIRS for p in pathlib.Path(top).rglob(name + ".ttf")]
        if not found:
            raise SystemExit(f"the font {name} is not under {FONT_DIRS} (set HD_FONTS)")
        _fonts[name] = TTFont(found[0])
    return _fonts[name]


def text(name, words, box, fill):
    """The words as outlines, their ink filling `box` (left, top, right, bottom in studs)."""
    f = font(name)
    glyphs, cmap = f.getGlyphSet(), f.getBestCmap()
    kern = {k: v for t in f["kern"].kernTables for k, v in t.kernTable.items()} if "kern" in f else {}
    placed, x, last = [], 0, None
    for ch in words:
        g = cmap[ord(ch)]
        x += kern.get((last, g), 0)
        placed.append((glyphs[g], x))
        x += glyphs[g].width
        last = g
    ink = BoundsPen(glyphs)
    for glyph, x in placed:
        glyph.draw(TransformPen(ink, (1, 0, 0, 1, x, 0)))
    x0, y0, x1, y1 = ink.bounds
    sx, sy = (box[2] - box[0]) / (x1 - x0), (box[3] - box[1]) / (y1 - y0)
    pen = SVGPathPen(glyphs, ntos=num)
    for glyph, x in placed:
        glyph.draw(TransformPen(pen, Transform(sx, 0, 0, -sy, box[0] + (x - x0) * sx, box[3] + y0 * sy)))
    return f'<path fill="{fill}" d="{pen.getCommands()}"/>'


def page(size_px, title, shapes, note):
    """An .svg for an old picture of `size_px`, its viewBox in studs."""
    w, h = (num(v * PX) for v in size_px)
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}">\n<title>{title}</title>\n<!-- {note} -->\n'
            + "\n".join(shapes) + "\n</svg>\n")


def n2(v):
    return num(round(v, 2))


def smooth(points):
    """A soft curve through points (Catmull-Rom as Beziers)."""
    out = [f"M{n2(points[0][0])} {n2(points[0][1])}"]
    for i in range(len(points) - 1):
        a, b, c, d = points[max(0, i - 1)], points[i], points[i + 1], points[min(len(points) - 1, i + 2)]
        out.append(f"C{n2(b[0] + (c[0] - a[0]) / 6)} {n2(b[1] + (c[1] - a[1]) / 6)} "
                   f"{n2(c[0] - (d[0] - b[0]) / 6)} {n2(c[1] - (d[1] - b[1]) / 6)} {n2(c[0])} {n2(c[1])}")
    return "".join(out)


def grain(w, h, seed):
    """Our own wood: lines along the board that bend around a few long eyes."""
    rng = random.Random(seed)
    eyes = [(rng.uniform(0.1, 0.95) * w, rng.uniform(0.1, 0.9) * h, rng.uniform(14, 26), rng.uniform(1.6, 3.2))
            for _ in range(max(2, round(w * h / 3500)))]
    waves = [(rng.uniform(40, 110), rng.uniform(0, 6.3), rng.uniform(0.3, 0.8)) for _ in range(3)]
    shapes = []

    def bent(x, y):
        out = y + sum(a * math.sin(x / l * 6.283 + p + y * 0.05) for l, p, a in waves)
        for ex, ey, rx, ry in eyes:
            d = (y - ey) or 0.01
            out += math.copysign(ry, d) * math.exp(-(((x - ex) / rx) ** 2)) * math.exp(-abs(d) / (3 * ry))
        return out

    y = 0.4
    while y < h:
        points = [(x, min(h, max(0, bent(x, y)))) for x in [w * i / round(w / 9) for i in range(round(w / 9) + 1)]]
        light = rng.random() < 0.3
        shapes.append(f'<path fill="none" stroke="{WOOD_LIGHT if light else WOOD_DARK}" stroke-opacity="{num(rng.uniform(0.35, 0.8))}" '
                      f'stroke-width="{num(rng.uniform(0.1, 0.35))}" d="{smooth(points)}"/>')
        y += rng.uniform(1.0, 2.8)
    return shapes


def table(name, size, lines):
    w, h = size[0] * PX, size[1] * PX
    wood = "Ikea" not in lines[0][0]
    shapes = [rect(0, 0, w, h, WOOD if wood else GRAY)]
    if wood:
        shapes += grain(w, h, name.lower())
    e = EDGE * PX
    shapes.append(f'<path fill="#000000" fill-rule="evenodd" d="M0 0H{num(w)}V{num(h)}H0ZM{num(e)} {num(e)}V{num(h - e)}H{num(w - e)}V{num(e)}Z"/>')
    face = "LiberationSans-Bold" if len(lines) == 1 else "LiberationSans-Regular"
    shapes += [text(face, words, [v * PX for v in box], "#000000") for words, box in lines]
    return page(size, " ".join(words for words, _ in lines), shapes, "Made by make_svgs.py; lettering: Liberation Sans, SIL OFL 1.1")


# The studs in each row of the road plate from LDraw's 2359, as on the old picture:
# how many at the left end, and how many at the right.
CURVE_STUDS = [(0, 32)] * 7 + [(0, n) for n in (26, 23, 21, 19, 17, 16, 15, 14, 13, 12, 11, 11, 10, 10, 9, 9, 8, 8)] + [
    (2, 8), (4, 7), (5, 7), (6, 7), (6, 7), (7, 7), (7, 7)]


def road_curve():
    """A green 32 x 32 plate with a road round its bottom left corner, in LEGO's
    colors, its studs ringed as bld-hd-render rings them (HdStuds.cpp)."""
    green, ring, gray, white = "#00852B", "#002900", "#969696", "#F4F4F4"
    shapes = [rect(0, 0, 32, 32, green)]

    def quarter(r, fill):
        return f'<path fill="{fill}" d="M0 {num(32 - r)}A{num(r)} {num(r)} 0 0 1 {num(r)} 32H0Z"/>'
    line = 0.225  # half a line's width
    for r, fill in ((24, gray), (16, gray), (8, green)):
        shapes += [quarter(r + line, white), quarter(r - line, fill)]
    rings = []
    for y, (left, right) in enumerate(CURVE_STUDS):
        for x in [*range(left), *range(32 - right, 32)]:
            rings.append(f"M{num(x + 0.2)} {num(y + 0.5)}a.3 .3 0 1 1 .6 0a.3 .3 0 1 1-.6 0")
    shapes.append(f'<path fill="none" stroke="{ring}" stroke-width="0.086" d="{"".join(rings)}"/>')
    shapes.append(f'<path fill="none" stroke="{ring}" stroke-width="0.06" stroke-opacity="0.6" d="M.03 .03H31.97V31.97H.03Z"/>')
    return page((256, 256), "Road curve with plain white lines", shapes, "Made by make_svgs.py")


def write(folder, name, svg):
    (HERE / folder).mkdir(parents=True, exist_ok=True)
    (HERE / folder / f"{name}.svg").write_text(svg, encoding="utf-8", newline="\n")


def main():
    for name, (size, lines) in TABLES.items():
        write("Table", name, table(name, size, lines))
    # Supports for raised track, from the side: a plain red bar, in LEGO's red.
    for height in range(2, 15, 2):
        size = (16, 72 + 4 * height)
        write("Custom", f"TDSupport{height}.4", page(size, f"Support {height}", [rect(0, 0, size[0] * PX, size[1] * PX, "#B40000")], "Made by make_svgs.py"))
    write("Road", "2359p02.2", road_curve())


if __name__ == "__main__":
    main()
