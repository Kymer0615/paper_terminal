#!/usr/bin/env python3
"""Builds the terminal's cell fonts (4-bit anti-aliased) as C source, one file per cell size.

    sh tools/fetch_fonts.sh                               # once: the source fonts into fonts/
    python3 tools/mkfont.py --size 12x24 [--preview out.png]
    python3 tools/mkfont.py --all [--preview out.png]     # 8x16 10x20 12x24 14x28 16x32

Glyph sources, first match wins:
  * drawn here, pixel-snapped so that neighbouring cells join seamlessly: box drawing
    (U+2500-257F), block elements (U+2580-259F), Powerline separators (U+E0B0-E0B3),
    braille (U+2800-28FF), a few media symbols (U+23F4-23FA), ⎾⎿ and the scan lines ⎺⎻⎼⎽;
  * Fira Mono Nerd Font (text, Powerline symbols E0A0-E0A3);
  * DejaVu Sans Mono, then Noto Sans Symbols 2, Noto Sans Math, Noto Sans Symbols and DejaVu Sans
    (dingbats, technical symbols, arrows, math, letterlike symbols), the proportional ones scaled
    to fit the cell.
All of them may be redistributed (SIL OFL 1.1 / the DejaVu licence; see fonts/LICENSES.md).
CJK is not included: the firmware falls back to M5GFX's efont for it.
Every size has the same code points. 12x24 and 16x32 are always built into the firmware, the
others only with PT_FONTS_ALL (the generated files carry that guard).

Output: src/term/font_<W>x<H>.cpp defining term::kFont<W>x<H> (see font.h): sorted code points
+ W*H/2-byte bitmaps, row-major, two pixels per byte, high nibble = left pixel, 0 = blank,
15 = full ink. With --all, --preview out.png writes out_<W>x<H>.png for each size.
"""
import argparse
import math
import os
import sys

import numpy as np
from fontTools.ttLib import TTCollection, TTFont
from PIL import Image, ImageDraw, ImageFont

SIZES = [(8, 16), (10, 20), (12, 24), (14, 28), (16, 32)]
CORE_SIZES = {(12, 24), (16, 32)}  # in every build; the rest need PT_FONTS_ALL (see features.h)
SS = 8  # supersampling for drawn glyphs

HERE = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(HERE, "..", "src", "term")
FONT_DIR = os.path.join(HERE, "..", "fonts")  # filled by tools/fetch_fonts.sh

FONTS = [  # (name, path, ttc index, monospaced: drawn at the size giving a W px advance)
    ("Fira Mono Nerd Font", os.path.join(FONT_DIR, "FiraMonoNerdFont-Regular.otf"), 0, True),
    ("DejaVu Sans Mono", os.path.join(FONT_DIR, "DejaVuSansMono.ttf"), 0, True),
    ("Noto Sans Symbols 2", os.path.join(FONT_DIR, "NotoSansSymbols2-Regular.ttf"), 0, False),
    ("Noto Sans Math", os.path.join(FONT_DIR, "NotoSansMath-Regular.ttf"), 0, False),
    ("Noto Sans Symbols", os.path.join(FONT_DIR, "NotoSansSymbols-Regular.ttf"), 0, False),
    ("DejaVu Sans", os.path.join(FONT_DIR, "DejaVuSans.ttf"), 0, False),  # ※ ‥ ℃ ℉ and friends
]

# Roman numerals and other number forms (U+2160-218F, Ⅻ ...) and enclosed alphanumerics
# (U+2460-24FF, ① ...) are left to efont, which draws them CJK-style; of
# U+2B00-2BFF only the arrows / shapes at the start and the stars and circles (⭐ ⭕ ⭘) are kept.
# Every glyph costs 760 bytes of flash over the five sizes.
RANGES = [
    (0x0020, 0x007E), (0x00A0, 0x017F), (0x0370, 0x03FF), (0x0400, 0x04FF),
    (0x2000, 0x206F), (0x2070, 0x209F), (0x20A0, 0x20CF), (0x2100, 0x215F), (0x2190, 0x21FF),
    (0x2200, 0x22FF), (0x2300, 0x23FF), (0x2400, 0x243F), (0x2500, 0x259F),
    (0x25A0, 0x25FF), (0x2600, 0x26FF), (0x2700, 0x27BF), (0x27C0, 0x27FF), (0x2800, 0x28FF),
    (0x2900, 0x297F), (0x2B00, 0x2B2F), (0x2B50, 0x2B59), (0xE0A0, 0xE0A3), (0xE0B0, 0xE0B3),
]


def snap(v):
    """Round half up (Python's round() rounds half to even)."""
    return int(math.floor(v + 0.5))


