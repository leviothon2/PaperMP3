/**
 * @file    mp4idx.c
 * @brief   M4A/MP4 audio-track index read from the card (see mp4idx.h).
 */
#include "mp4idx.h"
#include <string.h>

static bool rd(mp4idx_t *x, uint64_t off, void *buf, uint32_t n)
{
    UINT br;
    if (f_lseek(&x->f, (FSIZE_t)off) != FR_OK) return false;
    return f_read(&x->f, buf, n, &br) == FR_OK && br == n;
}

static uint32_t be32(const uint8_t *p)
{ return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

/* Find child box `type` in [start, end). pay/pend = payload range.       */
static bool find(mp4idx_t *x, uint64_t start, uint64_t end, const char *type,
                 uint64_t *pay, uint64_t *pend)
{
    uint64_t pos = start;
    while (pos + 8 <= end) {
        uint8_t h[16];
        if (!rd(x, pos, h, 8)) return false;
        uint64_t size = be32(h), hdr = 8;
        if (size == 1) {
            if (!rd(x, pos + 8, h + 8, 8)) return false;
            size = ((uint64_t)be32(h + 8) << 32) | be32(h + 12);
            hdr = 16;
        } else if (size == 0) {
            size = end - pos;
        }
        if (size < hdr || pos + size > end) return false;
        if (!memcmp(h + 4, type, 4)) { *pay = pos + hdr; *pend = pos + size; return true; }
        pos += size;
    }
    return false;
}

static uint32_t rd32(mp4idx_t *x, uint64_t off, bool *ok)
{
    uint8_t b[4];
    if (!rd(x, off, b, 4)) { *ok = false; return 0; }
    return be32(b);
}

/* MPEG-4 descriptor length: 1-4 bytes, 7 bits each.                      */
static bool desc_len(mp4idx_t *x, uint64_t *p, uint64_t end, uint32_t *len)
{
    uint32_t v = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        uint8_t c;
        if (!rd(x, (*p)++, &c, 1)) return false;
        v = (v << 7) | (c & 0x7Fu);
        if (!(c & 0x80u)) { *len = v; return true; }
    }
    return false;
}

static mp4_err_t parse_esds(mp4idx_t *x, uint64_t p, uint64_t end)
{
    p += 4;                                        /* version + flags   */
    uint8_t tag;
    uint32_t len;
    if (!rd(x, p++, &tag, 1) || tag != 0x03 || !desc_len(x, &p, end, &len))
        return MP4_ERR_CODEC;
    uint8_t es[3];
    if (!rd(x, p, es, 3)) return MP4_ERR_IO;
    p += 3;                                        /* ES_ID + flags     */
    if (es[2] & 0x80) p += 2;                      /* dependsOn_ES_ID   */
    if (es[2] & 0x40) { uint8_t ul; if (!rd(x, p, &ul, 1)) return MP4_ERR_IO; p += 1u + ul; }
    if (es[2] & 0x20) p += 2;                      /* OCR_ES_Id         */
    if (!rd(x, p++, &tag, 1) || tag != 0x04 || !desc_len(x, &p, end, &len))
        return MP4_ERR_CODEC;
    uint8_t oti;
    if (!rd(x, p, &oti, 1)) return MP4_ERR_IO;
    /* 0x40 MPEG-4 audio; 0x66-0x68 MPEG-2 AAC profiles                    */
    if (oti != 0x40 && (oti < 0x66 || oti > 0x68)) return MP4_ERR_CODEC;
    p += 13;                                       /* DecoderConfig body*/
    if (!rd(x, p++, &tag, 1) || tag != 0x05 || !desc_len(x, &p, end, &len))
        return MP4_ERR_CODEC;
    if (len < 2) return MP4_ERR_CODEC;
    x->dsi_len = (uint8_t)(len > MP4IDX_DSI_MAX ? MP4IDX_DSI_MAX : len);
    if (!rd(x, p, x->dsi, x->dsi_len)) return MP4_ERR_IO;
    x->aot = x->dsi[0] >> 3;
    unsigned chc = (x->dsi[1] >> 3) & 0x0Fu;
    if (chc > 2) return MP4_ERR_CHANNELS;
    if (chc) x->channels = (uint8_t)chc;
    if (oti != 0x40) x->aot = 2;                   /* MPEG-2 AAC LC/Main */
    if (x->aot != 2 && x->aot != 5 && x->aot != 29 && x->aot != 1 && x->aot != 4)
        return MP4_ERR_CODEC;
    return MP4_OK;
}

