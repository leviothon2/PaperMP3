/**
 * @file    imgdec.c
 * @brief   PNG and JPEG (progressive / any baseline) to gray rows (see imgdec.h).
 */
#include "imgdec.h"

#include <string.h>

/* ---- buffered input ------------------------------------------------------- */

typedef struct {
    const imgdec_io_t *io;
    uint32_t work;                       /* units since the last yield     */
    uint16_t pos, len;
    bool     eof;
    uint8_t  buf[512];
} src_t;

static src_t s_src;                      /* one decoder runs at a time      */

static int sget(src_t *s)
{
    if (s->pos >= s->len) {
        uint32_t got = 0;
        if (s->eof || !s->io->read(s->io->ctx, s->buf, sizeof s->buf, &got) || !got) {
            s->eof = true;
            return -1;
        }
        s->len = (uint16_t)got;
        s->pos = 0;
    }
    return s->buf[s->pos++];
}

static uint32_t sget_be(src_t *s, int n)
{
    uint32_t v = 0;
    while (n--) v = (v << 8) | (uint32_t)(sget(s) & 0xFF);
    return v;
}

static void work(src_t *s, uint32_t n)
{
    s->work += n;
    if (s->work >= 4096u) {
        s->work = 0;
        if (s->io->yield) s->io->yield();
    }
}

static uint8_t luma(int r, int g, int b) { return (uint8_t)((r * 77 + g * 150 + b * 29) >> 8); }
static uint8_t over_white(int g, int a) { return (uint8_t)((g * a + 255 * (255 - a)) / 255); }

/* =========================================================================== */
/* PNG                                                                          */
/* =========================================================================== */

typedef struct {
    src_t   *s;
    uint32_t chunk_left;
    bool     idat_end, err, done;
    uint32_t bitbuf;
    int      bitcnt;
    uint8_t *win;                        /* 32 KB inflate window           */
    uint32_t wpos;
    int16_t  lcount[16], lsym[288], dcount[16], dsym[30];
    uint8_t  lens[320];
    /* image */
    uint32_t w, h;
    int      depth, ctype, interlace, bitspp, bpp;
    uint8_t  pal[256];
    uint8_t *cur, *prev, *gray;
    uint32_t rowbytes, rpos;
    int      ftype, pass;
    uint32_t prow, pw, ph;               /* row in pass, pass size          */
} pd_t;

static const uint8_t k_a7[4][7] = {
    { 0, 4, 0, 2, 0, 1, 0 },             /* x start */
    { 0, 0, 4, 0, 2, 0, 1 },             /* y start */
    { 8, 8, 4, 4, 2, 2, 1 },             /* dx      */
    { 8, 8, 8, 4, 4, 2, 2 },             /* dy      */
};

static int idat_byte(pd_t *p)
{
    while (p->chunk_left == 0) {
        if (p->idat_end) return -1;
        sget_be(p->s, 4);                            /* CRC of the last one */
        uint32_t len = sget_be(p->s, 4);
        uint32_t type = sget_be(p->s, 4);
        if (p->s->eof || type != 0x49444154u) { p->idat_end = true; return -1; }  /* "IDAT" */
        p->chunk_left = len;
    }
    p->chunk_left--;
    return sget(p->s);
}

/* Geometry of pass `pass` (0 = not interlaced); false if it is empty.      */
static bool pass_setup(pd_t *p)
{
    for (;;) {
        uint32_t sx = 0, sy = 0, dx = 1, dy = 1;
        if (p->interlace) {
            if (p->pass >= 7) { p->done = true; return false; }
            sx = k_a7[0][p->pass]; sy = k_a7[1][p->pass]; dx = k_a7[2][p->pass]; dy = k_a7[3][p->pass];
        } else if (p->pass >= 1) { p->done = true; return false; }
        p->pw = p->w > sx ? (p->w - sx + dx - 1) / dx : 0;
        p->ph = p->h > sy ? (p->h - sy + dy - 1) / dy : 0;
        if (p->pw && p->ph) break;
        p->pass++;
    }
    p->rowbytes = (p->pw * (uint32_t)p->bitspp + 7) / 8;
    p->prow = 0;
    p->rpos = 0;
    memset(p->prev, 0, p->rowbytes);
    return true;
}