class Geometry:
    """Everything that depends on the cell size. At 12x24 the values match the original font."""

    def __init__(self, w, h):
        assert w % 2 == 0 and w >= 6 and h >= w, (w, h)
        self.W, self.H = w, h
        self.s = w / 12.0                      # scale relative to the 12x24 design
        self.sy = h / 24.0
        # Fira Mono's advance is 0.6 em: this size gives a W px advance (20 at 12x24).
        self.text_size = w * 20.0 / 12.0
        self.baseline = snap(h * 19.0 / 24.0)  # 19 at 24: text sits as at 12x24
        # Line weights in whole pixels: light >= 1, heavy >= 2, heavy - light even so heavy
        # lines stay centred on light ones.
        self.L = max(1, snap(w / 6.0))
        self.HV = self.L + 2 * max(1, snap((w / 3.0 - self.L) / 2.0))
        # Pixel spans [start, end) of the centre lines. Every glyph of a size uses these, so
        # lines join across cells.
        lx, ly = (w - self.L) // 2, (h - self.L) // 2
        dh = (self.HV - self.L) // 2
        self.vl = (lx, lx + self.L)                         # light vertical (x span)
        self.vh = (lx - dh, lx - dh + self.HV)              # heavy vertical
        self.vd = ((lx - self.L, lx), (lx + self.L, lx + 2 * self.L))   # double: left, right
        self.hl = (ly, ly + self.L)                         # light horizontal (y span)
        self.hh = (ly - dh, ly - dh + self.HV)
        self.hd = ((ly - self.L, ly), (ly + self.L, ly + 2 * self.L))   # double: top, bottom
        self.cx = lx + self.L / 2.0                         # centre of the light lines
        self.cy = ly + self.L / 2.0


# ---------------------------------------------------------------------------
# Drawn glyphs (on an SS-times supersampled canvas, then box-filtered down). Coordinates are
# in cell pixels; integer coordinates give crisp, unblurred edges.

# (up, right, down, left): 0 none, 1 light, 2 heavy, 3 double
BOX = {
    0x2500: (0, 1, 0, 1), 0x2501: (0, 2, 0, 2), 0x2502: (1, 0, 1, 0), 0x2503: (2, 0, 2, 0),
    0x250C: (0, 1, 1, 0), 0x250D: (0, 2, 1, 0), 0x250E: (0, 1, 2, 0), 0x250F: (0, 2, 2, 0),
    0x2510: (0, 0, 1, 1), 0x2511: (0, 0, 1, 2), 0x2512: (0, 0, 2, 1), 0x2513: (0, 0, 2, 2),
    0x2514: (1, 1, 0, 0), 0x2515: (1, 2, 0, 0), 0x2516: (2, 1, 0, 0), 0x2517: (2, 2, 0, 0),
    0x2518: (1, 0, 0, 1), 0x2519: (1, 0, 0, 2), 0x251A: (2, 0, 0, 1), 0x251B: (2, 0, 0, 2),
    0x251C: (1, 1, 1, 0), 0x251D: (1, 2, 1, 0), 0x251E: (2, 1, 1, 0), 0x251F: (1, 1, 2, 0),
    0x2520: (2, 1, 2, 0), 0x2521: (2, 2, 1, 0), 0x2522: (1, 2, 2, 0), 0x2523: (2, 2, 2, 0),
    0x2524: (1, 0, 1, 1), 0x2525: (1, 0, 1, 2), 0x2526: (2, 0, 1, 1), 0x2527: (1, 0, 2, 1),
    0x2528: (2, 0, 2, 1), 0x2529: (2, 0, 1, 2), 0x252A: (1, 0, 2, 2), 0x252B: (2, 0, 2, 2),
    0x252C: (0, 1, 1, 1), 0x252D: (0, 1, 1, 2), 0x252E: (0, 2, 1, 1), 0x252F: (0, 2, 1, 2),
    0x2530: (0, 1, 2, 1), 0x2531: (0, 1, 2, 2), 0x2532: (0, 2, 2, 1), 0x2533: (0, 2, 2, 2),
    0x2534: (1, 1, 0, 1), 0x2535: (1, 1, 0, 2), 0x2536: (1, 2, 0, 1), 0x2537: (1, 2, 0, 2),
    0x2538: (2, 1, 0, 1), 0x2539: (2, 1, 0, 2), 0x253A: (2, 2, 0, 1), 0x253B: (2, 2, 0, 2),
    0x253C: (1, 1, 1, 1), 0x253D: (1, 1, 1, 2), 0x253E: (1, 2, 1, 1), 0x253F: (1, 2, 1, 2),
    0x2540: (2, 1, 1, 1), 0x2541: (1, 1, 2, 1), 0x2542: (2, 1, 2, 1), 0x2543: (2, 1, 1, 2),
    0x2544: (2, 2, 1, 1), 0x2545: (1, 1, 2, 2), 0x2546: (1, 2, 2, 1), 0x2547: (2, 2, 1, 2),
    0x2548: (1, 2, 2, 2), 0x2549: (2, 1, 2, 2), 0x254A: (2, 2, 2, 1), 0x254B: (2, 2, 2, 2),
    0x2550: (0, 3, 0, 3), 0x2551: (3, 0, 3, 0),
    0x2552: (0, 3, 1, 0), 0x2553: (0, 1, 3, 0), 0x2554: (0, 3, 3, 0),
    0x2555: (0, 0, 1, 3), 0x2556: (0, 0, 3, 1), 0x2557: (0, 0, 3, 3),
    0x2558: (1, 3, 0, 0), 0x2559: (3, 1, 0, 0), 0x255A: (3, 3, 0, 0),
    0x255B: (1, 0, 0, 3), 0x255C: (3, 0, 0, 1), 0x255D: (3, 0, 0, 3),
    0x255E: (1, 3, 1, 0), 0x255F: (3, 1, 3, 0), 0x2560: (3, 3, 3, 0),
    0x2561: (1, 0, 1, 3), 0x2562: (3, 0, 3, 1), 0x2563: (3, 0, 3, 3),
    0x2564: (0, 3, 1, 3), 0x2565: (0, 1, 3, 1), 0x2566: (0, 3, 3, 3),
    0x2567: (1, 3, 0, 3), 0x2568: (3, 1, 0, 1), 0x2569: (3, 3, 0, 3),
    0x256A: (1, 3, 1, 3), 0x256B: (3, 1, 3, 1), 0x256C: (3, 3, 3, 3),
    0x2574: (0, 0, 0, 1), 0x2575: (1, 0, 0, 0), 0x2576: (0, 1, 0, 0), 0x2577: (0, 0, 1, 0),
    0x2578: (0, 0, 0, 2), 0x2579: (2, 0, 0, 0), 0x257A: (0, 2, 0, 0), 0x257B: (0, 0, 2, 0),
    0x257C: (0, 2, 0, 1), 0x257D: (1, 0, 2, 0), 0x257E: (0, 1, 0, 2), 0x257F: (2, 0, 1, 0),
}
DASH = {  # code point: (horizontal?, weight, segments)
    0x2504: (True, 1, 3), 0x2505: (True, 2, 3), 0x2506: (False, 1, 3), 0x2507: (False, 2, 3),
    0x2508: (True, 1, 4), 0x2509: (True, 2, 4), 0x250A: (False, 1, 4), 0x250B: (False, 2, 4),
    0x254C: (True, 1, 2), 0x254D: (True, 2, 2), 0x254E: (False, 1, 2), 0x254F: (False, 2, 2),
}