static mp4_err_t parse_stsd(mp4idx_t *x, uint64_t p, uint64_t end)
{
    uint8_t e[36];
    if (!rd(x, p + 8, e, sizeof e)) return MP4_ERR_IO;   /* first entry  */
    uint64_t es = p + 8, ee = es + be32(e);
    if (ee > end || be32(e) < 36) return MP4_ERR_TABLES;
    if (!memcmp(e + 4, "alac", 4)) return MP4_ERR_ALAC;
    if (!memcmp(e + 4, "enca", 4) || !memcmp(e + 4, "drms", 4)) return MP4_ERR_ENCRYPTED;
    if (memcmp(e + 4, "mp4a", 4)) return MP4_ERR_CODEC;
    uint16_t qtver = be16(e + 16);
    x->channels   = (uint8_t)be16(e + 24);
    x->samplerate = be32(e + 32) >> 16;
    if (x->channels > 2 && qtver < 2) return MP4_ERR_CHANNELS;
    uint64_t kids = es + 36 + (qtver == 1 ? 16u : qtver == 2 ? 36u : 0u);
    uint64_t a, b;
    if (find(x, kids, ee, "esds", &a, &b)) return parse_esds(x, a, b);
    uint64_t w0, w1;                               /* QuickTime 'wave'  */
    if (find(x, kids, ee, "wave", &w0, &w1) && find(x, w0, w1, "esds", &a, &b))
        return parse_esds(x, a, b);
    return MP4_ERR_CODEC;
}

static mp4_err_t parse_trak(mp4idx_t *x, uint64_t t0, uint64_t t1)
{
    uint64_t m0, m1, a, b, s0, s1;
    bool ok = true;
    if (!find(x, t0, t1, "mdia", &m0, &m1)) return MP4_ERR_NO_AUDIO;
    if (!find(x, m0, m1, "hdlr", &a, &b)) return MP4_ERR_NO_AUDIO;
    uint8_t h[12];
    if (!rd(x, a, h, 12)) return MP4_ERR_IO;
    if (memcmp(h + 8, "soun", 4)) return MP4_ERR_NO_AUDIO;
    if (find(x, m0, m1, "mdhd", &a, &b)) {
        uint8_t d[32];
        if (!rd(x, a, d, 32)) return MP4_ERR_IO;
        if (d[0] == 1) {
            x->timescale = be32(d + 20);
            x->duration = ((uint64_t)be32(d + 24) << 32) | be32(d + 28);
        } else {
            x->timescale = be32(d + 12);
            x->duration = be32(d + 16);
        }
    }
    uint64_t n0, n1;
    if (!find(x, m0, m1, "minf", &n0, &n1) || !find(x, n0, n1, "stbl", &s0, &s1))
        return MP4_ERR_TABLES;
    if (!find(x, s0, s1, "stsd", &a, &b)) return MP4_ERR_TABLES;
    mp4_err_t e = parse_stsd(x, a, b);
    if (e != MP4_OK) return e;
    /* stsz: version/flags, sample_size, sample_count, entries            */
    if (!find(x, s0, s1, "stsz", &a, &b)) return MP4_ERR_TABLES;
    x->stsz_const = rd32(x, a + 4, &ok);
    x->n_samples  = rd32(x, a + 8, &ok);
    x->stsz_off   = a + 12;
    if (!x->stsz_const && x->stsz_off + 4ull * x->n_samples > b) return MP4_ERR_TABLES;
    if (find(x, s0, s1, "stco", &a, &b))      { x->co64 = false; }
    else if (find(x, s0, s1, "co64", &a, &b)) { x->co64 = true; }
    else return MP4_ERR_TABLES;
    x->n_chunks = rd32(x, a + 4, &ok);
    x->stco_off = a + 8;
    if (x->stco_off + (x->co64 ? 8ull : 4ull) * x->n_chunks > b) return MP4_ERR_TABLES;
    if (!find(x, s0, s1, "stsc", &a, &b)) return MP4_ERR_TABLES;
    x->n_stsc   = rd32(x, a + 4, &ok);
    x->stsc_off = a + 8;
    if (x->stsc_off + 12ull * x->n_stsc > b) return MP4_ERR_TABLES;
    if (find(x, s0, s1, "stts", &a, &b)) {
        x->n_stts   = rd32(x, a + 4, &ok);
        x->stts_off = a + 8;
        if (x->stts_off + 8ull * x->n_stts > b) x->n_stts = 0;
    }
    if (!ok) return MP4_ERR_IO;
    if (!x->n_samples || !x->n_chunks || !x->n_stsc) return MP4_ERR_FRAGMENTED;
    return MP4_OK;
}

