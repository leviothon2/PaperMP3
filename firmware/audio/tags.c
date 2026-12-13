/**
 * @file    tags.c
 * @brief   Compact tag parsers (ID3v2, FLAC, MP4 ilst, OpusTags) and JPEG
 *          the location of embedded JPEG album art.
 */
#include "tags.h"
#include "decoder.h"
#include "ff.h"

#include <string.h>
#include <stdlib.h>

static FIL s_f;
static void (*s_idle_hook)(void);

void tags_set_idle_hook(void (*hook)(void)) { s_idle_hook = hook; }

/* ---- helpers ---------------------------------------------------------- */

static bool rd_at(uint64_t off, void *buf, uint32_t n)
{
    UINT br;
    if (f_lseek(&s_f, (FSIZE_t)off) != FR_OK) return false;
    bool ok = f_read(&s_f, buf, n, &br) == FR_OK && br == n;
    /* Between two FatFs calls: safe to let the player refill its ring.  */
    if (s_idle_hook) s_idle_hook();
    return ok;
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0]|(p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24); }
static uint32_t syncsafe(const uint8_t *p) { return ((uint32_t)(p[0]&0x7F)<<21)|((p[1]&0x7F)<<14)|((p[2]&0x7F)<<7)|(p[3]&0x7F); }

/* 3.0.0: copy text into out[] as UTF-8 (2.x reduced it to ASCII, every
 * other character becoming '?'). enc is the ID3 encoding byte: 0 Latin-1,
 * 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8 (Vorbis / MP4 / Opus are UTF-8).
 * Never cuts a character in half; control characters are dropped. The
 * screen draws non-ASCII characters from the glyph file the library
 * update makes (app/textx.c).                                          */