def canvas(g):
    img = Image.new("L", (g.W * SS, g.H * SS), 0)
    return img, ImageDraw.Draw(img)


def rect(d, x0, y0, x1, y1):
    if round(x1 * SS) <= round(x0 * SS) or round(y1 * SS) <= round(y0 * SS):
        return
    d.rectangle([round(x0 * SS), round(y0 * SS), round(x1 * SS) - 1, round(y1 * SS) - 1], fill=255)


def box_arms(g, cp):
    """Rectangles (x0, y0, x1, y1) for a box-drawing glyph. Arms run from the cell edge to the
    lines they meet; double lines form proper corners, tees and crossings."""
    u, r, dn, l = BOX[cp]
    W, H = g.W, g.H
    vspan = {1: g.vl, 2: g.vh}
    hspan = {1: g.hl, 2: g.hh}
    (dl, dr), (dt, db) = g.vd, g.hd   # double line spans: vertical left/right, horizontal top/bottom
    out = []

    # How far a single (light/heavy) vertical arm must reach to cover the horizontal arms it meets.
    def v_reach_end(up_side):   # up arm: largest y end; down arm: smallest y start
        ends = []
        for w_ in (l, r):
            if w_ in (1, 2):
                ends.append(hspan[w_][1] if up_side else hspan[w_][0])
            elif w_ == 3:
                tee = l == 3 and r == 3 and (dn if up_side else u) == 0
                if up_side:
                    ends.append(dt[1] if tee else db[1])
                else:
                    ends.append(db[0] if tee else dt[0])
        if not ends:
            return g.hl[1] if up_side else g.hl[0]
        return max(ends) if up_side else min(ends)

    def h_reach_end(left_side):  # left arm: largest x end; right arm: smallest x start
        ends = []
        for w_ in (u, dn):
            if w_ in (1, 2):
                ends.append(vspan[w_][1] if left_side else vspan[w_][0])
            elif w_ == 3:
                tee = u == 3 and dn == 3 and (r if left_side else l) == 0
                if left_side:
                    ends.append(dl[1] if tee else dr[1])
                else:
                    ends.append(dr[0] if tee else dl[0])
        if not ends:
            return g.vl[1] if left_side else g.vl[0]
        return max(ends) if left_side else min(ends)

    # Where one line of a double arm stops. `near`/`far` are the perpendicular arms on the side
    # of this line and the other side; `inner`/`outer` the stops at the near and far double line.
    def dstop(near, far, near_single_stop, far_single_stop, inner, outer):
        if near == 3: return inner
        if near in (1, 2): return near_single_stop
        if far == 3: return outer
        if far in (1, 2): return far_single_stop
        return outer

    if u in (1, 2):
        x0, x1 = vspan[u]; out.append((x0, 0, x1, v_reach_end(True)))
    if dn in (1, 2):
        x0, x1 = vspan[dn]; out.append((x0, v_reach_end(False), x1, H))
    if l in (1, 2):
        y0, y1 = hspan[l]; out.append((0, y0, h_reach_end(True), y1))
    if r in (1, 2):
        y0, y1 = hspan[r]; out.append((h_reach_end(False), y0, W, y1))

    hs = lambda w_, i: hspan[w_][i] if w_ in (1, 2) else None
    vs = lambda w_, i: vspan[w_][i] if w_ in (1, 2) else None
    if u == 3:
        out.append((dl[0], 0, dl[1], dstop(l, r, hs(l, 1), hs(r, 1), dt[1], db[1])))
        out.append((dr[0], 0, dr[1], dstop(r, l, hs(r, 1), hs(l, 1), dt[1], db[1])))
    if dn == 3:
        out.append((dl[0], dstop(l, r, hs(l, 0), hs(r, 0), db[0], dt[0]), dl[1], H))
        out.append((dr[0], dstop(r, l, hs(r, 0), hs(l, 0), db[0], dt[0]), dr[1], H))
    if l == 3:
        out.append((0, dt[0], dstop(u, dn, vs(u, 1), vs(dn, 1), dl[1], dr[1]), dt[1]))
        out.append((0, db[0], dstop(dn, u, vs(dn, 1), vs(u, 1), dl[1], dr[1]), db[1]))
    if r == 3:
        out.append((dstop(u, dn, vs(u, 0), vs(dn, 0), dr[0], dl[0]), dt[0], W, dt[1]))
        out.append((dstop(dn, u, vs(dn, 0), vs(u, 0), dr[0], dl[0]), db[0], W, db[1]))
    return out