mp4_err_t mp4idx_open(mp4idx_t *x, const char *path)
{
    memset(x, 0, sizeof *x);
    if (f_open(&x->f, path, FA_READ) != FR_OK) return MP4_ERR_IO;
    x->open = true;
    uint64_t fsize = f_size(&x->f), m0, m1, t0, t1, a, b;
    if (!find(x, 0, fsize, "moov", &m0, &m1)) {
        mp4idx_close(x);
        return find(x, 0, fsize, "moof", &a, &b) ? MP4_ERR_FRAGMENTED : MP4_ERR_IO;
    }
    if (find(x, m0, m1, "mvex", &a, &b)) { mp4idx_close(x); return MP4_ERR_FRAGMENTED; }
    mp4_err_t e = MP4_ERR_NO_AUDIO;
    uint64_t pos = m0;
    uint8_t no = 0;
    while (find(x, pos, m1, "trak", &t0, &t1)) {
        mp4_err_t r = parse_trak(x, t0, t1);
        if (r == MP4_OK) { e = MP4_OK; x->trak_no = no; break; }
        no++;
        if (r != MP4_ERR_NO_AUDIO) { e = r; break; }  /* audio, but bad  */
        pos = t1;
    }
    if (e != MP4_OK || !mp4idx_seek(x, 0)) {
        mp4idx_close(x);
        return e != MP4_OK ? e : MP4_ERR_TABLES;
    }
    return MP4_OK;
}

void mp4idx_close(mp4idx_t *x)
{
    if (x->open) f_close(&x->f);
    x->open = false;
}

/* ---- table access through the caches ----------------------------------- */

static bool size_of(mp4idx_t *x, uint32_t i, uint32_t *out)
{
    if (x->stsz_const) { *out = x->stsz_const; return true; }
    if (i < x->sz_base || i >= x->sz_base + x->sz_n) {
        uint32_t n = x->n_samples - i;
        if (n > MP4IDX_SZ_CACHE) n = MP4IDX_SZ_CACHE;
        if (!rd(x, x->stsz_off + 4ull * i, x->sz, n * 4u)) return false;
        for (uint32_t k = 0; k < n; k++) x->sz[k] = be32((const uint8_t *)&x->sz[k]);
        x->sz_base = i;
        x->sz_n = n;
    }
    *out = x->sz[i - x->sz_base];
    return true;
}

static bool chunk_off(mp4idx_t *x, uint32_t c, uint64_t *out)
{
    if (c >= x->n_chunks) return false;
    if (c < x->co_base || c >= x->co_base + x->co_n) {
        uint32_t n = x->n_chunks - c, w = x->co64 ? 8u : 4u;
        if (n > MP4IDX_CO_CACHE) n = MP4IDX_CO_CACHE;
        uint8_t *raw = (uint8_t *)x->co;           /* read raw, widen in  */
        if (!rd(x, x->stco_off + (uint64_t)w * c, raw, n * w)) return false;
        for (uint32_t k = n; k-- > 0;) {           /* place, from the end */
            uint64_t v = x->co64 ? ((uint64_t)be32(raw + 8 * k) << 32) | be32(raw + 8 * k + 4)
                                 : be32(raw + 4 * k);
            x->co[k] = v;
        }
        x->co_base = c;
        x->co_n = n;
    }
    *out = x->co[c - x->co_base];
    return true;
}

static bool stsc_at(mp4idx_t *x, uint32_t i, uint32_t *first0, uint32_t *spc)
{
    uint8_t e[12];
    if (!rd(x, x->stsc_off + 12ull * i, e, 12)) return false;
    uint32_t f = be32(e);
    *first0 = f ? f - 1u : 0u;
    *spc = be32(e + 4);
    return true;
}

