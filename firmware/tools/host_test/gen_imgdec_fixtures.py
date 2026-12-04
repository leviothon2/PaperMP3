#!/usr/bin/env python3
"""Writes imgdec_fixtures.h for test_imgdec.c (needs Pillow).

Each fixture is an encoded image plus the 136x136 gray it should come out as: Pillow decodes the
file (all scans, full precision), takes luminance, and box-filters it with the same column/row
spans as app/artcache.c. The firmware's decoder may differ a little (scaled IDCT, progressive
refinement scans skipped), so the test allows a small mean error."""
import io, math, sys
from PIL import Image, ImageDraw

A = 136

def scene(w, h, mode='RGB'):
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            r = int(255 * x / max(1, w - 1))
            g = int(255 * y / max(1, h - 1))
            b = int(127 + 127 * math.sin((x + y) / max(w, h) * 6.28))
            px[x, y] = (r, g, b)
    d = ImageDraw.Draw(im)
    d.ellipse((w * 0.25, h * 0.25, w * 0.75, h * 0.75), fill=(250, 250, 240))
    d.rectangle((w * 0.05, h * 0.6, w * 0.3, h * 0.9), fill=(10, 10, 20))
    d.line((0, h - 1, w - 1, 0), fill=(0, 0, 0), width=max(1, w // 60))
    return im if mode == 'RGB' else im.convert(mode)

def span(i, n):
    a, b = i * A // n, (i + 1) * A // n
    return a, max(b, a + 1)

def jpeg_scale(im):
    """The decoder's output size: the same k rule as imgdec.c parse_sof()."""
    from PIL import JpegImagePlugin
    w, h = im.size
    samp = JpegImagePlugin.get_sampling(im) if im.mode != 'L' else 0
    hmax, vmax = {0: (1, 1), 1: (2, 1), 2: (2, 2)}.get(samp, (1, 1))
    if im.mode == 'L': hmax = vmax = 1
    mcux, mcuy = -(-w // (8 * hmax)), -(-h // (8 * vmax))
    gw, gh = mcux * hmax, mcuy * vmax
    k = 8
    while k > 1 and (w * (k // 2) + 7) // 8 >= A and (h * (k // 2) + 7) // 8 >= A: k //= 2
    if im.info.get('progressive') or im.info.get('progression'):
        while k > 1 and gw * gh * k * k * 2 > 96 * 1024: k //= 2
    return k

def expected(data):
    im = Image.open(io.BytesIO(data))
    if im.format == 'JPEG' and im.mode == 'RGB':
        im.draft('YCbCr', im.size)          # Y straight from libjpeg, no RGB round trip
    im.load()
    if im.format == 'JPEG':
        # luminance at the decoder's scale: each output sample = mean of its 8/k x 8/k source block
        k = jpeg_scale(im)
        y = im.split()[0] if im.mode == 'YCbCr' else im.convert('L')
        f = 8 // k
        w, h = y.size
        ow, oh = (w * k + 7) // 8, (h * k + 7) // 8
        src = y.load()
        small = Image.new('L', (ow, oh))
        sp = small.load()
        for oy in range(oh):
            for ox in range(ow):
                xs = range(ox * f, min(w, ox * f + f)); ys = range(oy * f, min(h, oy * f + f))
                sp[ox, oy] = round(sum(src[x, yy] for x in xs for yy in ys) / (len(xs) * len(ys)))
        im = small
    if im.mode in ('RGBA', 'LA', 'PA') or (im.mode == 'P' and 'transparency' in im.info):
        im = im.convert('RGBA')
        bg = Image.new('RGBA', im.size, (255, 255, 255, 255))
        im = Image.alpha_composite(bg, im)
    if im.mode == 'I;16' or im.mode == 'I':
        im = im.point(lambda v: v / 256).convert('L')
    lum = im.convert('RGB')
    w, h = lum.size
    p = lum.load()
    acc = [0] * (A * A)
    cx, cy = [0] * A, [0] * A
    for x in range(w):
        a, b = span(x, w)
        for t in range(a, b): cx[t] += 1
    for y in range(h):
        a, b = span(y, h)
        for t in range(a, b): cy[t] += 1
    for y in range(h):
        ya, yb = span(y, h)
        for x in range(w):
            r, g, bb = p[x, y][:3]
            v = (r * 77 + g * 150 + bb * 29) >> 8
            xa, xb = span(x, w)
            for ty in range(ya, yb):
                for tx in range(xa, xb):
                    acc[ty * A + tx] += v
    return bytes(acc[i] // (cx[i % A] * cy[i // A]) for i in range(A * A))

def jpg(im, **kw):
    b = io.BytesIO(); im.save(b, 'JPEG', **kw); return b.getvalue()

def png(im, **kw):
    b = io.BytesIO(); im.save(b, 'PNG', **kw); return b.getvalue()

def adam7(im):
    """Pillow can't write interlaced PNGs: a small Adam7 RGB8 encoder (filter 4 rows)."""
    import struct, zlib
    w, h = im.size
    px = im.convert('RGB').load()
    raw = bytearray()
    for sx, sy, dx, dy in ((0,0,8,8),(4,0,8,8),(0,4,4,8),(2,0,4,4),(0,2,2,4),(1,0,2,2),(0,1,1,2)):
        cols = range(sx, w, dx)
        prev = None
        for y in range(sy, h, dy):
            row = bytes(c for x in cols for c in px[x, y])
            if not row: continue
            f = bytearray(row)
            for i in range(len(row)):
                a = row[i - 3] if i >= 3 else 0
                b = prev[i] if prev else 0
                c = prev[i - 3] if prev and i >= 3 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else b if pb <= pc else c
                f[i] = (row[i] - pr) & 255
            raw += b'\x04' + f
            prev = row
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 1)) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))

fx = []
fx.append(('jpg_base420_500', jpg(scene(500, 500), quality=90)))
try:
    fx.append(('jpg_base444_rst_300', jpg(scene(300, 300), quality=92, subsampling=0, restart_marker_blocks=7)))
except TypeError:
    fx.append(('jpg_base444_300', jpg(scene(300, 300), quality=92, subsampling=0)))
fx.append(('jpg_base422_420x260', jpg(scene(420, 260), quality=88, subsampling=1)))
fx.append(('jpg_gray_200x150', jpg(scene(200, 150, 'L'), quality=90)))
fx.append(('jpg_base_1500', jpg(scene(1500, 1500), quality=80)))
fx.append(('jpg_prog_1100', jpg(scene(1100, 1100), quality=85, progressive=True)))
fx.append(('jpg_prog_600', jpg(scene(600, 600), quality=88, progressive=True)))
fx.append(('jpg_prog_300', jpg(scene(300, 300), quality=90, progressive=True)))
fx.append(('jpg_prog_200', jpg(scene(200, 200), quality=90, progressive=True)))
fx.append(('jpg_prog_gray_400', jpg(scene(400, 400, 'L'), quality=90, progressive=True)))
fx.append(('jpg_prog444_500', jpg(scene(500, 500), quality=90, progressive=True, subsampling=0)))
fx.append(('jpg_small_100', jpg(scene(100, 100), quality=90)))
fx.append(('png_rgb8_300x200', png(scene(300, 200))))
pal = scene(200, 200).quantize(16)
pal.info['transparency'] = 3
b = io.BytesIO(); pal.save(b, 'PNG', bits=4, transparency=3); fx.append(('png_pal4_trns_200', b.getvalue()))
gl = scene(150, 150, 'L')
i16 = Image.new('I;16', gl.size); i16.putdata([v * 257 for v in gl.getdata()])
fx.append(('png_gray16_150', png(i16)))
rgba = scene(257, 257).convert('RGBA')
rgba.putalpha(Image.linear_gradient('L').resize((257, 257)))
fx.append(('png_rgba_257', png(rgba)))
fx.append(('png_rgb_adam7_201', adam7(scene(201, 137))))
fx.append(('png_gray1_64', png(scene(64, 64, 'L').convert('1'))))
fx.append(('png_la_180', png(scene(180, 180, 'L').convert('LA'))))

with open(sys.argv[1], 'w') as f:
    f.write('/* generated by gen_imgdec_fixtures.py */\n#include <stdint.h>\n')
    for name, data in fx:
        f.write('static const uint8_t %s_data[%d] = {%s};\n' % (name, len(data), ','.join(map(str, data))))
        f.write('static const uint8_t %s_want[%d] = {%s};\n' % (name, A * A, ','.join(map(str, expected(data)))))
    f.write('static const struct { const char *name; const uint8_t *data; unsigned len; const uint8_t *want; } k_fx[] = {\n')
    for name, data in fx:
        f.write('    { "%s", %s_data, %d, %s_want },\n' % (name, name, len(data), name))
    f.write('};\n')