def draw_box(g, cp):
    img, d = canvas(g)
    for x0, y0, x1, y1 in box_arms(g, cp):
        rect(d, x0, y0, x1, y1)
    return img


def draw_dash(g, cp):
    img, d = canvas(g)
    horiz, wgt, n = DASH[cp]
    a0, a1 = (g.hl if wgt == 1 else g.hh) if horiz else (g.vl if wgt == 1 else g.vh)
    length = g.W if horiz else g.H
    seg = length / n
    # Pixel-snapped: n periods with whole-pixel boundaries (lengths differ by at most 1 px when
    # the cell is not a multiple of n), each a dash and a gap of at least 1 px, the gap split
    # around the dash so the pattern continues evenly into the next cell.
    gap = max(1, snap(seg * 0.4))
    for i in range(n):
        p0, p1 = snap(i * seg), snap((i + 1) * seg)
        a, b = p0 + gap // 2, p1 - (gap - gap // 2)
        if b <= a:
            a, b = p0, p0 + 1
        if horiz:
            rect(d, a, a0, b, a1)
        else:
            rect(d, a0, a, a1, b)
    return img


def sdf_canvas(g, inside):
    """Rasterise a predicate inside(x, y) (numpy arrays, cell px) with SS x SS samples per px."""
    ys, xs = np.mgrid[0:g.H * SS, 0:g.W * SS]
    x = (xs + 0.5) / SS
    y = (ys + 0.5) / SS
    m = inside(x, y)
    return Image.fromarray(np.where(m, 255, 0).astype(np.uint8), "L")


def draw_arc(g, cp):
    # ╭ down+right, ╮ down+left, ╯ up+left, ╰ up+right: a quarter circle centred on the light
    # line's centre, of radius reaching the nearer cell edge, then straight to the cell edge.
    sx = 1 if cp in (0x256D, 0x2570) else -1   # towards the horizontal arm
    sy = 1 if cp in (0x256D, 0x256E) else -1   # towards the vertical arm
    r = min(g.cx, g.W - g.cx)
    ccx, ccy = g.cx + sx * r, g.cy + sy * r
    half = max(g.L / 2.0, 0.7)   # a 1 px arc would be mostly gray: draw it a bit wider
    (vx0, vx1), (hy0, hy1) = g.vl, g.hl

    def inside(x, y):
        in_quad = ((x - ccx) * sx <= 0) & ((y - ccy) * sy <= 0)
        ring = np.abs(np.hypot(x - ccx, y - ccy) - r) <= half
        vert = (x >= vx0) & (x < vx1) & ((y - ccy) * sy > 0)
        horz = (y >= hy0) & (y < hy1) & ((x - ccx) * sx > 0)
        return (in_quad & ring) | vert | horz
    return sdf_canvas(g, inside)