static uint8_t sample_gray(const pd_t *p, const uint8_t *r, uint32_t i)
{
    if (p->depth < 8) {
        uint32_t bit = i * (uint32_t)p->depth;
        unsigned mask = (1u << p->depth) - 1u;
        unsigned v = (r[bit >> 3] >> (8u - (unsigned)p->depth - (bit & 7u))) & mask;
        return p->ctype == 3 ? p->pal[v] : (uint8_t)(v * 255u / mask);
    }
    const int bs = p->depth / 8;                         /* 1 or 2, high byte first */
    const uint8_t *q = r + i * (uint32_t)p->bpp;
    switch (p->ctype) {
    case 0:  return q[0];
    case 2:  return luma(q[0], q[bs], q[2 * bs]);
    case 3:  return p->pal[q[0]];
    case 4:  return over_white(q[0], q[bs]);
    default: return over_white(luma(q[0], q[bs], q[2 * bs]), q[3 * bs]);
    }
}

static int paeth(int a, int b, int c)
{
    int pp = a + b - c, pa = pp > a ? pp - a : a - pp, pb = pp > b ? pp - b : b - pp,
        pc = pp > c ? pp - c : c - pp;
    return (pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c;
}

static void row_done(pd_t *p)
{
    uint8_t *x = p->cur, *u = p->prev;
    const uint32_t n = p->rowbytes, b = (uint32_t)p->bpp;
    switch (p->ftype) {
    case 1: for (uint32_t i = b; i < n; i++) x[i] = (uint8_t)(x[i] + x[i - b]); break;
    case 2: for (uint32_t i = 0; i < n; i++) x[i] = (uint8_t)(x[i] + u[i]); break;
    case 3:
        for (uint32_t i = 0; i < n; i++)
            x[i] = (uint8_t)(x[i] + (((i >= b ? x[i - b] : 0) + u[i]) >> 1));
        break;
    case 4:
        for (uint32_t i = 0; i < n; i++)
            x[i] = (uint8_t)(x[i] + paeth(i >= b ? x[i - b] : 0, u[i], i >= b ? u[i - b] : 0));
        break;
    default: break;
    }
    for (uint32_t i = 0; i < p->pw; i++) p->gray[i] = sample_gray(p, x, i);
    uint32_t sx = 0, sy = 0, dx = 1, dy = 1;
    if (p->interlace) { sx = k_a7[0][p->pass]; sy = k_a7[1][p->pass]; dx = k_a7[2][p->pass]; dy = k_a7[3][p->pass]; }
    p->s->io->row(p->s->io->u, (int)(sy + p->prow * dy), (int)sx, (int)dx, p->gray, (int)p->pw);
    work(p->s, p->pw);
    p->cur = u; p->prev = x;                             /* swap            */
    if (++p->prow >= p->ph) { p->pass++; (void)pass_setup(p); }
}

static void out(pd_t *p, uint8_t c)
{
    p->win[p->wpos++ & 0x7FFFu] = c;
    if (p->done) return;
    if (p->rpos == 0) { p->ftype = c; p->rpos = 1; return; }
    p->cur[p->rpos - 1] = c;
    if (p->rpos++ == p->rowbytes) { p->rpos = 0; row_done(p); }
}

static uint32_t bits(pd_t *p, int need)
{
    uint32_t v = p->bitbuf;
    while (p->bitcnt < need) {
        int c = idat_byte(p);
        if (c < 0) { p->err = true; c = 0; }
        v |= (uint32_t)c << p->bitcnt;
        p->bitcnt += 8;
    }
    p->bitbuf = need >= 32 ? 0 : v >> need;
    p->bitcnt -= need;
    return need ? v & ((1u << need) - 1u) : 0;
}

/* puff-style canonical Huffman decode (bit by bit, small tables).        */
static int hdecode(pd_t *p, const int16_t *count, const int16_t *sym)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= (int)bits(p, 1);
        int c = count[len];
        if (code - c < first) return sym[index + (code - first)];
        index += c; first += c; first <<= 1; code <<= 1;
    }
    return -1;
}

