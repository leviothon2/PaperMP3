/**
 * @file    gfx.c
 * @brief   Software renderer over the e-ink framebuffer.
 *
 * 2.7.0: one 1-bpp plane in the SSD1681's own polarity (1 = white), so
 * the InkBoy driver takes the buffer as it is. The four gfx colours stay:
 * LIGHT and DARK are 25 % / 75 % ordered dot patterns, as since 2.5.0.
 * The second ("gray") plane that 2.5.0 left empty is gone (5 KB of RAM).
 */
#include "gfx.h"
#include "eink.h"

#include <string.h>

#define W 200
#define H 200
#define STRIDE (W / 8)

static bool s_invert;                        /* dark mode                  */

static inline uint8_t *bw(void) { return eink_framebuffer(); }   /* 1 = white */

void gfx_set_invert(bool on) { s_invert = on; }
bool gfx_invert(void)        { return s_invert; }

/* B/W stand-in for a gray level at (x, y): 2x2 ordered pattern.          */
static inline gfx_color_t bw_dither(int x, int y, gfx_color_t m)
{
    bool odd = (x & 1) && (y & 1);               /* 1 pixel in 4            */
    if (m == GFX_LIGHT) return odd ? GFX_BLACK : GFX_WHITE;   /* 25 % ink  */
    if (m == GFX_DARK)  return odd ? GFX_WHITE : GFX_BLACK;   /* 75 % ink  */
    return m;
}

static inline gfx_color_t map(gfx_color_t c)
{
    return s_invert ? (gfx_color_t)(3 - c) : c;
}

void gfx_clear(gfx_color_t c)
{
    gfx_color_t m = map(c);
    if (m == GFX_LIGHT || m == GFX_DARK) {
        /* ink at odd x on odd rows (LIGHT) or everywhere else (DARK)     */
        uint8_t odd_row  = (m == GFX_LIGHT) ? 0xAA : 0x55;  /* 1 = white  */
        uint8_t even_row = (m == GFX_LIGHT) ? 0xFF : 0x00;
        for (int y = 0; y < H; y++)
            memset(bw() + y * STRIDE, (y & 1) ? odd_row : even_row, STRIDE);
        return;
    }
    memset(bw(), (m >= GFX_DARK) ? 0x00 : 0xFF, EINK_FB_SIZE);
}

static inline void px_raw(int x, int y, gfx_color_t m)
{
    m = bw_dither(x, y, m);
    uint32_t o = (uint32_t)y * STRIDE + (uint32_t)(x >> 3);
    uint8_t  b = 0x80u >> (x & 7);
    if (m >= GFX_DARK) bw()[o] &= (uint8_t)~b; else bw()[o] |= b;
}

void gfx_pixel(int x, int y, gfx_color_t c)
{
    if ((unsigned)x >= W || (unsigned)y >= H) return;
    px_raw(x, y, map(c));
}

gfx_color_t gfx_get_pixel(int x, int y)
{
    if ((unsigned)x >= W || (unsigned)y >= H) return GFX_WHITE;
    uint32_t o = (uint32_t)y * STRIDE + (uint32_t)(x >> 3);
    uint8_t  b = 0x80u >> (x & 7);
    gfx_color_t m = (bw()[o] & b) ? GFX_WHITE : GFX_BLACK;
    return s_invert ? (gfx_color_t)(3 - m) : m;   /* undo mapping         */
}

void gfx_hline(int x, int y, int w, gfx_color_t c)
{
    for (int i = 0; i < w; i++) gfx_pixel(x + i, y, c);
}

void gfx_vline(int x, int y, int h, gfx_color_t c)
{
    for (int i = 0; i < h; i++) gfx_pixel(x, y + i, c);
}