def draw_diag(g, cp):
    img, d = canvas(g)
    w = round(max(1.25, g.L * 0.9) * SS)   # thin diagonals would be mostly gray
    W, H = g.W * SS, g.H * SS
    if cp in (0x2571, 0x2573):
        d.line([(W, 0), (0, H)], fill=255, width=w)
    if cp in (0x2572, 0x2573):
        d.line([(0, 0), (W, H)], fill=255, width=w)
    return img


def draw_block(g, cp):
    img, d = canvas(g)
    W, H = g.W, g.H
    hw, hh = W // 2, H // 2
    if cp == 0x2580: rect(d, 0, 0, W, hh)
    elif 0x2581 <= cp <= 0x2588: rect(d, 0, H - snap(H * (cp - 0x2580) / 8), W, H)
    elif 0x2589 <= cp <= 0x258F: rect(d, 0, 0, snap(W * (0x2590 - cp) / 8), H)
    elif cp == 0x2590: rect(d, hw, 0, W, H)
    elif cp in (0x2591, 0x2592, 0x2593):  # shades: a uniform gray, 25 / 50 / 75 %
        img.paste({0x2591: 64, 0x2592: 128, 0x2593: 192}[cp], [0, 0, W * SS, H * SS])
    elif cp == 0x2594: rect(d, 0, 0, W, max(1, snap(H / 8)))
    elif cp == 0x2595: rect(d, W - max(1, snap(W / 8)), 0, W, H)
    else:
        quads = {0x2596: "c", 0x2597: "d", 0x2598: "a", 0x2599: "acd", 0x259A: "ad", 0x259B: "abc",
                 0x259C: "abd", 0x259D: "b", 0x259E: "bc", 0x259F: "bcd"}[cp]
        for q in quads:  # a b / c d
            x0 = 0 if q in "ac" else hw
            y0 = 0 if q in "ab" else hh
            rect(d, x0, y0, x0 + hw, y0 + hh)
    return img


def draw_powerline(g, cp):
    img, d = canvas(g)
    w, h = g.W * SS, g.H * SS
    lw = max(1.25, 1.5 * g.s)         # chevron stroke (1.5 px at 12x24)
    inset = lw * 2 / 3 * SS           # keep the chevron's tip inside the cell
    if cp == 0xE0B0: d.polygon([(0, 0), (w, h / 2), (0, h)], fill=255)
    elif cp == 0xE0B2: d.polygon([(w, 0), (0, h / 2), (w, h)], fill=255)
    elif cp == 0xE0B1: d.line([(0, 0), (w - inset, h / 2), (0, h)], fill=255, width=round(lw * SS), joint="curve")
    elif cp == 0xE0B3: d.line([(w, 0), (inset, h / 2), (w, h)], fill=255, width=round(lw * SS), joint="curve")
    return img


def braille_dots(g):
    """Pixel boxes (x0, y0, size) of the 8 dots, on a uniform pitch so patterns tile across cells."""
    dsz = max(1, snap(3 * g.s))
    xs = [snap(g.W * (2 * c + 1) / 4 - dsz / 2) for c in range(2)]
    ys = [snap(g.H * (2 * r + 1) / 8 - dsz / 2) for r in range(4)]
    pos = [(0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2), (0, 3), (1, 3)]
    return [(xs[c], ys[r], dsz) for c, r in pos]


def draw_braille(g, cp):
    bits = cp - 0x2800
    dots = [b for i, b in enumerate(braille_dots(g)) if bits & (1 << i)]

    def inside(x, y):
        m = np.zeros(x.shape, bool)
        for x0, y0, sz in dots:
            if sz <= 2:  # too small to round: square dots
                m |= (x >= x0) & (x < x0 + sz) & (y >= y0) & (y < y0 + sz)
            else:        # round dots inscribed in the pixel box (slightly fuller than a circle)
                rad = sz / 2 * 1.12
                m |= ((x >= x0) & (x < x0 + sz) & (y >= y0) & (y < y0 + sz) &
                      (np.hypot(x - x0 - sz / 2, y - y0 - sz / 2) <= rad))
        return m
    return sdf_canvas(g, inside)


