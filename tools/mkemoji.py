#!/usr/bin/env python3
"""Builds assets/emoji.bin, the data of the "emoji" flash partition: Noto Emoji (monochrome) outlines
that the reader draws with stb_truetype, and the table of emoji sequences that map to its glyphs.

    sh tools/fetch_fonts.sh          # fonts/NotoEmoji[wght].ttf and fonts/emoji-test.txt
    python3 tools/mkemoji.py         # needs fontTools and HarfBuzz's hb-shape on PATH

Which code point sequences are emoji comes from Unicode's emoji-test.txt (fully-qualified
sequences, plus the skin tone swatches); which glyph each one is drawn with, from shaping it with
HarfBuzz against the font, so ZWJ sequences, flags and keycaps get the font's own ligatures.
Sequences with skin tones are left out: the font has no skin-toned glyphs, and the reader skips
the modifiers and draws the base emoji.

The file (little-endian):

    header, 32 bytes
      0  "PTEM"
      4  u16 version (1), u16 number of sequences
      8  u32 offset of the sequence table
     12  u32 offset of the font, u32 its length
     20  u16 units of the em box an emoji is drawn into, i16 its vertical centre (font units)
     24  u32 length of the whole file, u32 CRC-32 (zlib) of everything after the header
    sequences, 36 bytes each, sorted by code points
      u32 code points[8] (unused ones 0; U+FE0F and skin tones removed)
      u16 glyph, u8 number of code points, u8 flags (1: drawn as emoji only when U+FE0F follows)
    font: a TrueType file with only the glyphs used, without layout tables
"""
import argparse
import io
import os
import struct
import subprocess
import sys
import tempfile
import zlib

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable
from fontTools.varLib import instancer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIN = range(0x1F3FB, 0x1F400)
MAXLEN = 8


def sequences(path):
    """(key, needs_fe0f, text) for every emoji: key without U+FE0F, text as fully qualified."""
    out = {}
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0]
        if ";" not in line:
            continue
        cps_s, status = (x.strip() for x in line.split(";", 1))
        cps = [int(x, 16) for x in cps_s.split()]
        swatch = status == "component" and len(cps) == 1 and cps[0] in SKIN
        if status != "fully-qualified" and not swatch:
            continue
        if any(c in SKIN for c in cps) and not swatch:
            continue
        key = tuple(c for c in cps if c != 0xFE0F)
        if not key or len(key) > MAXLEN or key in out:
            continue
        needs = len(key) == 1 and len(cps) > 1  # "263A FE0F": text presentation by default
        out[key] = (needs, "".join(map(chr, cps)))
    return out


def shape(font_path, texts):
    """The one visible glyph HarfBuzz shapes each text to, or None."""
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".txt", delete=False) as f:
        f.write("\n".join(texts) + "\n")
        name = f.name
    try:
        res = subprocess.run(["hb-shape", font_path, "--text-file=" + name, "--no-glyph-names", "--no-clusters"],
                             check=True, capture_output=True, text=True).stdout.splitlines()
    finally:
        os.unlink(name)
    assert len(res) == len(texts), (len(res), len(texts))
    out = []
    for r in res:
        gl = []
        for item in r.strip("[]").split("|"):
            gid, adv = item.split("+")[:2]
            if int(adv) > 0:
                gl.append(int(gid))
        out.append(gl[0] if len(gl) == 1 and gl[0] != 0 else None)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--font", default=os.path.join(ROOT, "fonts", "NotoEmoji[wght].ttf"))
    ap.add_argument("--test", default=os.path.join(ROOT, "fonts", "emoji-test.txt"))
    ap.add_argument("-o", "--out", default=os.path.join(ROOT, "assets", "emoji.bin"))
    ap.add_argument("--weight", type=float, default=400)
    a = ap.parse_args()

    seqs = sequences(a.test)
    font = instancer.instantiateVariableFont(TTFont(a.font), {"wght": a.weight})
    # Keep what shaping the sequences needs, then shape against that font (its glyph ids).
    opt = subset.Options()
    opt.layout_features = ["*"]
    opt.name_IDs = []
    opt.hinting = False
    opt.notdef_outline = True
    sub = subset.Subsetter(opt)
    sub.populate(text="".join(t for _, t in seqs.values()))
    sub.subset(font)
    with tempfile.TemporaryDirectory() as tmp:
        shaped = os.path.join(tmp, "emoji.ttf")
        font.save(shaped)
        keys = sorted(seqs)
        gids = shape(shaped, [seqs[k][1] for k in keys])
    table = [(k, g, seqs[k][0]) for k, g in zip(keys, gids) if g is not None]
    missing = len(keys) - len(table)

    # Drop every glyph the table does not use (ids kept) and the tables stb_truetype ignores.
    used = sorted({g for _, g, _ in table})
    order = font.getGlyphOrder()
    opt = subset.Options()
    opt.retain_gids = True
    opt.layout_features = []
    opt.name_IDs = []
    opt.hinting = False
    opt.notdef_outline = True
    opt.drop_tables += ["GSUB", "GPOS", "GDEF", "STAT", "vhea", "vmtx", "gasp"]
    sub = subset.Subsetter(opt)
    sub.populate(glyphs=[order[g] for g in used])
    sub.subset(font)
    assert font.getGlyphOrder()[used[-1]] == order[used[-1]]
    # stb_truetype wants a cmap; one entry is enough (glyphs are addressed by id).
    st = CmapSubtable.newSubtable(4)
    st.platformID, st.platEncID, st.language = 3, 1, 0
    st.cmap = {0x20: order[used[0]]}
    font["cmap"].tables = [st]
    font["post"].formatType = 3.0
    for t in ("name", "OS/2"):
        if t in font:
            del font[t]
    buf = io.BytesIO()
    font.save(buf)
    ttf = buf.getvalue()

    # The em box: as wide as the glyphs' advance, centred on their typical vertical middle.
    glyf, hmtx = font["glyf"], font["hmtx"]
    mids = []
    adv = 0
    for g in used:
        name = font.getGlyphOrder()[g]
        gl = glyf[name]
        adv = max(adv, hmtx[name][0])
        if gl.numberOfContours:
            mids.append((gl.yMin + gl.yMax) // 2)
    mids.sort()
    centre = mids[len(mids) // 2]

    ents = bytearray()
    for k, g, needs in sorted(table):
        ents += struct.pack("<8IHBB", *(list(k) + [0] * (MAXLEN - len(k))), g, len(k), 1 if needs else 0)
    ent_off = 32
    font_off = (ent_off + len(ents) + 3) & ~3
    body = bytes(ents) + b"\0" * (font_off - ent_off - len(ents)) + ttf
    total = 32 + len(body)
    head = struct.pack("<4sHHIIIHhII", b"PTEM", 1, len(table), ent_off, font_off, len(ttf), adv, centre, total,
                       zlib.crc32(body))
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "wb") as f:
        f.write(head + body)
    singles = sum(1 for k, _, _ in table if len(k) == 1)
    print("%s: %d sequences (%d single, %d longer; %d without a glyph), %d glyphs, font %d KB, file %d KB"
          % (os.path.relpath(a.out, ROOT), len(table), singles, len(table) - singles, missing, len(used),
             len(ttf) // 1024, total // 1024))


if __name__ == "__main__":
    sys.exit(main())