void gfx_rect(int x, int y, int w, int h, gfx_color_t c)
{
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

void gfx_fill_rect(int x, int y, int w, int h, gfx_color_t c)
{
    for (int j = 0; j < h; j++) gfx_hline(x, y + j, w, c);
}

void gfx_invert_rect(int x, int y, int w, int h)
{
    /* black <-> white                                                    */
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int px = x + i, py = y + j;
            if ((unsigned)px >= W || (unsigned)py >= H) continue;
            bw()[py * STRIDE + (px >> 3)] ^= 0x80u >> (px & 7);
        }
}

/* ---- text ------------------------------------------------------------- */

/* 3.0.0: strings are UTF-8. ASCII comes from the built-in fonts; any
 * other character from the glyph provider (app/textx.c: the glyph file
 * the library update made), or '?' when it has none.                    */
static gfx_xglyph_fn s_xglyph;

void gfx_set_xglyph(gfx_xglyph_fn fn) { s_xglyph = fn; }

uint32_t gfx_utf8_next(const char **ps)
{
    const uint8_t *s = (const uint8_t *)*ps;
    uint8_t c = s[0];
    uint32_t cp, n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
                     (c & 0xF8) == 0xF0 ? 4 : 0;
    if (!n) { *ps += 1; return '?'; }
    cp = n == 1 ? c : n == 2 ? (c & 0x1Fu) : n == 3 ? (c & 0x0Fu) : (c & 0x07u);
    for (uint32_t k = 1; k < n; k++) {
        if ((s[k] & 0xC0) != 0x80) { *ps += k; return '?'; }   /* cut off */
        cp = (cp << 6) | (s[k] & 0x3Fu);
    }
    *ps += n;
    return cp;
}

typedef struct { int w, adv, stride; const uint8_t *bm; } gl_t;

static void glyph(const font_t *f, uint32_t cp, gl_t *g)
{
    if (cp >= 0x80 && s_xglyph) {
        gfx_xglyph_t x;
        if (s_xglyph(f, cp, &x)) {
            g->w = x.width; g->adv = x.advance; g->stride = (x.width + 7) / 8; g->bm = x.bits;
            return;
        }
    }
    uint8_t c = (cp >= f->first && cp <= f->last) ? (uint8_t)cp : '?';
    const font_glyph_t *fg = &f->glyphs[c - f->first];
    g->w = fg->width; g->adv = fg->advance; g->stride = (fg->width + 7) / 8;
    g->bm = &f->bitmaps[fg->offset];
}

int gfx_text(const font_t *f, int x, int y, const char *s, gfx_color_t c)
{
    /* 2.6.0: on the B/W panel a dot-dithered gray glyph loses a quarter of
     * its pixels and becomes unreadable; secondary text is drawn solid.  */
    if (c == GFX_DARK) c = GFX_BLACK;
    int x0 = x;
    gl_t g;
    while (*s) {
        glyph(f, gfx_utf8_next(&s), &g);
        for (int row = 0; row < f->height; row++)
            for (int col = 0; col < g.w; col++)
                if (g.bm[row * g.stride + (col >> 3)] & (0x80u >> (col & 7)))
                    gfx_pixel(x + col, y + row, c);
        x += g.adv;
    }
    return x - x0;
}

int gfx_text_width(const font_t *f, const char *s)
{
    int w = 0;
    gl_t g;
    while (*s) { glyph(f, gfx_utf8_next(&s), &g); w += g.adv; }
    return w;
}

void gfx_text_ellipsis(const font_t *f, int x, int y, int max_w,
                       const char *s, gfx_color_t c)
{
    if (gfx_text_width(f, s) <= max_w) {
        gfx_text(f, x, y, s, c);
        return;
    }
    int dots = gfx_text_width(f, "..");
    char buf[96];
    int  n = 0, w = 0;
    gl_t g;
    while (s[n]) {                              /* whole characters only  */
        const char *p = s + n;
        glyph(f, gfx_utf8_next(&p), &g);
        int len = (int)(p - (s + n));
        if (w + g.adv > max_w - dots || n + len >= (int)sizeof buf) break;
        memcpy(buf + n, s + n, (size_t)len);
        n += len;
        w += g.adv;
    }
    buf[n] = '\0';
    x += gfx_text(f, x, y, buf, c);
    gfx_text(f, x, y, "..", c);
}