def draw_media(g, cp):
    # Designed on the 12x24 grid (symbols span y 7..17), scaled and centred on the cell.
    img, d = canvas(g)
    s, W, H = g.s, g.W, g.H
    X = lambda v: snap(v * s)
    Y = lambda v: H // 2 + snap((v - 12) * s)
    P = lambda pts: [(X(x) * SS, Y(y) * SS) for x, y in pts]
    if cp == 0x23FA:  # ⏺ record: filled circle, symmetric in the cell
        m = X(1)
        dia = W - 2 * m
        y0 = H // 2 - dia // 2
        d.ellipse([m * SS, y0 * SS, (m + dia) * SS - 1, (y0 + dia) * SS - 1], fill=255)
    elif cp == 0x23F5:  # ⏵ play
        d.polygon(P([(2, 7), (11, 12), (2, 17)]), fill=255)
    elif cp == 0x23F4:  # ⏴
        d.polygon(P([(10, 7), (1, 12), (10, 17)]), fill=255)
    elif cp == 0x23F6:  # ⏶
        d.polygon(P([(1, 16), (6, 7), (11, 16)]), fill=255)
    elif cp == 0x23F7:  # ⏷
        d.polygon(P([(1, 8), (6, 17), (11, 8)]), fill=255)
    elif cp == 0x23F8:  # ⏸ pause
        rect(d, X(2), Y(7), X(5), Y(17))
        rect(d, X(7), Y(7), X(10), Y(17))
    elif cp == 0x23F9:  # ⏹ stop
        rect(d, X(1), Y(7), X(11), Y(17))
    return img


def draw_corner(g, cp):
    img, d = canvas(g)
    L = g.L
    x0 = snap(3 * g.s - L / 2)          # vertical stroke, 3 px from the left at 12x24
    yc = 15 * g.sy                      # horizontal stroke centre, 15 px down at 12x24
    if cp == 0x23BF:    # ⎿ vertical from the top down to y, then right
        y0 = snap(yc - L / 2)
        rect(d, x0, 0, x0 + L, y0 + L)
        rect(d, x0, y0, g.W, y0 + L)
    elif cp == 0x23BE:  # ⎾ from the bottom up to y, then right
        y0 = snap(g.H - yc - L / 2)
        rect(d, x0, y0, x0 + L, g.H)
        rect(d, x0, y0, g.W, y0 + L)
    return img


def draw_scan(g, cp):
    # ⎺ ⎻ ⎼ ⎽: horizontal scan lines 1, 3, 7, 9 of a 9-line cell (line 5 is ─), as used by
    # ncurses' line-drawing set; full width so they join across cells.
    img, d = canvas(g)
    n = {0x23BA: 1, 0x23BB: 3, 0x23BC: 7, 0x23BD: 9}[cp]
    y0 = min(g.H - g.L, max(0, snap(g.H * (n - 0.5) / 9 - g.L / 2)))
    rect(d, 0, y0, g.W, y0 + g.L)
    return img


def drawn(g, cp):
    if cp in (0x23BE, 0x23BF): return draw_corner(g, cp)
    if 0x23BA <= cp <= 0x23BD: return draw_scan(g, cp)
    if cp in BOX: return draw_box(g, cp)
    if cp in DASH: return draw_dash(g, cp)
    if 0x256D <= cp <= 0x2570: return draw_arc(g, cp)
    if 0x2571 <= cp <= 0x2573: return draw_diag(g, cp)
    if 0x2580 <= cp <= 0x259F: return draw_block(g, cp)
    if 0xE0B0 <= cp <= 0xE0B3: return draw_powerline(g, cp)
    if 0x2800 <= cp <= 0x28FF: return draw_braille(g, cp)
    if 0x23F4 <= cp <= 0x23FA: return draw_media(g, cp)
    return None


def is_drawn(cp):
    """Mirrors drawn()."""
    return (cp in (0x23BE, 0x23BF) or 0x23BA <= cp <= 0x23BD or cp in BOX or cp in DASH or 0x256D <= cp <= 0x2573 or
            0x2580 <= cp <= 0x259F or 0xE0B0 <= cp <= 0xE0B3 or 0x2800 <= cp <= 0x28FF or
            0x23F4 <= cp <= 0x23FA)


def downsample(g, img):
    return img.resize((g.W, g.H), Image.BOX)

# ---------------------------------------------------------------------------
# Font glyphs


class Source:
    def __init__(self, name, path, index, mono):
        self.name, self.path, self.mono = name, path, mono
        t = TTCollection(path).fonts[index] if path.endswith(".ttc") else TTFont(path)
        self.cmap = t.getBestCmap()
        self.index = index
        self.cache = {}

    def font(self, size):
        if size not in self.cache:
            self.cache[size] = ImageFont.truetype(self.path, size, index=self.index,
                                                  layout_engine=ImageFont.Layout.BASIC)
        return self.cache[size]

    def has_ink(self, cp):
        """Size-independent inclusion test (at the 12x24 reference size)."""
        try:
            x0, y0, x1, y1 = self.font(20).getbbox(chr(cp), anchor="ls")
        except (OSError, RuntimeError, ValueError):
            return False
        return x1 > x0 and y1 > y0

    def render(self, g, cp):
        W, H = g.W, g.H
        ch = chr(cp)
        size = g.text_size
        f = self.font(size)
        x0, y0, x1, y1 = f.getbbox(ch, anchor="ls")
        img = Image.new("L", (W, H), 0)
        if x1 <= x0 or y1 <= y0:
            return img
        # Shrink only when the ink is larger than the cell; otherwise just move it inside.
        scale = min(1.0, (W - 1) / (x1 - x0) if (x1 - x0) > W else 1.0, (H - 1) / (y1 - y0) if (y1 - y0) > H else 1.0)
        if not self.mono:  # proportional symbol fonts: aim for a cell-sized symbol
            scale = min(scale, (W - 1) / (x1 - x0))
        if scale < 1.0:
            size = max(6 * g.s, int(size * scale))
            f = self.font(size)
            x0, y0, x1, y1 = f.getbbox(ch, anchor="ls")
        d = ImageDraw.Draw(img)
        x = 0 if (self.mono and x0 >= 0 and x1 <= W) else (W - (x1 - x0)) / 2 - x0
        # On the baseline; a glyph that sticks out (accents, cedillas) moves by whole pixels
        # just enough to fit, so it stays as close to the baseline as possible.
        y = g.baseline
        if y1 - y0 > H:
            y = (H - (y1 - y0)) / 2 - y0
        elif y + y0 < 0:
            y = -y0
        elif y + y1 > H:
            y = H - y1
        d.text((x, y), ch, font=f, fill=255, anchor="ls")
        return img