static uint32_t put_cp(char *out, uint32_t o, uint32_t cp)
{
    if (cp < 0x20 || (cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF) return o;
    uint8_t b[4];
    uint32_t n;
    if (cp < 0x80)         { b[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800)   { b[0] = (uint8_t)(0xC0 | (cp >> 6)); b[1] = (uint8_t)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) { b[0] = (uint8_t)(0xE0 | (cp >> 12)); b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
                             b[2] = (uint8_t)(0x80 | (cp & 0x3F)); n = 3; }
    else                   { b[0] = (uint8_t)(0xF0 | (cp >> 18)); b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
                             b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (uint8_t)(0x80 | (cp & 0x3F)); n = 4; }
    if (o + n > TAG_STR_MAX - 1) return o;
    memcpy(out + o, b, n);
    return o + n;
}

static void put_text(char *out, const uint8_t *src, uint32_t len, uint8_t enc)
{
    uint32_t o = 0, i = 0;
    if (enc == 1 || enc == 2) {                 /* UTF-16 (with/out BOM)  */
        bool le = (enc == 1);
        if (len >= 2 && src[0] == 0xFF && src[1] == 0xFE) { i = 2; le = true; }
        else if (len >= 2 && src[0] == 0xFE && src[1] == 0xFF) { i = 2; le = false; }
        while (i + 1 < len && o < TAG_STR_MAX - 1) {
            uint32_t c = le ? (uint32_t)(src[i] | (src[i+1] << 8)) : (uint32_t)((src[i] << 8) | src[i+1]);
            i += 2;
            if (!c) break;
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < len) {           /* pair   */
                uint32_t d = le ? (uint32_t)(src[i] | (src[i+1] << 8)) : (uint32_t)((src[i] << 8) | src[i+1]);
                if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
            }
            uint32_t n = put_cp(out, o, c);
            if (n == o && c >= 0x20 && !(c >= 0xD800 && c < 0xE000)) break;   /* full */
            o = n;
        }
    } else if (enc == 0) {                      /* ISO-8859-1             */
        for (; i < len && src[i]; i++) {
            uint32_t n = put_cp(out, o, src[i]);
            if (n == o && src[i] >= 0x20) break;
            o = n;
        }
    } else {                                    /* UTF-8                  */
        while (i < len && src[i]) {
            uint8_t c = src[i];
            uint32_t cp, n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
                             (c & 0xF8) == 0xF0 ? 4 : 0;
            if (!n || i + n > len) { i++; continue; }                 /* bad    */
            cp = n == 1 ? c : n == 2 ? (c & 0x1Fu) : n == 3 ? (c & 0x0Fu) : (c & 0x07u);
            bool ok = true;
            for (uint32_t k = 1; k < n; k++) {
                if ((src[i + k] & 0xC0) != 0x80) { ok = false; break; }
                cp = (cp << 6) | (src[i + k] & 0x3Fu);
            }
            i += ok ? n : 1;
            if (!ok) continue;
            uint32_t m = put_cp(out, o, cp);
            if (m == o && cp >= 0x20) break;                           /* full   */
            o = m;
        }
    }
    out[o] = '\0';
}

/* Leading decimal number of a "3/12"-style field.                        */
static uint16_t lead_num(const char *s)
{
    uint32_t v = 0;
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9' && v < 10000) v = v * 10 + (uint32_t)(*s++ - '0');
    return (uint16_t)v;
}

/* ---- embedded album art: located here, decoded by app/artcache.c ----------- */

/* 2.9.0: playback no longer decodes art (that was the ~3 s on a skip);
 * tags_read() only records where the JPEG is, for the library's art pass. */
static bool art_at(tags_art_t *art, uint64_t off, uint64_t end)
{
    if (end <= off || end > 0xFFFFFFFFu) return false;
    art->off = (uint32_t)off;
    art->len = (uint32_t)(end - off);
    return true;
}

/* Case-sensitive substring test (newlib-nano has no memmem).             */
static bool has_sub(const uint8_t *buf, uint32_t n, const char *needle)
{
    uint32_t k = (uint32_t)strlen(needle);
    for (uint32_t i = 0; i + k <= n; i++)
        if (!memcmp(buf + i, needle, k)) return true;
    return false;
}

/* ---- ID3v2 -------------------------------------------------------------- */

static bool parse_id3v2(track_tags_t *t, tags_art_t *art)
{
    uint8_t h[10];
    if (!rd_at(0, h, 10) || memcmp(h, "ID3", 3)) return false;
    uint8_t ver = h[3];
    uint32_t size = syncsafe(h + 6);
    uint64_t pos = 10, end = 10 + size;

    while (pos + 10 < end) {
        uint8_t fh[10];
        if (!rd_at(pos, fh, 10)) break;
        if (!fh[0]) break;                       /* padding               */
        uint32_t flen = (ver >= 4) ? syncsafe(fh + 4) : be32(fh + 4);
        if (!flen || pos + 10 + flen > end) break;

        char *dst = NULL;
        char num[16];
        int  numf = 0;                           /* 1 track, 2 disc       */
        if (!memcmp(fh, "TIT2", 4)) dst = t->title;
        if (!memcmp(fh, "TPE1", 4)) dst = t->artist;
        if (!memcmp(fh, "TALB", 4)) dst = t->album;
        if (!memcmp(fh, "TPE2", 4)) dst = t->albumartist;
        if (!memcmp(fh, "TRCK", 4)) { dst = num; numf = 1; }
        if (!memcmp(fh, "TPOS", 4)) { dst = num; numf = 2; }

        if (dst) {
            uint8_t buf[TAG_STR_MAX * 2 + 4];
            uint32_t n = flen < sizeof buf ? flen : sizeof buf;
            if (numf && n > 30) n = 30;
            char tmp[TAG_STR_MAX];
            if (rd_at(pos + 10, buf, n) && n > 1)
                put_text(numf ? tmp : dst, buf + 1, n - 1, buf[0]);
            else
                tmp[0] = '\0';
            if (numf == 1) t->track = lead_num(tmp);
            if (numf == 2) t->disc  = (uint8_t)lead_num(tmp);
        } else if (!memcmp(fh, "APIC", 4) && art && !t->has_art) {
            /* enc(1) mime\0 type(1) desc\0 data                          */
            uint8_t buf[96];
            uint32_t n = flen < sizeof buf ? flen : sizeof buf;
            if (rd_at(pos + 10, buf, n)) {
                uint32_t i = 1;
                bool jpeg = false;
                while (i < n && buf[i]) i++;     /* mime                  */
                jpeg = has_sub(buf + 1, i - 1, "jpeg") ||
                       has_sub(buf + 1, i - 1, "jpg") ||
                       has_sub(buf + 1, i - 1, "png");    /* 2.9.1 */
                i++;                             /* skip NUL              */
                i++;                             /* picture type          */
                while (i < n && buf[i]) i++;     /* description           */
                i++;
                if (jpeg && i < flen &&
                    art_at(art, pos + 10 + i, pos + 10 + flen))
                    t->has_art = true;
            }
        }
        pos += 10 + flen;
    }
    return true;
}

/* ---- FLAC ---------------------------------------------------------------- */

static void vorbis_kv(track_tags_t *t, const uint8_t *kv, uint32_t len)
{
    if (len > 7 && !strncasecmp((const char *)kv, "TITLE=", 6))
        put_text(t->title, kv + 6, len - 6, 3);
    else if (len > 8 && !strncasecmp((const char *)kv, "ARTIST=", 7))
        put_text(t->artist, kv + 7, len - 7, 3);
    else if (len > 7 && !strncasecmp((const char *)kv, "ALBUM=", 6))
        put_text(t->album, kv + 6, len - 6, 3);
    else if (len > 12 && !strncasecmp((const char *)kv, "ALBUMARTIST=", 12))
        put_text(t->albumartist, kv + 12, len - 12, 3);
    else if (len > 13 && !strncasecmp((const char *)kv, "ALBUM ARTIST=", 13))
        put_text(t->albumartist, kv + 13, len - 13, 3);
    else if (len > 12 && !strncasecmp((const char *)kv, "TRACKNUMBER=", 12)) {
        char tmp[TAG_STR_MAX];
        put_text(tmp, kv + 12, len - 12 > 20 ? 20 : len - 12, 3);
        t->track = lead_num(tmp);
    } else if (len > 11 && !strncasecmp((const char *)kv, "DISCNUMBER=", 11)) {
        char tmp[TAG_STR_MAX];
        put_text(tmp, kv + 11, len - 11 > 20 ? 20 : len - 11, 3);
        t->disc = (uint8_t)lead_num(tmp);
    }
}

static bool parse_flac(track_tags_t *t, tags_art_t *art)
{
    uint8_t h[4];
    if (!rd_at(0, h, 4) || memcmp(h, "fLaC", 4)) return false;
    uint64_t pos = 4;
    for (;;) {
        uint8_t bh[4];
        if (!rd_at(pos, bh, 4)) return false;
        bool last = bh[0] & 0x80;
        uint8_t type = bh[0] & 0x7F;
        uint32_t len = ((uint32_t)bh[1] << 16) | (bh[2] << 8) | bh[3];
        pos += 4;

        if (type == 4) {                          /* VORBIS_COMMENT        */
            uint8_t b[4];
            uint64_t p = pos;
            if (!rd_at(p, b, 4)) return false;
            p += 4 + le32(b);                     /* skip vendor           */
            if (!rd_at(p, b, 4)) return false;
            uint32_t count = le32(b);
            p += 4;
            for (uint32_t i = 0; i < count; i++) {
                if (!rd_at(p, b, 4)) return false;
                uint32_t kl = le32(b);
                p += 4;
                uint8_t kv[TAG_STR_MAX * 2];
                uint32_t n = kl < sizeof kv ? kl : sizeof kv;
                if (rd_at(p, kv, n)) vorbis_kv(t, kv, n);
                p += kl;
            }
        } else if (type == 6 && art && !t->has_art) {  /* PICTURE          */
            uint8_t b[8];
            uint64_t p = pos;
            if (!rd_at(p, b, 8)) return false;
            uint32_t mlen = be32(b + 4);
            p += 8;
            char mime[32] = { 0 };
            if (mlen < sizeof mime && rd_at(p, mime, mlen)) { }
            p += mlen;
            if (!rd_at(p, b, 4)) return false;
            uint32_t dlen = be32(b);              /* description           */
            p += 4 + dlen + 16;                   /* +w/h/depth/colors     */
            if (!rd_at(p, b, 4)) return false;
            uint32_t plen = be32(b);
            p += 4;
            if (strstr(mime, "jpeg") || strstr(mime, "jpg") || strstr(mime, "png"))
                if (art_at(art, p, p + plen)) t->has_art = true;
        }
        pos += len;
        if (last) break;
    }
    return true;
}

/* ---- MP4 ilst -------------------------------------------------------------- */

static bool parse_mp4(track_tags_t *t, tags_art_t *art)
{
    /* Walk moov.udta.meta.ilst; boxes are (be32 size)(4cc).              */
    uint64_t pos = 0, fsize = f_size(&s_f);
    uint64_t stack_end[8] = { fsize };
    int depth = 0;
    static const char *path[] = { "moov", "udta", "meta", "ilst" };

    while (pos + 8 <= stack_end[depth]) {
        uint8_t bh[8];
        if (!rd_at(pos, bh, 8)) break;
        uint64_t size = be32(bh);
        if (size < 8) break;

        if (depth < 4 && !memcmp(bh + 4, path[depth], 4)) {
            depth++;
            stack_end[depth] = pos + size;
            pos += 8;
            if (depth == 3) pos += 4;             /* meta has version word */
            continue;
        }
        if (depth == 4) {
            /* ilst entry: contains a 'data' box at +8                    */
            uint8_t dh[16];
            if (rd_at(pos + 8, dh, 16) && !memcmp(dh + 4, "data", 4)) {
                uint32_t dlen = be32(dh) - 16;
                uint64_t doff = pos + 8 + 16;
                char *dst = NULL;
                if (!memcmp(bh + 4, "\xA9nam", 4)) dst = t->title;
                if (!memcmp(bh + 4, "\xA9""ART", 4)) dst = t->artist;
                if (!memcmp(bh + 4, "\xA9""alb", 4)) dst = t->album;
                if (!memcmp(bh + 4, "aART", 4)) dst = t->albumartist;
                if (!memcmp(bh + 4, "trkn", 4) || !memcmp(bh + 4, "disk", 4)) {
                    uint8_t nb[6];
                    if (dlen >= 6 && rd_at(doff, nb, 6)) {
                        uint16_t v = (uint16_t)((nb[2] << 8) | nb[3]);
                        if (bh[4] == 't') t->track = v; else t->disc = (uint8_t)v;
                    }
                } else if (dst) {
                    uint8_t buf[TAG_STR_MAX * 2];
                    uint32_t n = dlen < sizeof buf ? dlen : sizeof buf;
                    if (rd_at(doff, buf, n)) put_text(dst, buf, n, 3);
                } else if (!memcmp(bh + 4, "covr", 4) && art && !t->has_art) {
                    uint32_t fmt = be32(dh + 8);   /* 13=jpeg, 14=png      */
                    if ((fmt == 13 || fmt == 14) && art_at(art, doff, doff + dlen))
                        t->has_art = true;
                }
            }
        }
        pos += size;
        while (depth && pos >= stack_end[depth]) depth--;
    }
    return true;
}

/* ---- OpusTags ----------------------------------------------------------------- */

static bool parse_opus(track_tags_t *t)
{
    /* Cheap scan of the first 64 KB for the OpusTags packet.             */
    static uint8_t buf[4096];
    UINT br;
    uint64_t off = 0;
    f_lseek(&s_f, 0);
    while (off < 65536) {
        if (f_read(&s_f, buf, sizeof buf, &br) != FR_OK || br < 16) break;
        for (uint32_t i = 0; i + 8 < br; i++) {
            if (!memcmp(buf + i, "OpusTags", 8)) {
                uint64_t p = off + i + 8;
                uint8_t b[4];
                if (!rd_at(p, b, 4)) return true;
                p += 4 + le32(b);
                if (!rd_at(p, b, 4)) return true;
                uint32_t count = le32(b);
                p += 4;
                for (uint32_t k = 0; k < count && k < 32; k++) {
                    if (!rd_at(p, b, 4)) return true;
                    uint32_t kl = le32(b);
                    p += 4;
                    uint8_t kv[TAG_STR_MAX * 2];
                    uint32_t n = kl < sizeof kv ? kl : sizeof kv;
                    if (rd_at(p, kv, n)) vorbis_kv(t, kv, n);
                    p += kl;
                }
                return true;
            }
        }
        off += br - 8;
        f_lseek(&s_f, (FSIZE_t)off);
    }
    return true;
}

/* ---- entry -------------------------------------------------------------------- */

bool tags_read(const char *path, track_tags_t *tags, tags_art_t *art_buf)
{
    memset(tags, 0, sizeof *tags);
    if (art_buf) art_buf->off = art_buf->len = 0;

    if (f_open(&s_f, path, FA_READ) != FR_OK) return false;

    switch (dec_format_from_path(path)) {
    case DEC_FMT_MP3:
    case DEC_FMT_AAC:  parse_id3v2(tags, art_buf); break;
    case DEC_FMT_FLAC: parse_flac(tags, art_buf);  break;
    case DEC_FMT_M4A:  parse_mp4(tags, art_buf);   break;
    case DEC_FMT_OPUS: parse_opus(tags);           break;
    case DEC_FMT_DSD:  parse_id3v2(tags, art_buf); break;  /* DSF ID3 at end: try head anyway */
    default: break;
    }
    f_close(&s_f);

    /* Fallback: filename as title.                                       */
    if (!tags->title[0]) {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        uint32_t n = 0;
        while (base[n] && base[n] != '.' && n < TAG_STR_MAX - 1) {
            tags->title[n] = base[n];
            n++;
        }
        tags->title[n] = '\0';
    }
    return true;
}