/* ---- bitmaps ---------------------------------------------------------- */

void gfx_blit(int x, int y, int w, int h, const uint8_t *bits, gfx_color_t c)
{
    int stride = (w + 7) / 8;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if (bits[j * stride + (i >> 3)] & (0x80u >> (i & 7)))
                gfx_pixel(x + i, y + j, c);
}

void gfx_blit_gray_dither(int x, int y, int w, int h, const uint8_t *gray)
{
    /* Floyd-Steinberg quantised to the panel's 4 levels (0/85/170/255).
     * With 4 output levels the residual error is small, so art keeps
     * smooth midtones instead of the salt-and-pepper of 1-bit dither.
     * Single-row error buffer (w <= 200).                                */
    static const gfx_color_t lvl[4] = { GFX_BLACK, GFX_DARK, GFX_LIGHT, GFX_WHITE };
    int16_t err[204] = { 0 };
    int16_t next[204];
    for (int j = 0; j < h; j++) {
        memset(next, 0, sizeof next);
        int16_t carry = 0;
        for (int i = 0; i < w; i++) {
            int v = gray[j * w + i] + err[i + 1] + carry;
            carry = 0;
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            int q, e;
            q = (v >= 128) ? 3 : 0;                 /* plain 1-bit F-S     */
            e = v - (q ? 255 : 0);
            /* 3.1.0: album art keeps its own tones in dark mode - written
             * past map(), which would invert it with the rest.           */
            if ((unsigned)(x + i) < W && (unsigned)(y + j) < H)
                px_raw(x + i, y + j, lvl[q]);
            carry        = (int16_t)((e * 7) / 16); /* right               */
            next[i]     += (int16_t)((e * 3) / 16); /* down-left           */
            next[i + 1] += (int16_t)((e * 5) / 16); /* down                */
            next[i + 2] += (int16_t)((e * 1) / 16); /* down-right          */
        }
        memcpy(err, next, sizeof err);
    }
}

/* 2.9.0: the grayscale drive's view of a screen region. Packed 2 bpp,
 * four pixels per byte with the leftmost in the low bits, 0 white .. 3
 * black - the same numbering as gfx_color_t, so a mapped colour is its
 * own code. Outside the art: the framebuffer's black/white; the 1-px art
 * frame: true light gray (dark gray in dark mode); the art: serpentine
 * Floyd-Steinberg onto the panel's four true shades, so the 8-bit cover
 * keeps its tones as a mix of neighbouring shades rather than of black
 * and white.                                                              */
static inline void pk_put(uint8_t *pk, int stride, int x, int y, unsigned v)
{
    uint8_t *b = pk + y * stride + (x >> 2);
    unsigned sh = (unsigned)(x & 3) * 2u;
    *b = (uint8_t)((*b & ~(3u << sh)) | (v << sh));
}

static const uint8_t *s_gv_src;
static int s_gv_as;
static uint8_t gv_array(int x, int y) { return s_gv_src[y * s_gv_as + x]; }

void gfx_gray_view(uint8_t *packed, int vx, int vy, int vw, int vh,
                   int ax, int ay, int as, const uint8_t *gray)
{
    s_gv_src = gray;
    s_gv_as = as;
    gfx_gray_view_fn(packed, vx, vy, vw, vh, ax, ay, as, gv_array);
}