static int construct(int16_t *count, int16_t *sym, const uint8_t *len, int n)
{
    int16_t offs[16];
    for (int i = 0; i < 16; i++) count[i] = 0;
    for (int s = 0; s < n; s++) count[len[s]]++;
    if (count[0] == n) return 0;
    int left = 1;
    for (int i = 1; i < 16; i++) { left <<= 1; left -= count[i]; if (left < 0) return -1; }
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (int16_t)(offs[i] + count[i]);
    for (int s = 0; s < n; s++) if (len[s]) sym[offs[len[s]]++] = (int16_t)s;
    return left;
}

static const uint16_t k_lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t  k_lext[29]  = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t k_dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t  k_dext[30]  = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static bool codes(pd_t *p)
{
    for (;;) {
        int sym = hdecode(p, p->lcount, p->lsym);
        if (sym < 0 || p->err) return false;
        if (sym < 256) { out(p, (uint8_t)sym); if (p->done) return true; continue; }
        if (sym == 256) return true;
        sym -= 257;
        if (sym >= 29) return false;
        uint32_t len = k_lbase[sym] + bits(p, k_lext[sym]);
        int ds = hdecode(p, p->dcount, p->dsym);
        if (ds < 0 || ds >= 30) return false;
        uint32_t dist = k_dbase[ds] + bits(p, k_dext[ds]);
        if (dist > p->wpos) return false;
        while (len--) out(p, p->win[(p->wpos - dist) & 0x7FFFu]);
        if (p->done) return true;
    }
}

static bool inflate_png(pd_t *p)
{
    static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    bits(p, 16);                                         /* zlib header     */
    int last;
    do {
        last = (int)bits(p, 1);
        int type = (int)bits(p, 2);
        if (type == 0) {
            p->bitbuf = 0; p->bitcnt = 0;
            uint32_t n = (uint32_t)idat_byte(p); n |= (uint32_t)idat_byte(p) << 8;
            idat_byte(p); idat_byte(p);
            while (n-- && !p->done) {
                int c = idat_byte(p);
                if (c < 0) return false;
                out(p, (uint8_t)c);
            }
        } else if (type == 1) {
            int s = 0;
            for (; s < 144; s++) p->lens[s] = 8;
            for (; s < 256; s++) p->lens[s] = 9;
            for (; s < 280; s++) p->lens[s] = 7;
            for (; s < 288; s++) p->lens[s] = 8;
            construct(p->lcount, p->lsym, p->lens, 288);
            for (s = 0; s < 30; s++) p->lens[s] = 5;
            construct(p->dcount, p->dsym, p->lens, 30);
            if (!codes(p)) return false;
        } else if (type == 2) {
            int nlen = (int)bits(p, 5) + 257, ndist = (int)bits(p, 5) + 1, ncode = (int)bits(p, 4) + 4;
            if (nlen > 286 || ndist > 30) return false;
            memset(p->lens, 0, 19);
            for (int i = 0; i < ncode; i++) p->lens[order[i]] = (uint8_t)bits(p, 3);
            if (construct(p->lcount, p->lsym, p->lens, 19) != 0) return false;
            int i = 0;
            while (i < nlen + ndist) {
                int sym = hdecode(p, p->lcount, p->lsym);
                if (sym < 0) return false;
                if (sym < 16) { p->lens[i++] = (uint8_t)sym; continue; }
                int rep, val = 0;
                if (sym == 16) { if (!i) return false; val = p->lens[i - 1]; rep = 3 + (int)bits(p, 2); }
                else if (sym == 17) rep = 3 + (int)bits(p, 3);
                else rep = 11 + (int)bits(p, 7);
                if (i + rep > nlen + ndist) return false;
                while (rep--) p->lens[i++] = (uint8_t)val;
            }
            int e1 = construct(p->lcount, p->lsym, p->lens, nlen);
            int e2 = construct(p->dcount, p->dsym, p->lens + nlen, ndist);
            if (e1 < 0 || (e1 > 0 && nlen - p->lcount[0] != 1) || e2 < 0) return false;
            if (!codes(p)) return false;
        } else {
            return false;
        }
        if (p->err) return false;
    } while (!last && !p->done);
    return p->done;
}