def load_sources():
    missing = [f[1] for f in FONTS if not os.path.exists(f[1])]
    if missing:
        sys.exit("missing fonts (run sh tools/fetch_fonts.sh):\n  " + "\n  ".join(os.path.normpath(m) for m in missing))
    return [Source(*f) for f in FONTS]


def glyph_plan(sources):
    """code point -> source (None = drawn). Independent of the cell size."""
    plan = {}
    for lo, hi in RANGES:
        for cp in range(lo, hi + 1):
            if is_drawn(cp):
                plan[cp] = None
                continue
            for s in sources:
                if cp in s.cmap:
                    if s.has_ink(cp):
                        plan[cp] = s
                    break
    return plan


def build(g, sources, plan):
    glyphs, origin = {}, {}
    for cp, s in plan.items():
        if s is None:
            glyphs[cp] = downsample(g, drawn(g, cp))
            origin[cp] = "drawn"
        else:
            try:
                glyphs[cp] = s.render(g, cp)
            except (OSError, RuntimeError, ValueError):
                glyphs[cp] = Image.new("L", (g.W, g.H), 0)
            origin[cp] = s.name
    return glyphs, origin


def pack(g, img):
    px = img.tobytes()
    out = bytearray()
    for i in range(0, g.W * g.H, 2):
        a, b = (px[i] * 15 + 127) // 255, (px[i + 1] * 15 + 127) // 255
        out.append(a << 4 | b)
    return bytes(out)


def write_c(g, glyphs, origin):
    name = f"{g.W}x{g.H}"
    out = os.path.normpath(os.path.join(OUT_DIR, f"font_{name}.cpp"))
    cps = sorted(glyphs)
    counts = {}
    for cp in cps:
        counts[origin[cp]] = counts.get(origin[cp], 0) + 1
    gb = g.W * g.H // 2
    per_line = max(8, min(32, gb))
    with open(out, "w") as f:
        core = (g.W, g.H) in CORE_SIZES
        f.write(f"// Generated by tools/mkfont.py --size {name} - do not edit.\n")
        f.write("// Sources: " + ", ".join(f"{k} ({v})" for k, v in counts.items()) + "\n")
        f.write("// Fira Mono, Noto Sans Symbols / Symbols 2 / Math: SIL OFL 1.1; Nerd Fonts patches: MIT;\n")
        f.write("// DejaVu Sans Mono: Bitstream Vera licence (see fonts/LICENSES.md). Box drawing, blocks,\n")
        f.write("// Powerline separators and braille are drawn by the generator.\n")
        f.write('#include "font.h"\n')
        if not core:
            f.write("#if PT_FONTS_ALL\n")
        f.write('\nnamespace term {\nnamespace {\n\n')
        f.write("const uint32_t kCodepoints[] = {\n")
        for i in range(0, len(cps), 10):
            f.write("  " + ", ".join(f"0x{c:04X}" for c in cps[i:i + 10]) + ",\n")
        f.write("};\n\n")
        f.write(f"// {len(cps)} glyphs x {gb} bytes\n")
        f.write("const uint8_t kBitmaps[] = {\n")
        for cp in cps:
            b = pack(g, glyphs[cp])
            f.write(f"  // U+{cp:04X}\n")
            for i in range(0, len(b), per_line):
                f.write("  " + ",".join(f"0x{x:02X}" for x in b[i:i + per_line]) + ",\n")
        f.write("};\n\n}  // namespace\n\n")
        f.write(f"const Font kFont{name} = {{{g.W}, {g.H}, {len(cps)}, kCodepoints, kBitmaps}};\n\n")
        f.write("}  // namespace term\n")
        if not core:
            f.write("\n#endif  // PT_FONTS_ALL\n")
    print(f"{name}: {len(cps)} glyphs, {len(cps) * gb} bitmap bytes -> {out}  ({counts})")
    return len(cps) * gb


