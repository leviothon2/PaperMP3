#!/usr/bin/env python3
"""Build the non-ASCII font pack (3.0.0) - see app/textx.h for the format.

Renders every character the player may meet in tags and file names that
the built-in ASCII fonts lack, at the firmware's 8 UI sizes, 1 bit per
pixel, in the same layout as tools/gen_font.py (line height and baseline
of DejaVu Sans Condensed at that size, so the new glyphs line up with
the built-in ones).

Character set: Latin-1 Supplement, Latin Extended-A/B, Greek, Cyrillic,
general punctuation and symbols, CJK punctuation, hiragana, katakana,
fullwidth forms, every kanji in JIS X 0208 (levels 1+2), and the 2,350
Hangul syllables of KS X 1001. About 10,000 characters, ~5 MB.

The pack is not copied to the card by hand: tools/bundle_update.py
appends it to the firmware update file, and the player's library update
copies it to /.eplayer/fontpack.bin, then makes /.eplayer/glyphs.bin
with only the characters the card's music uses.

Usage:
  gen_fontpack.py --latin DejaVuSansCondensed.ttf
                  --latin-bold DejaVuSansCondensed-Bold.ttf
                  --cjk NotoSansCJK-Regular.ttc --cjk-bold NotoSansCJK-Bold.ttc
                  -o fontpack.bin
Noto Sans CJK (SIL OFL 1.1) and DejaVu (Bitstream Vera licence) may be
redistributed with the firmware.
"""
import argparse
import struct
import zlib

from fontTools.ttLib import TTCollection, TTFont
from PIL import Image, ImageDraw, ImageFont

# (px, bold) for ui11, ui14, ui16b, ui17, ui18b, ui19b, ui21, ui23b
SIZES = [(11, False), (14, False), (16, True), (17, False),
         (18, True), (19, True), (21, False), (23, True)]


def charset():
    cps = set()
    for lo, hi in [(0xA0, 0x24F), (0x370, 0x3FF), (0x400, 0x4FF),
                   (0x2010, 0x2027), (0x2030, 0x205E), (0x20AC, 0x20AC),
                   (0x2100, 0x215F), (0x2190, 0x2199), (0x2460, 0x24FF),
                   (0x25A0, 0x25FF), (0x2600, 0x266F),
                   (0x3000, 0x30FF), (0x31F0, 0x31FF), (0xFF01, 0xFF9F)]:
        cps.update(range(lo, hi + 1))
    for codec, rows in (("euc_jp", range(0xA1, 0xFF)), ("euc_kr", range(0xB0, 0xC9))):
        for a in rows:                       # JIS X 0208 / KS X 1001 Hangul
            for b in range(0xA1, 0xFF):
                try:
                    s = bytes([a, b]).decode(codec)
                except UnicodeDecodeError:
                    continue
                if len(s) == 1:
                    cps.add(ord(s))
    return sorted(c for c in cps if c >= 0x80 and not 0xD800 <= c < 0xE000)


def cmap_of(path, index=0):
    if path.lower().endswith((".ttc", ".otc")):
        return TTCollection(path)[index].getBestCmap()
    return TTFont(path).getBestCmap()


def render(font, ch, H, A, cjk):
    """1-bpp rows (MSB first), width, advance - gen_font.py layout."""
    adv = max(1, int(round(font.getlength(ch))))
    w = adv
    y0 = 0
    if cjk:                                  # CJK font: put its baseline on A
        y0 = A - font.getmetrics()[0]
    img = Image.new("1", (w + 4, H), 0)
    ImageDraw.Draw(img).text((0, y0), ch, font=font, fill=1)
    img = img.crop((0, 0, w, H))
    px = img.load()
    stride = (w + 7) // 8
    out = bytearray()
    for y in range(H):
        for bx in range(stride):
            b = 0
            for bit in range(8):
                x = bx * 8 + bit
                if x < w and px[x, y]:
                    b |= 0x80 >> bit
            out.append(b)
    return w, adv, bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--latin", required=True)
    ap.add_argument("--latin-bold", required=True)
    ap.add_argument("--cjk", required=True)
    ap.add_argument("--cjk-bold", required=True)
    ap.add_argument("--jp-index", type=int, default=0, help="JP face in the .ttc")
    ap.add_argument("--kr-index", type=int, default=1, help="KR face in the .ttc")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()

    latin_cmap = cmap_of(a.latin)
    jp_cmap = cmap_of(a.cjk, a.jp_index)
    kr_cmap = cmap_of(a.cjk, a.kr_index)
    fonts = []
    heights = []
    for px, bold in SIZES:
        lat = ImageFont.truetype(a.latin_bold if bold else a.latin, px)
        asc, desc = lat.getmetrics()
        cjk_path = a.cjk_bold if bold else a.cjk
        fonts.append((lat,
                      ImageFont.truetype(cjk_path, px, index=a.jp_index),
                      ImageFont.truetype(cjk_path, px, index=a.kr_index),
                      asc + desc, asc))
        heights.append(asc + desc)

    index, data = [], bytearray()
    for cp in charset():
        ch = chr(cp)
        if cp in latin_cmap and not (0x3000 <= cp < 0xA000 or cp >= 0xAC00):
            which = 0
        elif cp in jp_cmap:
            which = 1
        elif cp in kr_cmap:
            which = 2
        elif cp in latin_cmap:
            which = 0
        else:
            continue
        rec = bytearray(16)                  # u16 sub[8]
        subs = []
        for lat, jp, kr, H, A in fonts:
            f = (lat, jp, kr)[which]
            w, adv, bits = render(f, ch, H, A, which != 0)
            if w > 255 or adv > 255:
                break
            subs.append(len(rec))
            rec += bytes([w, adv]) + bits
        if len(subs) != 8 or len(rec) > 1024:
            continue
        rec[0:16] = struct.pack("<8H", *subs)
        index.append((cp, len(data)))
        data += rec

    count = len(index)
    index_off = 32
    data_off = 32 + 8 * count
    body = b"".join(struct.pack("<II", c, o) for c, o in index) + bytes(data)
    pack_id = zlib.crc32(body) or 1
    hdr = struct.pack("<4sHBBIII8BI", b"EGP1", 1, 8, 0, count, index_off, data_off,
                      *heights, pack_id)
    assert len(hdr) == 32
    with open(a.out, "wb") as f:
        f.write(hdr + body)
    print(f"{a.out}: {count} characters, {len(hdr) + len(body)} bytes, id {pack_id:08x}")


if __name__ == "__main__":
    main()