bool imgdec_png(const imgdec_io_t *io)
{
    src_t *const sp = &s_src;
    memset(sp, 0, sizeof *sp);
    sp->io = io;
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    for (int i = 0; i < 8; i++) if (sget(sp) != sig[i]) return false;

    pd_t *p = io->alloc(sizeof *p);
    if (!p) return false;
    memset(p, 0, sizeof *p);
    p->s = sp;
    bool ok = false, have_hdr = false;
    for (int i = 0; i < 256; i++) p->pal[i] = (uint8_t)i;
    for (;;) {
        uint32_t len = sget_be(sp, 4), type = sget_be(sp, 4);
        if (sp->eof) goto out;
        if (type == 0x49484452u && len == 13) {                   /* IHDR */
            p->w = sget_be(sp, 4); p->h = sget_be(sp, 4);
            p->depth = sget(sp); p->ctype = sget(sp);
            sget(sp); sget(sp); p->interlace = sget(sp);
            sget_be(sp, 4);
            static const uint8_t chans[7] = { 1, 0, 3, 1, 2, 0, 4 };
            if (p->ctype > 6 || !chans[p->ctype] || !p->w || !p->h || p->w > 16384 || p->h > 16384)
                goto out;
            if (p->depth != 1 && p->depth != 2 && p->depth != 4 && p->depth != 8 && p->depth != 16) goto out;
            p->bitspp = chans[p->ctype] * p->depth;
            p->bpp = p->bitspp >= 8 ? p->bitspp / 8 : 1;
            have_hdr = true;
        } else if (type == 0x504C5445u && len <= 768) {           /* PLTE */
            for (uint32_t i = 0; i < len / 3; i++) {
                int r = sget(sp), g = sget(sp), b = sget(sp);
                p->pal[i] = luma(r, g, b);
            }
            for (uint32_t i = len / 3 * 3; i < len; i++) sget(sp);
            sget_be(sp, 4);
        } else if (type == 0x74524E53u && p->ctype == 3 && len <= 256) {  /* tRNS */
            for (uint32_t i = 0; i < len; i++) p->pal[i] = over_white(p->pal[i], sget(sp));
            sget_be(sp, 4);
        } else if (type == 0x49444154u) {                         /* IDAT */
            if (!have_hdr) goto out;
            p->chunk_left = len;
            break;
        } else if (type == 0x49454E44u) {                         /* IEND */
            goto out;
        } else {
            for (uint32_t i = 0; i < len + 4 && !sp->eof; i++) sget(sp);
        }
    }
    {
        uint32_t maxrow = (p->w * (uint32_t)p->bitspp + 7) / 8;
        if (maxrow > 24576u) goto out;
        if (!io->begin(io->u, (int)p->w, (int)p->h)) goto out;
        p->win  = io->alloc(32768);
        p->cur  = io->alloc(maxrow + 8);
        p->prev = io->alloc(maxrow + 8);
        p->gray = io->alloc(p->w);
        if (p->win && p->cur && p->prev && p->gray) {
            memset(p->win, 0, 32768);
            p->pass = 0;
            if (pass_setup(p)) ok = inflate_png(p);
        }
        if (p->gray) io->release(p->gray);
        if (p->prev) io->release(p->prev);
        if (p->cur)  io->release(p->cur);
        if (p->win)  io->release(p->win);
    }
out:
    io->release(p);
    return ok;
}

/* =========================================================================== */
/* JPEG                                                                         */
/* =========================================================================== */

typedef struct {
    int32_t maxcode[17], mincode[17];
    int16_t valptr[17];
    uint8_t val[256];
    bool    ok;
} huff_t;

typedef struct {
    int id, h, v, tq, bw, bh, td, ta, pred;
} comp_t;

typedef struct {
    src_t   *s;
    uint32_t bitbuf;
    int      bits, marker;
    huff_t   dc[4], ac[4];
    uint16_t q[4][64];                   /* natural order                   */
    int      W, H, nc, hmax, vmax, mcux, mcuy, restart, eobrun;
    bool     progressive, have_sof;
    comp_t   c[4];
    /* luminance output */
    int      k, gw, gh, img_w, img_h, rw;
    int16_t *coef;                       /* progressive, k > 1: gw*gh*k*k   */
    uint8_t *rowbuf;                     /* v0*k rows of rw                 */
    float    cosk[8][8];                 /* [x][u] = Cu cos((2x+1)u pi/2k)  */
} jd_t;