void gfx_gray_view_fn(uint8_t *packed, int vx, int vy, int vw, int vh,
                      int ax, int ay, int as, uint8_t (*px)(int x, int y))
{
    const int stride = vw / 4;
    for (int y = 0; y < vh; y++)
        for (int x = 0; x < vw; x++) {
            uint32_t o = (uint32_t)(vy + y) * STRIDE + (uint32_t)((vx + x) >> 3);
            bool white = bw()[o] & (0x80u >> ((vx + x) & 7));
            pk_put(packed, stride, x, y, white ? 0u : 3u);
        }
    const unsigned frame = map(GFX_LIGHT);
    for (int i = -1; i <= as; i++) {
        pk_put(packed, stride, ax - vx + i, ay - vy - 1, frame);
        pk_put(packed, stride, ax - vx + i, ay - vy + as, frame);
        pk_put(packed, stride, ax - vx - 1, ay - vy + i, frame);
        pk_put(packed, stride, ax - vx + as, ay - vy + i, frame);
    }
    static int16_t err[2][GFX_GRAY_ART_MAX + 2];
    memset(err, 0, sizeof err);
    for (int j = 0; j < as; j++) {
        int16_t *cur = err[j & 1], *nxt = err[(j & 1) ^ 1];
        memset(nxt, 0, sizeof err[0]);
        const bool rtl = j & 1;
        for (int k = 0; k < as; k++) {
            const int i = rtl ? as - 1 - k : k;
            const int d = rtl ? -1 : 1;
            int v = px(i, j) + cur[i + 1];
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            int q = (v + 42) / 85;                      /* 0 black .. 3 white */
            int e = v - q * 85;
            /* 3.1.0: not inverted in dark mode - a cover keeps its tones */
            unsigned code = (unsigned)(3 - q);          /* 0 white .. 3 black */
            pk_put(packed, stride, ax - vx + i, ay - vy + j, code);
            cur[i + 1 + d] += (int16_t)(e * 7 / 16);
            nxt[i + 1 - d] += (int16_t)(e * 3 / 16);
            nxt[i + 1]     += (int16_t)(e * 5 / 16);
            nxt[i + 1 + d] += (int16_t)(e / 16);
        }
    }
}

/* ---- widgets ----------------------------------------------------------- */

int gfx_battery_fill_px(uint8_t percent)
{
    if (percent > 100) percent = 100;
    return (percent * GFX_BATT_INNER_W) / 100;      /* 0..18 columns       */
}

void gfx_battery_icon(int x, int y, uint8_t percent, bool charging, bool absent)
{
    /* Same 22x10 + nub footprint as the old 4-bar icon; the interior is
     * now a continuous 18-px fill (each column ~5.5 %). The column past
     * the fill edge goes GFX_DARK when the remainder is >= half a column:
     * on full refreshes that reads as a finer edge; a partial refresh
     * simply rounds it to black - no extra waveform, no battery cost.    */
    if (percent > 100) percent = 100;
    gfx_rect(x, y, GFX_BATT_W, GFX_BATT_H, GFX_BLACK);
    gfx_fill_rect(x + GFX_BATT_W, y + 3, 2, 4, GFX_BLACK);

    if (absent) {
        /* No cell (USB power only): clear interior + bolt strip, then a
         * cross in the middle of the shell.                              */
        gfx_fill_rect(x + 1, y + 1, GFX_BATT_W - 2, GFX_BATT_H - 2, GFX_WHITE);
        gfx_fill_rect(x - GFX_BATT_BOLT_W, y - 1, GFX_BATT_BOLT_W, GFX_BATT_H + 2,
                      GFX_WHITE);
        /* 6x6 X centred in the 18x6 interior, 2 px wide strokes.       */
        const int ih = GFX_BATT_H - 4;                       /* 6 rows  */
        const int x0 = x + 2 + (GFX_BATT_INNER_W - ih - 1) / 2;
        for (int i = 0; i < ih; i++) {
            gfx_fill_rect(x0 + i,          y + 2 + i, 2, 1, GFX_BLACK);
            gfx_fill_rect(x0 + ih - 1 - i, y + 2 + i, 2, 1, GFX_BLACK);
        }
        return;
    }

    int fill = gfx_battery_fill_px(percent);
    int rem  = (percent * GFX_BATT_INNER_W) % 100;  /* remainder, 0..99    */

    gfx_fill_rect(x + 2, y + 2, fill, GFX_BATT_H - 4, GFX_BLACK);
    if (rem >= 50 && fill < GFX_BATT_INNER_W) {     /* half-step edge      */
        gfx_fill_rect(x + 2 + fill, y + 2, 1, GFX_BATT_H - 4, GFX_DARK);
        gfx_fill_rect(x + 3 + fill, y + 2,
                      GFX_BATT_INNER_W - fill - 1, GFX_BATT_H - 4, GFX_WHITE);
    } else {
        gfx_fill_rect(x + 2 + fill, y + 2,
                      GFX_BATT_INNER_W - fill, GFX_BATT_H - 4, GFX_WHITE);
    }

    /* Charging bolt sits beside the shell (left), never over the fill.
     * Always paint the strip so a windowed partial can remove a stale
     * bolt after unplug.                                                 */
    gfx_fill_rect(x - GFX_BATT_BOLT_W, y - 1, GFX_BATT_BOLT_W, GFX_BATT_H + 2,
                  GFX_WHITE);
    if (charging) {
        int bx = x - GFX_BATT_BOLT_W + 1;        /* 7-px-wide bolt         */
        /* top stroke \ */
        gfx_hline(bx + 3, y,     3, GFX_BLACK);
        gfx_hline(bx + 2, y + 1, 3, GFX_BLACK);
        gfx_hline(bx + 1, y + 2, 3, GFX_BLACK);
        /* cross bar     */
        gfx_hline(bx,     y + 3, 7, GFX_BLACK);
        gfx_hline(bx,     y + 4, 7, GFX_BLACK);
        /* bottom stroke \ */
        gfx_hline(bx + 3, y + 5, 3, GFX_BLACK);
        gfx_hline(bx + 2, y + 6, 3, GFX_BLACK);
        gfx_hline(bx + 1, y + 7, 3, GFX_BLACK);
    }
}