/* Load stsc run i into the iterator (spc, next_first).                    */
static bool run_load(mp4idx_t *x, uint32_t i)
{
    uint32_t first, spc, nf = x->n_chunks, dummy;
    if (!stsc_at(x, i, &first, &spc)) return false;
    if (i + 1u < x->n_stsc && !stsc_at(x, i + 1u, &nf, &dummy)) return false;
    x->stsc_i = i;
    x->spc = spc ? spc : 1u;
    x->next_first = nf;
    return true;
}

bool mp4idx_seek(mp4idx_t *x, uint32_t s)
{
    if (s >= x->n_samples) { x->cur = x->n_samples; return true; }
    uint32_t acc = 0;
    for (uint32_t i = 0; i < x->n_stsc; i++) {
        if (!run_load(x, i)) return false;
        uint32_t first, spc;
        if (!stsc_at(x, i, &first, &spc)) return false;
        uint64_t run = (uint64_t)(x->next_first > first ? x->next_first - first : 0) * x->spc;
        if (s < acc + run || i + 1u == x->n_stsc) {
            uint32_t k = s - acc;
            x->chunk = first + k / x->spc;
            x->in_chunk = k % x->spc;
            x->cur = s;
            uint64_t base;
            if (!chunk_off(x, x->chunk, &base)) return false;
            for (uint32_t j = s - x->in_chunk; j < s; j++) {
                uint32_t sz;
                if (!size_of(x, j, &sz)) return false;
                base += sz;
            }
            x->pos = base;
            return true;
        }
        acc += (uint32_t)run;
    }
    return false;
}

bool mp4idx_next(mp4idx_t *x, uint64_t *off, uint32_t *size)
{
    if (x->cur >= x->n_samples) return false;
    uint32_t sz;
    if (!size_of(x, x->cur, &sz)) return false;
    *off = x->pos;
    *size = sz;
    x->cur++;
    x->pos += sz;
    if (++x->in_chunk >= x->spc && x->cur < x->n_samples) {
        x->in_chunk = 0;
        x->chunk++;
        if (x->chunk >= x->next_first && x->stsc_i + 1u < x->n_stsc &&
            !run_load(x, x->stsc_i + 1u)) return false;
        if (!chunk_off(x, x->chunk, &x->pos)) return false;
    }
    return true;
}

/* ---- timestamps (stts) --------------------------------------------------- */

uint32_t mp4idx_sample_at(mp4idx_t *x, uint64_t t)
{
    uint64_t at = 0;
    uint32_t as = 0;
    for (uint32_t i = 0; i < x->n_stts; i++) {
        uint8_t e[8];
        if (!rd(x, x->stts_off + 8ull * i, e, 8)) break;
        uint32_t cnt = be32(e), d = be32(e + 4);
        if (d && t < at + (uint64_t)cnt * d) return as + (uint32_t)((t - at) / d);
        at += (uint64_t)cnt * d;
        as += cnt;
    }
    if (!x->n_stts) return (uint32_t)(t / 1024u);  /* AAC default         */
    return x->n_samples;
}

uint64_t mp4idx_time_of(mp4idx_t *x, uint32_t s)
{
    uint64_t at = 0;
    uint32_t as = 0;
    for (uint32_t i = 0; i < x->n_stts; i++) {
        uint8_t e[8];
        if (!rd(x, x->stts_off + 8ull * i, e, 8)) break;
        uint32_t cnt = be32(e), d = be32(e + 4);
        if (s < as + cnt) return at + (uint64_t)(s - as) * d;
        at += (uint64_t)cnt * d;
        as += cnt;
    }
    return x->n_stts ? at : (uint64_t)s * 1024u;
}

const char *mp4idx_err_text(mp4_err_t e)
{
    switch (e) {
    case MP4_OK:             return "OK";
    case MP4_ERR_NO_AUDIO:   return "No audio track";
    case MP4_ERR_FRAGMENTED: return "Fragmented M4A";
    case MP4_ERR_ALAC:       return "Apple Lossless";
    case MP4_ERR_ENCRYPTED:  return "Encrypted (DRM)";
    case MP4_ERR_CODEC:      return "Not AAC";
    case MP4_ERR_CHANNELS:   return "Over 2 channels";
    case MP4_ERR_TABLES:     return "Damaged M4A";
    default:                 return "Unreadable file";
    }
}