static const uint8_t k_zz[64] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
static const float k_cos32[32] = {
    1.0000000f, 0.9807853f, 0.9238795f, 0.8314696f, 0.7071068f, 0.5555702f, 0.3826834f, 0.1950903f,
    0.0000000f, -0.1950903f, -0.3826834f, -0.5555702f, -0.7071068f, -0.8314696f, -0.9238795f, -0.9807853f,
    -1.0000000f, -0.9807853f, -0.9238795f, -0.8314696f, -0.7071068f, -0.5555702f, -0.3826834f, -0.1950903f,
    0.0000000f, 0.1950903f, 0.3826834f, 0.5555702f, 0.7071068f, 0.8314696f, 0.9238795f, 0.9807853f };

static int jbyte(jd_t *j)
{
    if (j->marker) return 0;
    int b = sget(j->s);
    if (b < 0) { j->marker = 0xD9; return 0; }
    if (b != 0xFF) return b;
    int n;
    do n = sget(j->s); while (n == 0xFF);
    if (n == 0) return 0xFF;
    j->marker = n < 0 ? 0xD9 : n;
    return 0;
}

static int getbit(jd_t *j)
{
    if (!j->bits) { j->bitbuf = (uint32_t)jbyte(j); j->bits = 8; }
    j->bits--;
    return (int)((j->bitbuf >> j->bits) & 1u);
}

static int getbits(jd_t *j, int n)
{
    int v = 0;
    while (n-- > 0) v = (v << 1) | getbit(j);
    return v;
}

static int extend(int v, int s) { return (s && v < (1 << (s - 1))) ? v - (1 << s) + 1 : v; }

static int hdec(jd_t *j, const huff_t *h)
{
    if (!h->ok) return -1;
    int code = getbit(j);
    for (int l = 1; l <= 16; l++) {
        if (h->maxcode[l] >= 0 && code <= h->maxcode[l])
            return h->val[(h->valptr[l] + code - h->mincode[l]) & 0xFF];
        code = (code << 1) | getbit(j);
    }
    return -1;
}

/* Next marker outside entropy-coded data (RSTn and stuffed bytes skipped). */
static int next_marker(jd_t *j)
{
    int m = j->marker;
    j->marker = 0;
    j->bits = 0;
    if (m && !(m >= 0xD0 && m <= 0xD7)) return m;
    for (;;) {
        int b = sget(j->s);
        if (b < 0) return -1;
        if (b != 0xFF) continue;
        int n;
        do n = sget(j->s); while (n == 0xFF);
        if (n < 0) return -1;
        if (n == 0 || (n >= 0xD0 && n <= 0xD7)) continue;
        return n;
    }
}

static void do_restart(jd_t *j)
{
    j->bits = 0;
    while (!j->marker) (void)jbyte(j);
    if (j->marker >= 0xD0 && j->marker <= 0xD7) j->marker = 0;
    for (int i = 0; i < j->nc; i++) j->c[i].pred = 0;
    j->eobrun = 0;
}

static void emit_rows(jd_t *j, int y0, int n)
{
    const imgdec_io_t *io = j->s->io;
    for (int r = 0; r < n; r++) {
        int y = y0 + r;
        if (y >= j->img_h) break;
        io->row(io->u, y, 0, 1, j->rowbuf + r * j->rw, j->img_w);
    }
}

/* k x k samples of one luminance block from its dequantised low-frequency
 * coefficients F[v][u] (u, v < k), into the row buffer.                   */