void gfx_shuffle_icon(int x, int y, gfx_color_t c)
{
    /* Two crossing arrows, 13x10.                                        */
    gfx_hline(x, y + 1, 3, c);                   /* upper-left inlet       */
    gfx_hline(x, y + 8, 3, c);                   /* lower-left inlet       */
    /* diagonals crossing in the middle                                   */
    for (int i = 0; i < 6; i++) {
        gfx_pixel(x + 3 + i, y + 2 + i, c);      /* down-right             */
        gfx_pixel(x + 3 + i, y + 7 - i, c);      /* up-right               */
    }
    gfx_hline(x + 9, y + 1, 2, c);               /* upper-right outlet     */
    gfx_hline(x + 9, y + 8, 2, c);               /* lower-right outlet     */
    /* arrow heads                                                        */
    gfx_vline(x + 11, y,     3, c);
    gfx_pixel(x + 12, y + 1, c);
    gfx_vline(x + 11, y + 7, 3, c);
    gfx_pixel(x + 12, y + 8, c);
}

int gfx_progress_fill_px(int w, uint32_t num, uint32_t den)
{
    if (den == 0) return 0;
    if (num > den) num = den;
    return (int)((uint64_t)(w - 4) * num / den);
}

void gfx_progress_bar(int x, int y, int w, int h, uint32_t num, uint32_t den)
{
    gfx_rect(x, y, w, h, GFX_BLACK);
    if (den == 0) return;
    int fill = gfx_progress_fill_px(w, num, den);
    int inner = w - 4;
    /* Half-pixel leading edge, same scheme as the battery icon.          */
    bool half = den && (((uint64_t)inner * num * 2 / den) & 1u) && fill < inner;

    gfx_fill_rect(x + 2, y + 2, fill, h - 4, GFX_BLACK);
    if (half) {
        gfx_fill_rect(x + 2 + fill, y + 2, 1, h - 4, GFX_DARK);
        gfx_fill_rect(x + 3 + fill, y + 2, inner - fill - 1, h - 4, GFX_WHITE);
    } else {
        /* Clear the remainder so partial refreshes erase old fill.       */
        gfx_fill_rect(x + 2 + fill, y + 2, inner - fill, h - 4, GFX_WHITE);
    }
}