SAMPLE = [
    "\ue0b0 ~/projects \ue0b1 \ue0a0 main \ue0b0▓▒░        ░▒▓\ue0b2 ✔ \ue0b3 12:34 \ue0b2 ↵ 1",  # Powerline (PUA)
    "╭──────────────────────────╮ ┌─┬─┐ ╔═╦═╗ ━┃┏┓┗┛ ┄┆╌╎",
    "│ ✻ Welcome to Claude Code │ ├─┼─┤ ╠═╬═╣ ▀▄█▌▐ ░▒▓ ▖▗▘▝",
    "╰──────────────────────────╯ └─┴─┘ ╚═╩═╝ ⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏ ⣿",
    "⏺ Read(src/main.cpp)  ⎿ Found 3 files  ✶ ✳ ✢ · ✽ ❯ ● ○ ⚠ ★",
    "The quick brown fox jumps over the lazy dog 0123456789 {}[]()<>=+-*/\\|~`'\"",
    "ÀÉÎõü ßçñ αβγδ λπσω АБВГД → ← ↑ ↓ ⇡ ⇣ ≤ ≥ ≠ ∞ … © ® ™ € £",
    "",
    "┌──┬──┐ ╔══╦══╗ ╭────╮ ┏━━┳━━┓ ░░▒▒▓▓██ ▁▂▃▄▅▆▇█",
    "│  │  │ ║  ║  ║ │    │ ┃  ┃  ┃ ░░▒▒▓▓██ ▏▎▍▌▋▊▉█",
    "├──┼──┤ ╠══╬══╣ │    │ ┣━━╋━━┫ ▀▄▌▐ ▖▗▘▝ ▚▞▙▛▜▟",
    "│  │  │ ║  ║  ║ │    │ ┃  ┃  ┃ ┄┄┈┈╌╌ ┆┊╎ ╱╲╳",
    "└──┴──┘ ╚══╩══╝ ╰────╯ ┗━━┻━━┛ ⏺⏵⏴⏶⏷⏸⏹ ⎿ ⎾ ⣿⡇⢸",
    "╒══╤══╕ ┍━━┯━━┑ ╓──╥──╖ ┢━━╈━━┪ ⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏",
    "╞══╪══╡ ┝━━┿━━┥ ╟──╫──╢ ┡━━╇━━┩ ╴╵╶╷╸╹╺╻╼╽╾╿ ⎺⎻─⎼⎽",
    "“quotes” ‘’ … — – · • ‰ ′″ ※ ← → ⇒ ⇔ ∀∃∈∉∑∏√∫≈≡ ⌘⌥⇧⌃⏎ ☀☁☂★☆♠♣♥♦ ✓✔✗✘ ❯❮ ➜",
]


def preview(g, glyphs, path, lines, scale=3):
    W, H = g.W, g.H
    cols = max(len(l) for l in lines)
    img = Image.new("L", (W * cols * scale, H * len(lines) * scale), 255)
    for r, line in enumerate(lines):
        for c, ch in enumerate(line):
            gl = glyphs.get(ord(ch))
            if gl is None:
                continue
            inv = Image.eval(gl, lambda v: 255 - v).resize((W * scale, H * scale), Image.NEAREST)
            img.paste(inv, (c * W * scale, r * H * scale))
    img.save(path)
    print("preview:", path)


def parse_size(s):
    try:
        w, h = (int(v) for v in s.lower().split("x"))
    except ValueError:
        raise argparse.ArgumentTypeError(f"bad size {s!r}, expected WxH")
    if w % 2 or w < 6 or h < w:
        raise argparse.ArgumentTypeError(f"bad size {s!r}: W must be even and >= 6, H >= W")
    return w, h


def main():
    ap = argparse.ArgumentParser()
    grp = ap.add_mutually_exclusive_group(required=True)
    grp.add_argument("--size", type=parse_size, help="cell size WxH (W even), e.g. 12x24")
    grp.add_argument("--all", action="store_true", help="build " + ", ".join(f"{w}x{h}" for w, h in SIZES))
    ap.add_argument("--preview", help="write a sample PNG (with --all: one per size, suffixed _WxH)")
    args = ap.parse_args()
    sizes = SIZES if args.all else [args.size]
    sources = load_sources()
    plan = glyph_plan(sources)
    total = 0
    for w, h in sizes:
        g = Geometry(w, h)
        glyphs, origin = build(g, sources, plan)
        total += write_c(g, glyphs, origin)
        if args.preview:
            path = args.preview
            if args.all:
                root, ext = os.path.splitext(path)
                path = f"{root}_{w}x{h}{ext or '.png'}"
            preview(g, glyphs, path, SAMPLE)
    if len(sizes) > 1:
        print(f"total bitmap bytes: {total}")


if __name__ == "__main__":
    main()