static void put_block(jd_t *j, const float *F, int bx, int vrow)
{
    const int k = j->k;
    float t[8][8];
    for (int v = 0; v < k; v++)
        for (int x = 0; x < k; x++) {
            float a = 0;
            for (int u = 0; u < k; u++) a += F[v * 8 + u] * j->cosk[x][u];
            t[v][x] = a;
        }
    for (int y = 0; y < k; y++) {
        uint8_t *o = j->rowbuf + (vrow * k + y) * j->rw + bx * k;
        for (int x = 0; x < k; x++) {
            float a = 0;
            for (int v = 0; v < k; v++) a += t[v][x] * j->cosk[y][v];
            int p = (int)(a * 0.25f + 128.5f);
            o[x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
        }
    }
}

static void put_zz(jd_t *j, const int16_t *zz, int bx, int vrow)
{
    float F[64];
    const uint16_t *q = j->q[j->c[0].tq];
    for (int i = 0; i < 64; i++) {
        int n = k_zz[i], v = n >> 3, u = n & 7;
        if (v < j->k && u < j->k) F[v * 8 + u] = (float)zz[i] * q[n];
    }
    put_block(j, F, bx, vrow);
}

/* Sequential (baseline) block: all 64 coefficients.                        */
static bool seq_block(jd_t *j, comp_t *c, int16_t *zz)
{
    memset(zz, 0, 64 * sizeof *zz);
    int s = hdec(j, &j->dc[c->td]);
    if (s < 0 || s > 11) return false;
    c->pred += extend(getbits(j, s), s);
    zz[0] = (int16_t)c->pred;
    for (int k = 1; k < 64;) {
        int rs = hdec(j, &j->ac[c->ta]);
        if (rs < 0) return false;
        int r = rs >> 4;
        s = rs & 15;
        if (s) {
            k += r;
            if (k > 63) break;
            zz[k++] = (int16_t)extend(getbits(j, s), s);
        } else {
            if (r != 15) break;
            k += 16;
        }
    }
    return true;
}

static int16_t *coef_at(jd_t *j, int bx, int by) { return j->coef + ((size_t)by * (size_t)j->gw + (size_t)bx) * (size_t)(j->k * j->k); }

static bool scan(jd_t *j, const int *ci, int ns, int Ss, int Se, int Ah, int Al)
{
    const bool luma_in = ci[0] == 0 || (ns > 1 && (ci[1] == 0 || (ns > 2 && ci[2] == 0) || (ns > 3 && ci[3] == 0)));
    static const int8_t k_maxzz[9] = { 0, 0, 4, 0, 24, 0, 0, 0, 63 };
    bool out_rows;                     /* this scan writes luminance rows */
    if (j->progressive) {
        if (Ah || !luma_in) return true;                 /* skipped         */
        if (Ss == 0 && Se != 0) return false;
        if (Ss > 0 && (ns != 1 || !j->coef || Ss > k_maxzz[j->k])) return true;
        out_rows = Ss == 0 && !j->coef;                  /* 1/8: stream DC  */
    } else {
        if (Ss != 0 || Se != 63 || Ah || Al) return false;
        out_rows = luma_in;
    }
    for (int i = 0; i < ns; i++) j->c[ci[i]].pred = 0;
    j->eobrun = 0;
    j->bits = 0;
    const bool inter = ns > 1;
    const int mx_n = inter ? j->mcux : j->c[ci[0]].bw;
    const int my_n = inter ? j->mcuy : j->c[ci[0]].bh;
    const int vrows = inter ? j->c[0].v : 1;
    int16_t zz[64];
    int left = j->restart;
    for (int my = 0; my < my_n; my++) {
        for (int mx = 0; mx < mx_n; mx++) {
            if (j->restart) {
                if (!left) { do_restart(j); left = j->restart; }
                left--;
            }
            for (int i = 0; i < ns; i++) {
                comp_t *c = &j->c[ci[i]];
                const int hn = inter ? c->h : 1, vn = inter ? c->v : 1;
                for (int v = 0; v < vn; v++)
                    for (int h = 0; h < hn; h++) {
                        const int bx = inter ? mx * c->h + h : mx, by = inter ? my * c->v + v : my;
                        const bool L = ci[i] == 0;
                        if (!j->progressive) {
                            if (!seq_block(j, c, zz)) return false;
                            if (L && bx < j->c[0].bw && by < j->c[0].bh) put_zz(j, zz, bx, by - my * vrows);
                        } else if (Ss == 0) {                    /* DC first */
                            int s = hdec(j, &j->dc[c->td]);
                            if (s < 0 || s > 11) return false;
                            c->pred += extend(getbits(j, s), s);
                            if (!L || bx >= j->gw || by >= j->gh) continue;
                            int dc = c->pred * (1 << Al);
                            if (j->coef) coef_at(j, bx, by)[0] = (int16_t)dc;
                            else if (bx < j->c[0].bw) {
                                int p = (dc * (int)j->q[c->tq][0]) / 8 + 128;
                                j->rowbuf[(by - my * vrows) * j->rw + bx] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
                            }
                        } else {                                 /* AC first, luma only */
                            int16_t *cf = coef_at(j, bx, by);
                            if (j->eobrun) { j->eobrun--; continue; }
                            for (int k = Ss; k <= Se; k++) {
                                int rs = hdec(j, &j->ac[c->ta]);
                                if (rs < 0) return false;
                                int r = rs >> 4, s = rs & 15;
                                if (s) {
                                    k += r;
                                    if (k > 63) break;
                                    int n = k_zz[k], vv = n >> 3, uu = n & 7;
                                    if (vv < j->k && uu < j->k)
                                        cf[vv * j->k + uu] = (int16_t)(extend(getbits(j, s), s) * (1 << Al));
                                    else
                                        (void)getbits(j, s);
                                } else if (r == 15) {
                                    k += 15;
                                } else {
                                    j->eobrun = (1 << r) - 1;
                                    if (r) j->eobrun += getbits(j, r);
                                    break;
                                }
                            }
                        }
                    }
            }
            work(j->s, 16u * (uint32_t)ns);
        }
        if (out_rows) emit_rows(j, my * vrows * j->k, vrows * j->k);
    }
    return true;
}

static bool parse_sof(jd_t *j, bool progressive)
{
    sget_be(j->s, 2);
    if (sget(j->s) != 8) return false;
    j->H = (int)sget_be(j->s, 2);
    j->W = (int)sget_be(j->s, 2);
    j->nc = sget(j->s);
    if (j->nc < 1 || j->nc > 4 || !j->W || !j->H) return false;
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->nc; i++) {
        comp_t *c = &j->c[i];
        c->id = sget(j->s);
        int hv = sget(j->s);
        c->h = hv >> 4; c->v = hv & 15; c->tq = sget(j->s) & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) return false;
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    j->mcux = (j->W + 8 * j->hmax - 1) / (8 * j->hmax);
    j->mcuy = (j->H + 8 * j->vmax - 1) / (8 * j->vmax);
    for (int i = 0; i < j->nc; i++) {
        comp_t *c = &j->c[i];
        int cw = (j->W * c->h + j->hmax - 1) / j->hmax, ch = (j->H * c->v + j->vmax - 1) / j->vmax;
        c->bw = (cw + 7) / 8; c->bh = (ch + 7) / 8;
    }
    j->progressive = progressive;
    const imgdec_io_t *io = j->s->io;
    const comp_t *L = &j->c[0];
    int cw = (j->W * L->h + j->hmax - 1) / j->hmax, ch = (j->H * L->v + j->vmax - 1) / j->vmax;
    j->gw = j->mcux * L->h;
    j->gh = j->mcuy * L->v;
    int k = 8;
    while (k > 1 && (cw * (k / 2) + 7) / 8 >= io->target && (ch * (k / 2) + 7) / 8 >= io->target) k /= 2;
    if (progressive)
        while (k > 1 && (size_t)j->gw * (size_t)j->gh * (size_t)(k * k) * 2u > io->budget) k /= 2;
    j->k = k;
    j->img_w = (cw * k + 7) / 8;
    j->img_h = (ch * k + 7) / 8;
    j->rw = j->gw * k;
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            j->cosk[x][u] = u >= k || x >= k ? 0.0f :
                k_cos32[((2 * x + 1) * u * (8 / k)) & 31] * (u ? 1.0f : 0.70710678f);
    j->rowbuf = io->alloc((size_t)j->rw * (size_t)(L->v * k));
    if (!j->rowbuf) return false;
    if (progressive && k > 1) {
        size_t n = (size_t)j->gw * (size_t)j->gh * (size_t)(k * k);
        j->coef = io->alloc(n * 2u);
        if (!j->coef) return false;
        memset(j->coef, 0, n * 2u);
    }
    j->have_sof = true;
    return io->begin(io->u, j->img_w, j->img_h);
}

static bool parse_dht(jd_t *j)
{
    int len = (int)sget_be(j->s, 2) - 2;
    while (len > 17) {
        int tc = sget(j->s);
        uint8_t cnt[17];
        int total = 0;
        for (int l = 1; l <= 16; l++) { cnt[l] = (uint8_t)sget(j->s); total += cnt[l]; }
        if (total > 256 || (tc & 0x0F) > 3) return false;
        huff_t *h = (tc >> 4) ? &j->ac[tc & 3] : &j->dc[tc & 3];
        for (int i = 0; i < total; i++) h->val[i] = (uint8_t)sget(j->s);
        int code = 0, kk = 0;
        for (int l = 1; l <= 16; l++) {
            h->valptr[l] = (int16_t)kk;
            h->mincode[l] = code;
            code += cnt[l]; kk += cnt[l];
            h->maxcode[l] = cnt[l] ? code - 1 : -1;
            code <<= 1;
        }
        h->ok = true;
        len -= 17 + total;
    }
    return len == 0;
}

static bool parse_dqt(jd_t *j)
{
    int len = (int)sget_be(j->s, 2) - 2;
    while (len >= 65) {
        int pt = sget(j->s), p16 = pt >> 4;
        for (int i = 0; i < 64; i++) j->q[pt & 3][k_zz[i]] = (uint16_t)sget_be(j->s, p16 ? 2 : 1);
        len -= 65 + (p16 ? 64 : 0);
    }
    return len == 0;
}

/* Progressive, 1/2..full scale: the stored coefficients, block row by row. */
static void finish_coef(jd_t *j)
{
    const int k = j->k;
    const uint16_t *q = j->q[j->c[0].tq];
    float F[64];
    for (int by = 0; by < j->c[0].bh; by++) {
        for (int bx = 0; bx < j->c[0].bw; bx++) {
            const int16_t *cf = coef_at(j, bx, by);
            for (int v = 0; v < k; v++) for (int u = 0; u < k; u++)
                F[v * 8 + u] = (float)cf[v * k + u] * q[v * 8 + u];
            put_block(j, F, bx, 0);
        }
        emit_rows(j, by * k, k);
        work(j->s, (uint32_t)j->c[0].bw);
    }
}

bool imgdec_jpeg(const imgdec_io_t *io)
{
    src_t *const sp = &s_src;
    memset(sp, 0, sizeof *sp);
    sp->io = io;
    if (sget(sp) != 0xFF || sget(sp) != 0xD8) return false;
    jd_t *j = io->alloc(sizeof *j);
    if (!j) return false;
    memset(j, 0, sizeof *j);
    j->s = sp;
    bool ok = false;
    int m = next_marker(j);
    while (m > 0) {
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (j->have_sof || !parse_sof(j, m == 0xC2)) break;
        } else if ((m >= 0xC3 && m <= 0xCF) && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            break;                                       /* lossless/arith  */
        } else if (m == 0xC4) {
            if (!parse_dht(j)) break;
        } else if (m == 0xDB) {
            if (!parse_dqt(j)) break;
        } else if (m == 0xDD) {
            sget_be(sp, 2);
            j->restart = (int)sget_be(sp, 2);
        } else if (m == 0xDA) {
            if (!j->have_sof) break;
            sget_be(sp, 2);
            int ns = sget(sp), ci[4];
            if (ns < 1 || ns > 4) break;
            bool bad = false;
            for (int i = 0; i < ns; i++) {
                int id = sget(sp), t = sget(sp);
                ci[i] = -1;
                for (int c = 0; c < j->nc; c++) if (j->c[c].id == id) ci[i] = c;
                if (ci[i] < 0) bad = true; else { j->c[ci[i]].td = (t >> 4) & 3; j->c[ci[i]].ta = t & 3; }
            }
            int Ss = sget(sp), Se = sget(sp), A = sget(sp);
            if (bad || !scan(j, ci, ns, Ss, Se, A >> 4, A & 15)) break;
            m = next_marker(j);
            continue;
        } else if (m == 0xD9) {
            if (j->have_sof) {
                if (j->coef) finish_coef(j);
                ok = true;
            }
            break;
        } else if (m != 0xD8 && m != 0x01) {
            uint32_t len = sget_be(sp, 2);
            for (uint32_t i = 2; i < len && !sp->eof; i++) sget(sp);
        }
        m = next_marker(j);
    }
    if (j->coef) io->release(j->coef);
    if (j->rowbuf) io->release(j->rowbuf);
    io->release(j);
    return ok;
}
