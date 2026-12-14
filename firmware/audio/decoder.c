/**
 * @file    decoder.c
 * @brief   Codec dispatch and format glue.
 *
 * Static (no-malloc where possible) instantiation of each backend; only
 * one decoder is live at a time so their state shares a union. dr_libs
 * are configured with DR_MP3_NO_STDIO etc. and read through FatFs.
 */
#include "decoder.h"
#include "ff.h"                     /* FatFs                              */
#include "diag.h"                   /* 3.1.0: watchdog kick in long seeks */

/* 2.6.0: minimp3 synthesises in float; take that directly instead of the
 * 16-bit rounded output (MP3 carries more than 16 bits of resolution).  */
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

#include "aacdec.h"                 /* Helix AAC                          */
#include "mp4idx.h"                 /* 3.0.0: M4A index read from the card */
#include "opus.h"
#include "ogg_min.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Helix AAC (arduino-libhelix) allocates through these hooks.            */
void *helix_malloc(int size) { return malloc((size_t)size); }
void  helix_free(void *ptr)  { free(ptr); }

/* ---- shared file plumbing ---------------------------------------------- */

static FIL        s_fil;
static bool       s_fil_open;
static dec_info_t s_info;

static size_t file_read(void *user, void *buf, size_t n)
{
    (void)user;
    UINT br = 0;
    if (f_read(&s_fil, buf, (UINT)n, &br) != FR_OK) return 0;
    return br;
}

/* One seek/tell pair serves all three dr_libs (their origin enums share
 * the SET=0 / CUR=1 / END=2 layout).                                     */
/* Skip forward (Ogg page payloads while seeking).                        */
static bool file_skip(void *user, uint32_t n)
{
    (void)user;
    return f_lseek(&s_fil, f_tell(&s_fil) + n) == FR_OK;
}

static int file_seek(int off, int origin)
{
    FSIZE_t base = (origin == 1) ? f_tell(&s_fil)
                 : (origin == 2) ? f_size(&s_fil) : 0;
    int64_t pos = (int64_t)base + off;
    if (pos < 0) return 0;
    return f_lseek(&s_fil, (FSIZE_t)pos) == FR_OK;
}

static drmp3_bool32 mp3_seek(void *user, int off, drmp3_seek_origin origin)
{ (void)user; return (drmp3_bool32)file_seek(off, (int)origin); }
static drmp3_bool32 mp3_tell(void *user, drmp3_int64 *cur)
{ (void)user; *cur = (drmp3_int64)f_tell(&s_fil); return 1; }

static drflac_bool32 flac_seek(void *user, int off, drflac_seek_origin origin)
{ (void)user; return (drflac_bool32)file_seek(off, (int)origin); }
static drflac_bool32 flac_tell(void *user, drflac_int64 *cur)
{ (void)user; *cur = (drflac_int64)f_tell(&s_fil); return 1; }


_Static_assert(DRMP3_SEEK_CUR == 1 && DRFLAC_SEEK_CUR == 1,
               "dr_libs seek-origin layout changed");

/* ---- backend state ------------------------------------------------------- */

/* 3.0.0: a small RIFF/WAVE reader in place of dr_wav (20 KB of flash).
 * PCM 8/16/24/32-bit, IEEE float 32/64, WAVE_FORMAT_EXTENSIBLE with a PCM
 * or float sub-format; any channel count (the first two are played).
 * ADPCM, mu-law and A-law are not supported - the library check lists
 * such files as "Unsupported codec".                                    */
typedef struct {
    uint64_t data_off, data_size;   /* bytes                              */
    uint64_t frames, pos;           /* PCM frames                         */
    uint16_t block, ch, bits;
    bool     is_float;
} wav_state_t;

/* AAC frame feeding. 3.0.0: the M4A frame tables are no longer copied
 * into the heap by minimp4 - mp4idx reads them from the card through
 * ~1.7 KB of caches that live here, in the decoder union.               */
typedef struct {
    HAACDecoder hdec;
    uint8_t     inbuf[2048];        /* >= max ADTS/raw AAC frame          */
    int         in_fill;
    /* m4a only: */
    bool        is_m4a;
    mp4idx_t    idx;
    /* One AAC frame: 1024 x 2ch, or 2048 x 2ch with HE-AAC (SBR doubles
     * the output). 2.x had 2048 here, so stereo HE-AAC overran it.      */
    int16_t     pcmbuf[4096];
    int         pcm_avail, pcm_pos;
} aac_state_t;

typedef struct {
    OpusDecoder *dec;               /* opus_decoder_create -> static pool */
    /* opus_decoder_get_size(2) = 26580 B for the 1.5.2 fixed-point build
     * on a 64-bit host (v1 reserved 26500 - every Opus file failed to
     * open). 28 KB leaves margin; checked at runtime below.              */
    uint8_t      dec_mem[28672] __attribute__((aligned(8)));
    ogg_min_t    ogg;
    int16_t      pcmbuf[5760 * 2];  /* max opus frame 120 ms @ 48 k       */
    int          pcm_avail, pcm_pos;
    uint16_t     preskip;
    uint16_t     preskip_orig;      /* from OpusHead, for seek maths     */
} opus_state_t;

/* 3.1.0: MP3 length without reading the file, and a seek map.
 *
 * 3.0.0 asked dr_mp3 for the length (it walks every frame of a file with
 * no Xing/Info frame count: all 170 MB of a 3-hour podcast) and seeked
 * through dr_mp3 (no seek table: every backward seek decodes from the
 * start of the file, a resume at 2 h decoded 2 h of audio). The main loop
 * stood still for minutes and the player looked crashed.
 *
 * Now:
 *  - length: the Xing/Info frame count when there is one, else the audio
 *    bytes over the average frame size of 8 short samples across the file
 *    (exact for constant bitrate, an estimate for VBR without a header);
 *  - seek map: frame starts (byte, PCM frame) at least `step` apart,
 *    noted for free while the file plays and while a seek skips forward.
 *    Up to MP3_MAP_MAX; when full every other one goes and step doubles.
 *    Podcasts keep their map on the card (podcast.c), so a resume next
 *    week starts from a nearby frame;
 *  - seek: from the nearest map entry or the current frame (whichever is
 *    closer below the target), skipping frames by header only - minimp3
 *    still restores the bit reservoir - then MP3_LEAD frames decoded so
 *    the first audible frame is clean. A target more than MP3_JUMP_S
 *    beyond both is reached by a byte jump: exact for constant bitrate
 *    (the frame number follows from the byte), through the Xing TOC or
 *    the average frame size for VBR (then within a few seconds; the map
 *    only takes entries again once the position is exact).              */
#define MP3_MAP_MAX   256u
#define MP3_LEAD        4u           /* frames decoded before the target:
                                        * 2 was not enough at 576 per frame */
#define MP3_JUMP_S     45u           /* gap above which a seek jumps      */
#define MP3_MAP_MAGIC 0x31534D50u    /* "PMS1"                            */

typedef struct { uint32_t pos, frame; } mp3_anchor_t;

typedef struct {
    drmp3        d;
    uint32_t     first, end;         /* audio bytes [first, end)          */
    uint32_t     spf, rate;          /* PCM frames per MP3 frame, Hz      */
    uint64_t     total;              /* PCM frames incl. delay, 0 unknown */
    uint32_t     cbr_num, cbr_den;   /* CBR: frame bytes = num / den      */
    float        bpf;                /* average frame bytes (any file)    */
    bool         cbr, has_toc, exact;
    uint8_t      toc[100];
    uint32_t     step;               /* min PCM frames between entries    */
    uint16_t     n, changes;
    mp3_anchor_t a[MP3_MAP_MAX];
    /* the last minute of playback, a frame start every ~2 s: short jumps
     * back ("-10 s") start right there, however sparse the map is        */
    mp3_anchor_t recent[32];
    uint8_t      r_head, r_n;
} mp3_state_t;

static union {
    mp3_state_t  mp3;
    drflac      *flac;
    wav_state_t  wav;
    aac_state_t  aac;
    opus_state_t opus;
} u;

static uint64_t s_frames_out;        /* decoded frames, for dec_tell_ms   */

/* 3.0.0: one scratch buffer for every codec's read path (2.x had three:
 * MP3 9 KB, FLAC 8 KB, WAV 8 KB, plus 2 KB for M4A seeks). Only one
 * decoder runs at a time.                                               */
static union {
    float        f[1152 * 2];
    int32_t      i[1152 * 2];
    drflac_int32 fl[1152 * 2];
    uint8_t      b[1152 * 2 * 4];
} s_scratch;

static const char *s_err = "";       /* why the last dec_open failed      */
static bool        s_probe;          /* dec_probe(): skip slow scans      */
static bool        s_he;             /* last open was HE-AAC (SBR)        */

/* Gapless trimming for M4A (2.6.0). MP3 is trimmed inside dr_mp3 (LAME
 * header delay/padding). For AAC in MP4 the encoder priming and the
 * end padding come from iTunes' iTunSMPB tag or, failing that, the
 * track's edit list (elst media_time / segment_duration).              */
static uint32_t s_trim_delay;        /* frames to drop at the start       */
static uint64_t s_trim_total;        /* playable frames, 0 = unknown      */
static uint64_t s_abs_frame;         /* decoded frames incl. the delay    */

static bool aac_next_frame(void);

/* ---- helpers --------------------------------------------------------------- */

dec_format_t dec_format_from_path(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return DEC_FMT_UNKNOWN;
    dot++;
    if (!strcasecmp(dot, "mp3"))  return DEC_FMT_MP3;
    if (!strcasecmp(dot, "flac")) return DEC_FMT_FLAC;
    if (!strcasecmp(dot, "wav"))  return DEC_FMT_WAV;
    if (!strcasecmp(dot, "m4a") || !strcasecmp(dot, "mp4"))
                                  return DEC_FMT_M4A;
    if (!strcasecmp(dot, "aac"))  return DEC_FMT_AAC;
    if (!strcasecmp(dot, "opus") || !strcasecmp(dot, "ogg"))
                                  return DEC_FMT_OPUS;
    if (!strcasecmp(dot, "dsf") || !strcasecmp(dot, "dff"))
                                  return DEC_FMT_DSD;
    return DEC_FMT_UNKNOWN;
}

/* s16 -> 32-bit slot (audio in top 24 bits), mono upmix                    */
static uint32_t emit_s16(int32_t *dst, const int16_t *src,
                         uint32_t frames, uint8_t ch)
{
    for (uint32_t i = 0; i < frames; i++) {
        int32_t l = src[i * ch] << 16;
        int32_t r = (ch >= 2 ? src[i * ch + 1] : src[i * ch]) << 16;
        *dst++ = l;
        *dst++ = r;
    }
    return frames;
}

static inline int32_t f32_to_s32(float v)
{
    v *= 2147483648.0f;
    if (v >=  2147483520.0f) return 0x7FFFFF80;
    if (v <= -2147483648.0f) return (int32_t)0x80000000;
    return (int32_t)lrintf(v);
}

/* ---- MP4 gapless info ----------------------------------------------------- */

static bool rd_abs(uint64_t off, void *buf, uint32_t n)
{
    UINT br;
    if (f_lseek(&s_fil, (FSIZE_t)off) != FR_OK) return false;
    return f_read(&s_fil, buf, n, &br) == FR_OK && br == n;
}
static uint32_t be32p(const uint8_t *p)
{ return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static uint32_t hexval(const char *s, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n && s[i]; i++) {
        char c = s[i];
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
              : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) break;
        v = (v << 4) | (uint32_t)d;
    }
    return v;
}

/* Find child box `type` inside [start, end); returns payload offset/size. */
static bool mp4_find(uint64_t start, uint64_t end, const char *type,
                     uint64_t *pay, uint64_t *pay_end)
{
    uint64_t pos = start;
    while (pos + 8 <= end) {
        uint8_t h[16];
        if (!rd_abs(pos, h, 8)) return false;
        uint64_t size = be32p(h), hdr = 8;
        if (size == 1) {                                 /* 64-bit size    */
            if (!rd_abs(pos + 8, h + 8, 8)) return false;
            size = ((uint64_t)be32p(h + 8) << 32) | be32p(h + 12);
            hdr = 16;
        } else if (size == 0) size = end - pos;
        if (size < hdr) return false;
        if (!memcmp(h + 4, type, 4)) { *pay = pos + hdr; *pay_end = pos + size; return true; }
        pos += size;
    }
    return false;
}

/* iTunSMPB: " 00000000 PPPPPPPP EEEEEEEE LLLLLLLLLLLLLLLL ..." (hex):
 * priming (delay), end padding, original sample count.                  */
static void mp4_gapless_info(unsigned trk, uint32_t out_rate)
{
    uint64_t fsize = f_size(&s_fil), moov, moov_end, p, pe, q, qe;
    s_trim_delay = 0;
    s_trim_total = 0;
    if (!mp4_find(0, fsize, "moov", &moov, &moov_end)) return;

    if (mp4_find(moov, moov_end, "udta", &p, &pe) &&
        mp4_find(p, pe, "meta", &q, &qe) &&
        mp4_find(q + 4, qe, "ilst", &p, &pe)) {
        uint64_t pos = p;
        while (pos + 8 <= pe) {
            uint8_t h[8];
            if (!rd_abs(pos, h, 8)) break;
            uint32_t size = be32p(h);
            if (size < 8) break;
            if (!memcmp(h + 4, "----", 4)) {
                uint64_t n0, n1, d0, d1;
                char name[12] = { 0 };
                if (mp4_find(pos + 8, pos + size, "name", &n0, &n1) && n1 - n0 >= 12 &&
                    rd_abs(n0 + 4, name, 8) && !memcmp(name, "iTunSMPB", 8) &&
                    mp4_find(pos + 8, pos + size, "data", &d0, &d1) && d1 - d0 > 8) {
                    char txt[96] = { 0 };
                    uint32_t n = (uint32_t)(d1 - d0 - 8);
                    if (n > sizeof txt - 1) n = sizeof txt - 1;
                    if (rd_abs(d0 + 8, txt, n)) {
                        /* fields after the leading space, 9 chars apart   */
                        const char *t = txt;
                        while (*t == ' ') t++;
                        uint32_t delay = hexval(t + 9, 8);
                        uint64_t total = ((uint64_t)hexval(t + 27, 8) << 32) |
                                         hexval(t + 35, 8);
                        if (delay < 20000 && total) {
                            s_trim_delay = delay;
                            s_trim_total = total;
                            return;
                        }
                    }
                }
            }
            pos += size;
        }
    }

    /* Edit list of the audio track: media_time = priming, segment
     * duration (movie timescale) = playable length.                      */
    uint64_t pos = moov;
    unsigned t = 0;
    while (mp4_find(pos, moov_end, "trak", &p, &pe)) {
        if (t++ == trk) {
            uint64_t m0, m1, e0, e1;
            uint8_t mh[24];
            uint32_t movie_ts = 0;
            if (mp4_find(moov, moov_end, "mvhd", &m0, &m1) && rd_abs(m0, mh, 24))
                movie_ts = (mh[0] == 1) ? 0 : be32p(mh + 12);
            if (mp4_find(p, pe, "edts", &q, &qe) && mp4_find(q, qe, "elst", &e0, &e1)) {
                uint8_t eh[20];
                if (rd_abs(e0, eh, 20) && eh[0] == 0 && be32p(eh + 4) >= 1) {
                    uint32_t seg = be32p(eh + 8);
                    int32_t  mt  = (int32_t)be32p(eh + 12);
                    uint32_t media_ts = u.aac.idx.timescale;
                    if (mt > 0 && media_ts) {
                        uint64_t d = (uint64_t)mt * out_rate / media_ts;
                        if (d < 20000) s_trim_delay = (uint32_t)d;
                    }
                    if (movie_ts && seg)
                        s_trim_total = (uint64_t)seg * out_rate / movie_ts;
                }
            }
            return;
        }
        pos = pe;
    }
}

/* ---- WAV ------------------------------------------------------------------ */

static uint16_t le16p(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32p(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool wav_open(void)
{
    wav_state_t *w = &u.wav;
    uint8_t h[40];
    memset(w, 0, sizeof *w);
    if (!rd_abs(0, h, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return false;
    uint64_t pos = 12, end = f_size(&s_fil);
    uint32_t rate = 0;
    uint16_t tag = 0;
    bool have_fmt = false;
    while (pos + 8 <= end) {
        if (!rd_abs(pos, h, 8)) return false;
        uint32_t sz = le32p(h + 4);
        if (!memcmp(h, "fmt ", 4)) {
            uint32_t n = sz < sizeof h ? sz : sizeof h;
            if (n < 16 || !rd_abs(pos + 8, h, n)) return false;
            tag = le16p(h);
            w->ch = le16p(h + 2);
            rate = le32p(h + 4);
            w->block = le16p(h + 12);
            w->bits = le16p(h + 14);
            if (tag == 0xFFFE && n >= 26) tag = le16p(h + 24);   /* sub-format */
            have_fmt = true;
        } else if (!memcmp(h, "data", 4)) {
            w->data_off = pos + 8;
            w->data_size = (sz == 0xFFFFFFFFu || pos + 8 + sz > end) ? end - pos - 8 : sz;
            break;
        }
        pos += 8ull + sz + (sz & 1u);                 /* chunks are padded */
    }
    if (!have_fmt || !w->data_off || !w->ch || !rate) return false;
    w->is_float = (tag == 3);
    if (tag == 1) {
        if (w->bits != 8 && w->bits != 16 && w->bits != 24 && w->bits != 32) return false;
    } else if (tag == 3) {
        if (w->bits != 32 && w->bits != 64) return false;
    } else {
        return false;                                 /* ADPCM, mu/A-law  */
    }
    if (w->block != w->ch * (w->bits / 8u) || w->block > 64) return false;
    w->frames = w->data_size / w->block;
    s_info.sample_rate = rate;
    s_info.channels = (uint8_t)(w->ch > 2 ? 2 : w->ch);
    s_info.duration_ms = (uint32_t)(w->frames * 1000u / rate);
    return f_lseek(&s_fil, (FSIZE_t)w->data_off) == FR_OK;
}

static int32_t wav_sample(const uint8_t *p, const wav_state_t *w)
{
    if (w->is_float) {
        if (w->bits == 32) { float f; memcpy(&f, p, 4); return f32_to_s32(f); }
        double d; memcpy(&d, p, 8); return f32_to_s32((float)d);
    }
    switch (w->bits) {
    case 8:  return (int32_t)((uint32_t)(p[0] ^ 0x80u) << 24);
    case 16: return (int32_t)((uint32_t)le16p(p) << 16);
    case 24: return (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
    default: return (int32_t)le32p(p);
    }
}

static uint32_t wav_read(int32_t *pcm, uint32_t max_frames)
{
    wav_state_t *w = &u.wav;
    uint32_t n = 0;
    while (n < max_frames && w->pos < w->frames) {
        uint32_t want = max_frames - n, cap = (uint32_t)sizeof s_scratch.b / w->block;
        if (want > cap) want = cap;
        if (want > w->frames - w->pos) want = (uint32_t)(w->frames - w->pos);
        UINT br = 0;
        if (f_read(&s_fil, s_scratch.b, want * w->block, &br) != FR_OK) break;
        uint32_t got = br / w->block;
        if (!got) break;
        uint32_t bps = w->bits / 8u;
        for (uint32_t i = 0; i < got; i++) {
            const uint8_t *f = s_scratch.b + i * w->block;
            int32_t l = wav_sample(f, w);
            pcm[(n + i) * 2]     = l;
            pcm[(n + i) * 2 + 1] = w->ch >= 2 ? wav_sample(f + bps, w) : l;
        }
        n += got;
        w->pos += got;
    }
    return n;
}

/* ---- 3.1.0: MP3 geometry, frame stepping, seek map (see mp3_state_t) ---- */

/* decoder.c is built -O2 for the decode loops; this seek/open code runs
 * once per open or seek, so it is kept small (flash is ~96 % used).       */
#define MP3_COLD __attribute__((cold, noinline, optimize("Os")))

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int mp3_frame_len(const uint8_t *h)
{
    return drmp3_hdr_frame_bytes(h, 0) + drmp3_hdr_padding(h);   /* 0: free format */
}

/* First offset >= `from` holding a frame header followed by a matching one. */
MP3_COLD static int mp3_sync(const uint8_t *b, int n, int from)
{
    for (int i = from; i + 4 <= n; i++) {
        if (b[i] != 0xFF || !drmp3_hdr_valid(b + i)) continue;
        int fb = mp3_frame_len(b + i);
        if (fb > 4 && i + fb + 4 <= n && drmp3_hdr_compare(b + i, b + i + fb)) return i;
    }
    return -1;
}

/* Xing TOC (VBR): 100 entries, file fraction (/256) at each percent of time. */
MP3_COLD static void mp3_read_toc(void)
{
    mp3_state_t *x = &u.mp3;
    uint8_t *b = s_scratch.b;
    UINT br = 0;
    uint32_t at = 0;
    if (f_lseek(&s_fil, 0) != FR_OK || f_read(&s_fil, b, 10, &br) != FR_OK || br < 10) return;
    if (!memcmp(b, "ID3", 3))
        at = 10u + ((uint32_t)(b[6] & 0x7F) << 21 | (uint32_t)(b[7] & 0x7F) << 14 |
                    (uint32_t)(b[8] & 0x7F) << 7  | (b[9] & 0x7F)) + ((b[5] & 0x10) ? 10u : 0u);
    if (f_lseek(&s_fil, at) != FR_OK || f_read(&s_fil, b, 4096, &br) != FR_OK) return;
    int i = mp3_sync(b, (int)br, 0);
    if (i < 0) return;
    const uint8_t *h = b + i;
    int side = DRMP3_HDR_TEST_MPEG1(h) ? (DRMP3_HDR_IS_MONO(h) ? 17 : 32)
                                       : (DRMP3_HDR_IS_MONO(h) ? 9 : 17);
    const uint8_t *t = h + 4 + (DRMP3_HDR_IS_CRC(h) ? 2 : 0) + side;
    if ((int)(t - b) + 120 > (int)br || memcmp(t, "Xing", 4)) return;
    uint32_t flags = be32(t + 4);
    t += 8;
    if (flags & 1u) t += 4;                     /* frames (dr_mp3 has them) */
    if (flags & 2u) t += 4;                     /* bytes                    */
    if (!(flags & 4u)) return;
    memcpy(x->toc, t, 100);
    for (int k = 1; k < 100; k++) if (x->toc[k] < x->toc[k - 1]) return;   /* not monotonic */
    x->has_toc = true;
}

/* Length and frame size without reading the file: the Xing/Info count, or
 * the audio bytes over the mean frame size of 8 x 4 KB samples spread
 * across it. All samples at one bitrate (and no Xing "VBR" header) = CBR,
 * where byte <-> frame is exact.                                          */
MP3_COLD static void mp3_geometry(void)
{
    mp3_state_t *x = &u.mp3;
    drmp3 *m = &x->d;
    memset(&x->first, 0, sizeof *x - offsetof(mp3_state_t, first));   /* all but dr_mp3 */
    uint64_t end = m->streamLength != DRMP3_UINT64_MAX ? m->streamLength : f_size(&s_fil);
    if (end > 0xFFFFFFF0u) end = 0xFFFFFFF0u;          /* map entries are 32-bit */
    x->first = (uint32_t)m->streamStartOffset;
    x->end   = (uint32_t)end;
    x->rate  = m->sampleRate;
    x->spf   = 1152;
    x->total = m->totalPCMFrameCount != DRMP3_UINT64_MAX ? m->totalPCMFrameCount : 0;
    x->exact = true;
    x->step = x->rate ? x->rate * 5u : 220500u;
    if (s_probe || x->end <= x->first || !x->rate) return;   /* library check: open only */

    uint8_t *b = s_scratch.b;
    uint64_t bytes = 0, frames = 0;
    unsigned kbps0 = 0;
    bool same = true;
    float seg_bpf[8];                            /* mean frame size per 1/8  */
    for (unsigned k = 0; k < 8; k++) {
        uint64_t b0 = bytes, f0 = frames;
        uint32_t at = x->first + (uint32_t)((uint64_t)(x->end - x->first) * k / 8u);
        UINT br = 0;
        if (f_lseek(&s_fil, at) != FR_OK || f_read(&s_fil, b, 4096, &br) != FR_OK) break;
        int n = (int)br;
        if (at + (uint32_t)n > x->end) n = (int)(x->end - at);
        int i = mp3_sync(b, n, 0);
        while (i >= 0 && i + 4 <= n && drmp3_hdr_valid(b + i)) {
            const uint8_t *h = b + i;
            int fb = mp3_frame_len(h);
            if (fb <= 4 || i + fb > n) break;
            if (i + fb + 4 <= n && !drmp3_hdr_compare(h, h + fb)) break;
            unsigned kb = drmp3_hdr_bitrate_kbps(h);
            if (!kbps0) {
                kbps0   = kb;
                x->spf  = drmp3_hdr_frame_samples(h);
                x->rate = drmp3_hdr_sample_rate_hz(h);
            } else if (kb != kbps0) {
                same = false;
            }
            bytes += (uint64_t)fb;
            frames++;
            i += fb;
        }
        seg_bpf[k] = frames > f0 ? (float)(bytes - b0) / (float)(frames - f0) : 0.0f;
    }
    if (frames) x->bpf = (float)bytes / (float)frames;
    x->cbr = frames && same && kbps0 && !m->isVBR;
    if (x->cbr) {
        x->cbr_num = x->spf * kbps0 * 125u;      /* bytes per frame = num/den */
        x->cbr_den = x->rate;
        x->bpf     = (float)x->cbr_num / (float)x->cbr_den;
    }
    if (m->isVBR) mp3_read_toc();
    if (!x->cbr && !x->has_toc && x->bpf > 1.0f) {
        /* VBR without a Xing TOC: one from the 8 samples - each eighth of
         * the bytes at its own mean frame size (a lone average was ~18 s
         * off on a strongly varying file; this is ~3 s).                  */
        float span = (float)(x->end - x->first), t[9] = { 0 };
        for (unsigned k = 0; k < 8; k++)
            t[k + 1] = t[k] + span / 8.0f / (seg_bpf[k] > 1.0f ? seg_bpf[k] : x->bpf);
        unsigned k = 0;
        for (unsigned i = 0; i < 100; i++) {
            float want = t[8] * (float)i / 100.0f;
            while (k < 7 && t[k + 1] <= want) k++;
            float frac = ((float)k + (want - t[k]) / (t[k + 1] - t[k])) / 8.0f;
            x->toc[i] = (uint8_t)(frac * 256.0f > 255.0f ? 255.0f : frac * 256.0f);
        }
        x->has_toc = true;
        if (!x->total) x->total = (uint64_t)t[8] * x->spf;
    }
    if (!x->total && x->bpf > 1.0f)
        x->total = (uint64_t)((float)(x->end - x->first) / x->bpf) * x->spf;
    x->step = x->rate * 5u;                      /* an entry every 5 s, or   */
    if (x->total / (MP3_MAP_MAX - 8u) > x->step)  /* spread over the map      */
        x->step = (uint32_t)(x->total / (MP3_MAP_MAX - 8u));
    f_lseek(&s_fil, (FSIZE_t)m->streamCursor);   /* where dr_mp3 reads next  */
}

/* dr_mp3's input buffer: top up (or, with force, add to) what it holds.   */
MP3_COLD static void mp3_refill(drmp3 *m, bool force)
{
    if (m->atEnd || (!force && m->dataSize >= DRMP3_MIN_DATA_CHUNK_SIZE)) return;
    if (m->pData && m->dataConsumed) memmove(m->pData, m->pData + m->dataConsumed, m->dataSize);
    m->dataConsumed = 0;
    if (m->dataCapacity < DRMP3_DATA_CHUNK_SIZE || m->dataSize == m->dataCapacity) {
        size_t cap = m->dataCapacity < DRMP3_DATA_CHUNK_SIZE ? DRMP3_DATA_CHUNK_SIZE
                                                             : m->dataCapacity + DRMP3_DATA_CHUNK_SIZE;
        uint8_t *p = drmp3__realloc_from_callbacks(m->pData, cap, m->dataCapacity, &m->allocationCallbacks);
        if (!p) { m->atEnd = DRMP3_TRUE; return; }
        m->pData = p;
        m->dataCapacity = cap;
    }
    size_t got = drmp3__on_read_clamped(m, m->pData + m->dataSize, m->dataCapacity - m->dataSize);
    if (!got && (force || !m->dataSize)) m->atEnd = DRMP3_TRUE;
    m->dataSize += got;
}

/* One MP3 frame: decoded into pcm, or (pcm NULL) parsed by header only -
 * minimp3 still keeps the bit reservoir. Unlike dr_mp3's loop, a frame
 * that can't be decoded (no reservoir yet, right after a jump) is still
 * counted, so the frame numbering stays true. Returns PCM frames, 0 = end. */
MP3_COLD static uint32_t mp3_step(drmp3 *m, float *pcm)
{
    for (;;) {
        mp3_refill(m, false);
        if (!m->dataSize) return 0;
        drmp3dec_frame_info info;
        memset(&info, 0, sizeof info);
        int got = drmp3dec_decode_frame(&m->decoder, m->pData + m->dataConsumed,
                                        (int)m->dataSize, pcm, &info);
        m->dataConsumed += (size_t)info.frame_bytes;
        m->dataSize     -= (size_t)info.frame_bytes;
        if (info.sample_rate) {                  /* a frame was there        */
            uint32_t n = got > 0 ? (uint32_t)got : u.mp3.spf;
            if (got <= 0 && pcm) memset(pcm, 0, n * (info.channels ? info.channels : 2) * sizeof(float));
            m->mp3FrameChannels   = (drmp3_uint32)info.channels;
            m->mp3FrameSampleRate = (drmp3_uint32)info.sample_rate;
            m->pcmFramesConsumedInMP3Frame  = 0;
            m->pcmFramesRemainingInMP3Frame = n;
            return n;
        }
        if (info.frame_bytes == 0) {             /* a frame runs past the data */
            if (m->atEnd) return 0;
            size_t had = m->dataSize;
            mp3_refill(m, true);
            if (m->dataSize == had) return 0;
        }
    }
}

MP3_COLD static bool mp3_reset_at(drmp3 *m, uint64_t pos)
{
    if (!drmp3__on_seek_64(m, pos, DRMP3_SEEK_SET)) return false;
    drmp3_reset(m);
    m->dataConsumed = 0;
    return true;
}

/* Note a frame start (byte, PCM frame incl. delay) in the map.             */
static void mp3_map_note(uint64_t pos, uint64_t frame)
{
    mp3_state_t *x = &u.mp3;
    if (!x->exact || frame < x->step || frame > 0xFFFFFFFFu || pos < x->first || pos >= x->end)
        return;
    for (;;) {
        uint32_t lo = 0, hi = x->n;              /* first entry after frame  */
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2u;
            if (x->a[mid].frame <= frame) lo = mid + 1u; else hi = mid;
        }
        if (lo && frame - x->a[lo - 1u].frame < x->step) return;
        if (lo < x->n && x->a[lo].frame - frame < x->step) return;
        if (x->n < MP3_MAP_MAX) {
            memmove(&x->a[lo + 1u], &x->a[lo], (x->n - lo) * sizeof x->a[0]);
            x->a[lo].pos   = (uint32_t)pos;
            x->a[lo].frame = (uint32_t)frame;
            x->n++;
            x->changes++;
            return;
        }
        uint32_t j = 0;                          /* full: every other one    */
        for (uint32_t i = 0; i < x->n; i += 2u) x->a[j++] = x->a[i];
        x->n = (uint16_t)j;
        x->step *= 2u;
        x->changes++;
    }
}

static void mp3_recent_note(uint64_t pos, uint64_t frame)
{
    mp3_state_t *x = &u.mp3;
    if (frame > 0xFFFFFFFFu || pos >= x->end) return;
    if (x->r_n) {
        const mp3_anchor_t *last = &x->recent[(x->r_head + 31u) & 31u];
        if (frame < (uint64_t)last->frame + x->rate * 2u && frame >= last->frame) return;
    }
    x->recent[x->r_head] = (mp3_anchor_t){ (uint32_t)pos, (uint32_t)frame };
    x->r_head = (uint8_t)((x->r_head + 1u) & 31u);
    if (x->r_n < 32u) x->r_n++;
}

MP3_COLD static uint64_t mp3_byte_for(uint64_t f)
{
    mp3_state_t *x = &u.mp3;
    if (x->cbr) return x->first + (f / x->spf) * x->cbr_num / x->cbr_den;
    float span = (float)(x->end - x->first);
    if (x->has_toc && x->total) {
        float pct = (float)f * 100.0f / (float)x->total;
        if (pct < 0.0f) pct = 0.0f;
        if (pct > 99.99f) pct = 99.99f;
        int i = (int)pct;
        float a = x->toc[i], b = i < 99 ? (float)x->toc[i + 1] : 256.0f;
        return x->first + (uint64_t)((a + (b - a) * (pct - (float)i)) * span / 256.0f);
    }
    return x->first + (uint64_t)((float)(f / x->spf) * x->bpf);
}

/* PCM frame (incl. delay) of the MP3 frame starting at `byte`.            */
MP3_COLD static uint64_t mp3_frame_for(uint64_t byte)
{
    mp3_state_t *x = &u.mp3;
    uint64_t off = byte > x->first ? byte - x->first : 0;
    if (x->cbr) return (off * x->cbr_den + x->cbr_num / 2u) / x->cbr_num * x->spf;
    if (x->has_toc && x->total) {
        float b256 = (float)off * 256.0f / (float)(x->end - x->first);
        int i = 0;
        while (i < 99 && x->toc[i + 1] <= b256) i++;
        float a = x->toc[i], b = i < 99 ? (float)x->toc[i + 1] : 256.0f;
        float pct = (float)i + (b > a ? (b256 - a) / (b - a) : 0.0f);
        return (uint64_t)(pct / 100.0f * (float)x->total) / x->spf * x->spf;
    }
    return (uint64_t)((float)off / x->bpf) * x->spf;
}

/* Seek to output frame *io (delay excluded); *io = where it landed.       */
MP3_COLD static bool mp3_seek_to(uint64_t *io)
{
    mp3_state_t *x = &u.mp3;
    drmp3 *m = &x->d;
    if (!x->spf) return false;
    uint64_t target = *io + m->delayInPCMFrames;
    if (x->total && target >= x->total) target = x->total - 1u;
    const uint64_t lead = (uint64_t)MP3_LEAD * x->spf;
    const uint64_t goal = target > lead ? target - lead : 0;

    /* start from: the stream start, the nearest map entry below the goal,
     * or the end of the current frame - whichever is closest.             */
    uint64_t from_pos = x->first, from = 0;
    uint32_t lo = 0, hi = x->n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2u;
        if (x->a[mid].frame <= goal) lo = mid + 1u; else hi = mid;
    }
    if (lo) { from_pos = x->a[lo - 1u].pos; from = x->a[lo - 1u].frame; }
    bool from_recent = false;
    for (uint32_t i = 0; i < x->r_n; i++)        /* the last minute played   */
        if (x->recent[i].frame <= goal && x->recent[i].frame > from) {
            from_pos = x->recent[i].pos;
            from = x->recent[i].frame;
            from_recent = true;
        }
    uint64_t here = m->currentPCMFrame + m->pcmFramesRemainingInMP3Frame;
    bool use_here = !m->atEnd && here <= goal && here >= from && here > 0;
    uint64_t reset_frame = UINT64_MAX;            /* no reset: no lead needed */

    if (goal - (use_here ? here : from) > (uint64_t)MP3_JUMP_S * x->rate &&
        x->bpf > 1.0f && x->total) {
        /* Far: jump by bytes, a little before the estimate (the sync
         * search goes forward), and take the frame number from the byte. */
        uint64_t margin = x->cbr ? 0 : (uint64_t)x->rate * 2u;
        uint64_t byte = mp3_byte_for(goal > margin ? goal - margin : 0);
        byte = byte > x->first + 16u ? byte - 16u : x->first;
        if (!mp3_reset_at(m, byte)) return false;
        uint32_t k = mp3_step(m, NULL);
        if (!k) return false;
        const uint8_t *h = m->decoder.header;
        uint64_t next = m->streamCursor - m->dataSize;
        uint64_t len = (h[0] == 0xFF && mp3_frame_len(h) > 4) ? (uint64_t)mp3_frame_len(h) : (uint64_t)x->bpf;
        uint64_t f = mp3_frame_for(next > len ? next - len : x->first);
        reset_frame = f;
        m->currentPCMFrame = f + k;
        m->pcmFramesConsumedInMP3Frame  = k;
        m->pcmFramesRemainingInMP3Frame = 0;
        x->exact = x->cbr;
        if (!x->exact) x->r_n = 0;                /* a new (estimated) timeline */
    } else if (!use_here) {
        if (!mp3_reset_at(m, from_pos)) return false;
        m->currentPCMFrame = from;
        reset_frame = from;
        if (!from_recent) {                       /* map entries are exact;  */
            if (!x->exact) x->r_n = 0;            /* recent ones share the   */
            x->exact = true;                      /* timeline being played   */
        }
    } else {
        m->currentPCMFrame = here;                /* drop the current frame's rest */
        m->pcmFramesConsumedInMP3Frame += m->pcmFramesRemainingInMP3Frame;
        m->pcmFramesRemainingInMP3Frame = 0;
    }

    /* header-only skip up to the lead-in, noting map entries on the way   */
    uint32_t steps = 0;
    while (m->currentPCMFrame + x->spf <= goal) {
        mp3_map_note(m->streamCursor - m->dataSize, m->currentPCMFrame);
        uint32_t k = mp3_step(m, NULL);
        if (!k) break;                            /* end of file             */
        m->currentPCMFrame += k;
        m->pcmFramesConsumedInMP3Frame  = k;
        m->pcmFramesRemainingInMP3Frame = 0;
        if (!(++steps & 255u)) diag_wd_kick();
    }

    /* After a mid-stream reset the first frames lack their bit reservoir:
     * decode MP3_LEAD of them before the first one that is heard.        */
    uint64_t want = target;
    if (reset_frame != UINT64_MAX && reset_frame > 0 && want < reset_frame + lead)
        want = reset_frame + lead;
    if (want < m->currentPCMFrame) want = m->currentPCMFrame;
    for (;;) {
        uint64_t f = m->currentPCMFrame;
        uint32_t k = mp3_step(m, (float *)m->pcmFrames);
        if (!k) { m->pcmFramesRemainingInMP3Frame = 0; break; }
        if (f + k > want) {
            uint32_t into = (uint32_t)(want - f);
            m->currentPCMFrame = want;
            m->pcmFramesConsumedInMP3Frame  = into;
            m->pcmFramesRemainingInMP3Frame = k - into;
            break;
        }
        m->currentPCMFrame = f + k;
        m->pcmFramesConsumedInMP3Frame  = k;
        m->pcmFramesRemainingInMP3Frame = 0;
    }
    uint64_t at = m->currentPCMFrame;
    *io = at > m->delayInPCMFrames ? at - m->delayInPCMFrames : 0;
    return true;
}

/* ---- seek map export / import (podcasts keep it on the card) ------------- */

typedef struct { uint32_t magic, size, first, spf, rate, step, n; } mp3_map_hdr_t;

MP3_COLD uint32_t dec_seekmap_export(void *buf, uint32_t max)
{
    if (s_info.format != DEC_FMT_MP3 || !s_fil_open || !u.mp3.n) return 0;
    mp3_state_t *x = &u.mp3;
    uint32_t need = (uint32_t)sizeof(mp3_map_hdr_t) + x->n * (uint32_t)sizeof(mp3_anchor_t);
    if (need > max) return 0;
    mp3_map_hdr_t h = { MP3_MAP_MAGIC, (uint32_t)f_size(&s_fil), x->first, x->spf,
                        x->rate, x->step, x->n };
    memcpy(buf, &h, sizeof h);
    memcpy((uint8_t *)buf + sizeof h, x->a, x->n * sizeof(mp3_anchor_t));
    return need;
}

MP3_COLD bool dec_seekmap_import(const void *buf, uint32_t len)
{
    if (s_info.format != DEC_FMT_MP3 || !s_fil_open || len < sizeof(mp3_map_hdr_t)) return false;
    mp3_state_t *x = &u.mp3;
    mp3_map_hdr_t h;
    memcpy(&h, buf, sizeof h);
    if (h.magic != MP3_MAP_MAGIC || h.size != (uint32_t)f_size(&s_fil) || h.first != x->first ||
        h.spf != x->spf || h.rate != x->rate || !h.step || h.n > MP3_MAP_MAX ||
        len < sizeof h + h.n * sizeof(mp3_anchor_t))
        return false;
    const uint8_t *a = (const uint8_t *)buf + sizeof h;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < h.n; i++) {          /* check all, then take it  */
        mp3_anchor_t e;
        memcpy(&e, a + i * sizeof e, sizeof e);
        if (e.pos < x->first || e.pos >= x->end || (i && e.frame <= prev)) return false;
        prev = e.frame;
    }
    memcpy(x->a, a, h.n * sizeof(mp3_anchor_t));
    x->n = (uint16_t)h.n;
    x->step = h.step;
    x->changes = 0;
    return true;
}

uint32_t dec_seekmap_changes(void)
{
    return s_info.format == DEC_FMT_MP3 ? u.mp3.changes : 0;
}

/* ---- open ------------------------------------------------------------------- */

bool dec_open(const char *path, dec_info_t *info)
{
    memset(&s_info, 0, sizeof s_info);
    s_frames_out = 0;
    s_trim_delay = 0;
    s_trim_total = 0;
    s_abs_frame  = 0;

    s_err = "Unsupported file";
    s_he = false;
    s_info.format = dec_format_from_path(path);
    if (s_info.format == DEC_FMT_UNKNOWN || s_info.format == DEC_FMT_DSD)
        return false;                       /* DSD goes through dsd.c     */

    if (f_open(&s_fil, path, FA_READ) != FR_OK) { s_err = "Can't open file"; return false; }
    s_fil_open = true;

    switch (s_info.format) {
    case DEC_FMT_MP3: {
        if (!drmp3_init(&u.mp3.d, (drmp3_read_proc)file_read, mp3_seek,
                        mp3_tell, NULL, NULL, NULL))
            { s_err = "Damaged MP3"; goto fail; }
        /* 3.1.0: dr_mp3 0.7.3 sets streamCursor back to the end of a
         * Xing/Info frame while its buffer still holds the 64 KB read past
         * it - from then on its byte position is 64 KB low (and the ID3v1
         * clamp is off by as much). The file position is the truth.       */
        u.mp3.d.streamCursor = (drmp3_uint64)f_tell(&s_fil);
        s_info.sample_rate = u.mp3.d.sampleRate;
        s_info.channels    = (uint8_t)u.mp3.d.channels;
        /* 3.1.0: no whole-file scan (see mp3_state_t)                    */
        mp3_geometry();
        if (u.mp3.total && s_info.sample_rate) {
            uint64_t t = u.mp3.total;
            uint32_t trim = u.mp3.d.delayInPCMFrames + u.mp3.d.paddingInPCMFrames;
            if (t > trim) t -= trim;
            s_info.duration_ms = (uint32_t)(t * 1000u / s_info.sample_rate);
        }
        break;
    }
    case DEC_FMT_FLAC:
        u.flac = drflac_open((drflac_read_proc)file_read, flac_seek,
                             flac_tell, NULL, NULL);
        if (!u.flac) { s_err = "Damaged FLAC or too big for memory"; goto fail; }
        s_info.sample_rate = u.flac->sampleRate;
        s_info.channels    = u.flac->channels;
        if (u.flac->totalPCMFrameCount)
            s_info.duration_ms = (uint32_t)(u.flac->totalPCMFrameCount *
                                            1000u / u.flac->sampleRate);
        break;

    case DEC_FMT_WAV:
        if (!wav_open()) { s_err = "Unsupported WAV"; goto fail; }
        break;

    case DEC_FMT_M4A: {
        memset(&u.aac, 0, sizeof u.aac);
        u.aac.is_m4a = true;
        mp4_err_t me = mp4idx_open(&u.aac.idx, path);
        if (me != MP4_OK) { s_err = mp4idx_err_text(me); goto fail; }
        mp4idx_t *x = &u.aac.idx;
        u.aac.hdec = AACInitDecoder();
        if (!u.aac.hdec) { s_err = "Out of memory"; goto fail; }
        /* Configure raw-block decoding from the DSI (AudioSpecificConfig:
         * 5 bit object type, 4 bit rate index, 4 bit channel config). The
         * DSI carries the *core* rate - for HE-AAC the stsd rate may
         * already be the doubled SBR rate.                               */
        static const int k_aac_rates[13] = { 96000, 88200, 64000, 48000,
            44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
        AACFrameInfo fi = { 0 };
        fi.sampRateCore = (int)x->samplerate;
        fi.nChans       = x->channels ? (int)x->channels : 2;
        fi.profile      = AAC_PROFILE_LC;
        fi.bitsPerSample = 16;
        if (x->dsi_len >= 2) {
            unsigned idx = ((x->dsi[0] & 0x07u) << 1) | (x->dsi[1] >> 7);
            unsigned chc = (x->dsi[1] >> 3) & 0x0Fu;
            if (idx < 13) fi.sampRateCore = k_aac_rates[idx];
            if (chc >= 1 && chc <= 2) fi.nChans = (int)chc;
        }
        /* 3.0.0: the ~50 KB SBR state only for HE-AAC. Explicit HE-AAC
         * (object type 5 / 29) is known from the DSI; implicit HE-AAC is
         * found by the first frame (below).                              */
        bool he = (x->aot == 5 || x->aot == 29);
        if (he && AACEnableSBR(u.aac.hdec) != 0) { s_err = "Out of memory"; goto fail; }
        if (AACSetRawBlockParams(u.aac.hdec, 0, &fi) != 0) { s_err = "Not AAC"; goto fail; }
        s_info.sample_rate = x->samplerate;
        s_info.channels    = (uint8_t)fi.nChans;
        /* 2.6.0: decode the first frame now so the reported rate is the
         * real output rate (HE-AAC/SBR doubles the stsd/core rate); its
         * PCM stays buffered for the first dec_read().                   */
        if (!aac_next_frame()) { s_err = "No audio frames"; goto fail; }
        if (!he && AACSBRSeen(u.aac.hdec)) {
            /* Implicit HE-AAC: SBR data in an AAC-LC stream. Allocate the
             * SBR state and decode the first frame again with it.        */
            if (AACEnableSBR(u.aac.hdec) == 0) {
                AACFlushCodec(u.aac.hdec);
                u.aac.pcm_avail = u.aac.pcm_pos = 0;
                if (!mp4idx_seek(x, 0) || !aac_next_frame()) { s_err = "No audio frames"; goto fail; }
            }
        }
        s_he = he || AACSBRSeen(u.aac.hdec);
        if (x->timescale)
            s_info.duration_ms = (uint32_t)(x->duration * 1000u / x->timescale);
        if (!s_probe) {
            mp4_gapless_info(x->trak_no, s_info.sample_rate);
            if (s_trim_total && s_info.sample_rate)
                s_info.duration_ms = (uint32_t)(s_trim_total * 1000u / s_info.sample_rate);
        }
        break;
    }
    case DEC_FMT_AAC:                       /* raw ADTS stream            */
        memset(&u.aac, 0, sizeof u.aac);
        u.aac.hdec = AACInitDecoder();
        if (!u.aac.hdec) goto fail;
        /* v2.3: decode the first frame now. v2.2 reported a placeholder
         * 44.1 kHz here and the player configured the DAC with it, so a
         * 48 kHz ADTS file played ~9 % slow. The decoded PCM stays in
         * pcmbuf and is the first thing dec_read() returns.              */
        s_info.channels = 2;
        if (!aac_next_frame()) { s_err = "Damaged AAC"; goto fail; }
        break;

    case DEC_FMT_OPUS: {
        memset(&u.opus, 0, sizeof u.opus);
        s_err = "Damaged Opus";
        if (!ogg_min_open(&u.opus.ogg, file_read, NULL)) goto fail;
        /* OpusHead: channel count @9, preskip @10-11 (LE)               */
        const uint8_t *head; uint32_t head_len;
        if (!ogg_min_first_packet(&u.opus.ogg, &head, &head_len) ||
            head_len < 19 || memcmp(head, "OpusHead", 8) != 0)
            goto fail;
        uint8_t ch = head[9];
        u.opus.preskip = (uint16_t)(head[10] | (head[11] << 8));
        u.opus.preskip_orig = u.opus.preskip;
        ogg_min_set_skip(&u.opus.ogg, file_skip);
        if (opus_decoder_get_size(2) > (int)sizeof u.opus.dec_mem) goto fail;
        u.opus.dec = (OpusDecoder *)u.opus.dec_mem;
        if (opus_decoder_init(u.opus.dec, 48000, ch >= 2 ? 2 : 1) != OPUS_OK)
            goto fail;
        ogg_min_skip_packet(&u.opus.ogg);   /* OpusTags                   */
        s_info.sample_rate = 48000;         /* opus always decodes @48 k  */
        s_info.channels    = ch >= 2 ? 2 : 1;
        s_info.duration_ms = ogg_min_duration_ms(&u.opus.ogg, 48000);
        break;
    }
    default:
        goto fail;
    }

    *info = s_info;
    return true;

fail:
    dec_close();
    return false;
}

/* ---- read ------------------------------------------------------------------- */

/* Decode the next AAC frame into pcmbuf (updates rate/channels from the
 * frame header). false = end of stream.                                  */
static bool aac_next_frame(void)
{
    for (int tries = 0; tries < 1024; tries++) {
        /* refill the compressed buffer                                   */
        if (u.aac.is_m4a) {
            uint64_t off;
            uint32_t sz;
            if (!mp4idx_next(&u.aac.idx, &off, &sz) || sz > sizeof u.aac.inbuf) return false;
            UINT br;
            if (f_lseek(&s_fil, (FSIZE_t)off) != FR_OK) return false;
            if (f_read(&s_fil, u.aac.inbuf, sz, &br) != FR_OK || br != sz) return false;
            u.aac.in_fill = (int)sz;
        } else {
            /* ADTS: keep the buffer topped up, let Helix find sync       */
            int space = (int)sizeof u.aac.inbuf - u.aac.in_fill;
            if (space > 0) {
                UINT br = 0;
                f_read(&s_fil, u.aac.inbuf + u.aac.in_fill, (UINT)space, &br);
                u.aac.in_fill += (int)br;
            }
            if (u.aac.in_fill == 0) return false;
        }
        uint8_t *inptr = u.aac.inbuf;
        int      left  = u.aac.in_fill;
        int err = AACDecode(u.aac.hdec, &inptr, &left, u.aac.pcmbuf);
        if (err) {
            if (!u.aac.is_m4a) u.aac.in_fill = 0;   /* resync on next fill  */
            continue;                               /* m4a: drop the sample */
        }
        memmove(u.aac.inbuf, inptr, (size_t)left);
        u.aac.in_fill = left;

        AACFrameInfo fi;
        AACGetLastFrameInfo(u.aac.hdec, &fi);
        if (fi.sampRateOut > 0) s_info.sample_rate = (uint32_t)fi.sampRateOut;
        if (fi.nChans > 0)      s_info.channels    = (uint8_t)fi.nChans;
        u.aac.pcm_avail    = fi.outputSamps;
        u.aac.pcm_pos      = 0;
        return true;
    }
    return false;
}

static uint32_t read_aac(int32_t *pcm, uint32_t max_frames)
{
    uint32_t done = 0;
    while (done < max_frames) {
        /* drain decoded PCM first                                        */
        if (u.aac.pcm_avail > u.aac.pcm_pos) {
            uint8_t ch = s_info.channels ? s_info.channels : 2;
            uint32_t have = (uint32_t)(u.aac.pcm_avail - u.aac.pcm_pos) / ch;
            uint32_t take = (max_frames - done) < have
                          ? (max_frames - done) : have;
            emit_s16(pcm + done * 2, &u.aac.pcmbuf[u.aac.pcm_pos], take, ch);
            u.aac.pcm_pos += (int)(take * ch);
            done += take;
            if (!take) u.aac.pcm_pos = u.aac.pcm_avail;
            continue;
        }
        if (!aac_next_frame()) break;
    }
    return done;
}

/* ADTS has no index: walk the 7-byte frame headers from the start of the
 * file (cheap - no decoding) until the requested time is reached.       */
static bool adts_seek_ms(uint32_t ms, uint64_t *frame_out)
{
    static const uint32_t k_rates[13] = { 96000, 88200, 64000, 48000, 44100,
        32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    uint8_t h[10];
    UINT br;
    FSIZE_t pos = 0, size = f_size(&s_fil);
    if (f_lseek(&s_fil, 0) != FR_OK) return false;
    if (f_read(&s_fil, h, 10, &br) == FR_OK && br == 10 && !memcmp(h, "ID3", 3))
        pos = 10u + (((uint32_t)(h[6] & 0x7F) << 21) | ((h[7] & 0x7F) << 14) |
                     ((h[8] & 0x7F) << 7) | (h[9] & 0x7F));
    const uint64_t target_us = (uint64_t)ms * 1000u;
    uint64_t elapsed_us = 0;
    uint32_t resync = 0;
    while (elapsed_us < target_us && pos + 7u <= size) {
        if (f_lseek(&s_fil, pos) != FR_OK) return false;
        if (f_read(&s_fil, h, 7, &br) != FR_OK || br < 7) break;
        unsigned sfi = (h[2] >> 2) & 0x0Fu;
        unsigned len = ((unsigned)(h[3] & 0x03) << 11) | ((unsigned)h[4] << 3) | (h[5] >> 5);
        if (h[0] != 0xFF || (h[1] & 0xF0) != 0xF0 || sfi >= 13 || len < 7) {
            if (++resync > 65536u) return false;   /* not ADTS after all   */
            pos++;
            continue;
        }
        unsigned blocks = (h[6] & 0x03u) + 1u;
        elapsed_us += (uint64_t)1024u * blocks * 1000000u / k_rates[sfi];
        pos += len;
    }
    if (f_lseek(&s_fil, pos) != FR_OK) return false;
    u.aac.in_fill = 0;
    u.aac.pcm_avail = u.aac.pcm_pos = 0;
    *frame_out = elapsed_us * s_info.sample_rate / 1000000u;
    return true;
}

/* M4A with gapless trimming: drop the priming frames, stop at the
 * original length.                                                       */
static uint32_t read_m4a_trimmed(int32_t *pcm, uint32_t max_frames)
{
    uint32_t done = 0;
    while (done < max_frames) {
        if (s_trim_total && s_abs_frame >= (uint64_t)s_trim_delay + s_trim_total)
            break;                                       /* end padding    */
        uint32_t want = max_frames - done;
        uint32_t got = read_aac(pcm + done * 2, want);
        if (!got) break;
        uint64_t a0 = s_abs_frame;
        s_abs_frame += got;
        /* leading priming                                                */
        uint32_t skip = 0;
        if (a0 < s_trim_delay) {
            uint64_t d = s_trim_delay - a0;
            skip = d >= got ? got : (uint32_t)d;
        }
        /* trailing padding                                               */
        uint32_t keep_end = got;
        if (s_trim_total) {
            uint64_t end = (uint64_t)s_trim_delay + s_trim_total;
            if (a0 + got > end) keep_end = end > a0 ? (uint32_t)(end - a0) : 0;
        }
        if (keep_end <= skip) continue;
        uint32_t keep = keep_end - skip;
        if (skip) memmove(pcm + done * 2, pcm + (done + skip) * 2,
                          keep * 2 * sizeof(int32_t));
        done += keep;
    }
    return done;
}

static uint32_t read_opus(int32_t *pcm, uint32_t max_frames)
{
    uint32_t done = 0;
    uint8_t  ch = s_info.channels;
    while (done < max_frames) {
        if (u.opus.pcm_avail > u.opus.pcm_pos) {
            uint32_t have = (uint32_t)(u.opus.pcm_avail - u.opus.pcm_pos) / ch;
            uint32_t take = (max_frames - done) < have
                          ? (max_frames - done) : have;
            emit_s16(pcm + done * 2, &u.opus.pcmbuf[u.opus.pcm_pos], take, ch);
            u.opus.pcm_pos += (int)(take * ch);
            done += take;
            continue;
        }
        const uint8_t *pkt; uint32_t pkt_len;
        if (!ogg_min_next_packet(&u.opus.ogg, &pkt, &pkt_len)) break;
        int n = opus_decode(u.opus.dec, pkt, (opus_int32)pkt_len,
                            u.opus.pcmbuf, 5760, 0);
        if (n <= 0) continue;
        int skip = 0;
        if (u.opus.preskip) {              /* drop encoder priming        */
            skip = (n < u.opus.preskip) ? n : u.opus.preskip;
            u.opus.preskip = (uint16_t)(u.opus.preskip - skip);
        }
        u.opus.pcm_pos   = skip * ch;
        u.opus.pcm_avail = n * ch;
    }
    return done;
}

uint32_t dec_read(int32_t *pcm, uint32_t max_frames)
{
    uint32_t n = 0;
    switch (s_info.format) {
    case DEC_FMT_MP3: {
        /* dr_mp3 float -> 32-bit slots, rounded, saturated               */
        float *tmp = s_scratch.f;
        const uint8_t ch = (uint8_t)u.mp3.d.channels;
        drmp3 *m = &u.mp3.d;
        while (n < max_frames) {
            uint32_t want = max_frames - n;
            /* 3.1.0: stop at MP3 frame ends, and note each frame start in
             * the seek map as it goes by (it keeps only one per step).    */
            if (m->pcmFramesRemainingInMP3Frame) {
                if (want > m->pcmFramesRemainingInMP3Frame) want = m->pcmFramesRemainingInMP3Frame;
            } else {
                mp3_map_note(m->streamCursor - m->dataSize, m->currentPCMFrame);
                mp3_recent_note(m->streamCursor - m->dataSize, m->currentPCMFrame);
                if (want > u.mp3.spf) want = u.mp3.spf;
            }
            if (want > 1152) want = 1152;
            drmp3_uint64 got = drmp3_read_pcm_frames_f32(m, want, tmp);
            if (!got) break;
            for (uint32_t i = 0; i < got; i++) {
                float l = tmp[i * ch], r = (ch >= 2) ? tmp[i * ch + 1] : l;
                pcm[(n + i) * 2]     = f32_to_s32(l);
                pcm[(n + i) * 2 + 1] = f32_to_s32(r);
            }
            n += (uint32_t)got;
        }
        break;
    }
    case DEC_FMT_FLAC: {
        drflac_int32 *tmp = s_scratch.fl;
        while (n < max_frames) {
            uint32_t want = max_frames - n;
            if (want > 1024) want = 1024;
            drflac_uint64 got =
                drflac_read_pcm_frames_s32(u.flac, want, tmp);
            if (!got) break;
            /* dr_flac s32 output is already left-justified 32-bit        */
            for (uint32_t i = 0; i < got; i++) {
                int32_t l = tmp[i * u.flac->channels];
                int32_t r = (u.flac->channels >= 2)
                          ? tmp[i * u.flac->channels + 1] : l;
                pcm[(n + i) * 2]     = l;
                pcm[(n + i) * 2 + 1] = r;
            }
            n += (uint32_t)got;
        }
        break;
    }
    case DEC_FMT_WAV:
        n = wav_read(pcm, max_frames);
        break;
    case DEC_FMT_M4A:
        n = read_m4a_trimmed(pcm, max_frames);
        break;
    case DEC_FMT_AAC:  n = read_aac(pcm, max_frames);  break;
    case DEC_FMT_OPUS: n = read_opus(pcm, max_frames); break;
    default: break;
    }
    s_frames_out += n;
    return n;
}

/* ---- seek / tell -------------------------------------------------------------- */

bool dec_seek_ms(uint32_t ms)
{
    uint64_t frame = (uint64_t)ms * s_info.sample_rate / 1000u;
    bool ok = false;
    switch (s_info.format) {
    case DEC_FMT_MP3:  ok = mp3_seek_to(&frame);                        break;   /* 3.1.0 */
    case DEC_FMT_FLAC: ok = drflac_seek_to_pcm_frame(u.flac, frame);     break;
    case DEC_FMT_WAV:
        if (frame > u.wav.frames) frame = u.wav.frames;
        ok = f_lseek(&s_fil, (FSIZE_t)(u.wav.data_off + frame * u.wav.block)) == FR_OK;
        if (ok) u.wav.pos = frame;
        break;
    case DEC_FMT_M4A: {
        /* 3.0.0: time -> frame through the track's timestamps (stts, read
         * from the card), so variable frame durations and HE-AAC map
         * exactly. The priming offset is added; whole frames below the
         * target are decoded and dropped so the seek is sample-accurate. */
        mp4idx_t *x = &u.aac.idx;
        uint32_t ts = x->timescale ? x->timescale : s_info.sample_rate;
        if (!ts || !s_info.sample_rate) break;
        uint64_t absf = frame + s_trim_delay;
        uint32_t si = mp4idx_sample_at(x, absf * ts / s_info.sample_rate);
        if (si) si--;              /* one frame of pre-roll: AAC overlap-adds
                                    * each frame with the one before, so the
                                    * first frame after a cold seek is wrong */
        if (!mp4idx_seek(x, si)) break;
        u.aac.pcm_avail = u.aac.pcm_pos = 0;
        s_abs_frame = mp4idx_time_of(x, si) * s_info.sample_rate / ts;
        if (absf > s_abs_frame) {
            int32_t *junk = s_scratch.i;
            uint64_t left = absf - s_abs_frame;
            while (left) {
                uint32_t k = left > 1024 ? 1024 : (uint32_t)left;
                uint32_t got = read_aac(junk, k);
                if (!got) break;
                s_abs_frame += got;
                left -= got;
            }
        }
        ok = true;
        break;
    }
    case DEC_FMT_AAC:
        ok = adts_seek_ms(ms, &frame);
        break;
    case DEC_FMT_OPUS: {
        /* Re-read from the start (Ogg has no index), jump page by page to
         * the target granule, reset the decoder state.                   */
        if (f_lseek(&s_fil, 0) != FR_OK) break;
        if (!ogg_min_open(&u.opus.ogg, file_read, NULL)) break;
        ogg_min_set_skip(&u.opus.ogg, file_skip);
        ogg_min_skip_packet(&u.opus.ogg);      /* OpusHead                */
        ogg_min_skip_packet(&u.opus.ogg);      /* OpusTags                */
        uint64_t start = 0;
        if (!ogg_min_seek_granule(&u.opus.ogg, frame + u.opus.preskip_orig, &start))
            break;
        opus_decoder_ctl(u.opus.dec, OPUS_RESET_STATE);
        u.opus.pcm_avail = u.opus.pcm_pos = 0;
        u.opus.preskip = 0;
        frame = start > u.opus.preskip_orig ? start - u.opus.preskip_orig : 0;
        ok = true;
        break;
    }
    default: break;
    }
    if (ok) s_frames_out = frame;
    return ok;
}

bool dec_probe(const char *path)
{
    dec_info_t info;
    s_probe = true;
    bool ok = dec_open(path, &info);
    if (ok) dec_close();
    s_probe = false;
    return ok;
}

const char *dec_last_error(void) { return s_err; }
bool        dec_last_was_he(void) { return s_he; }

uint32_t dec_tell_ms(void)
{
    if (!s_info.sample_rate) return 0;
    return (uint32_t)(s_frames_out * 1000u / s_info.sample_rate);
}

void dec_close(void)
{
    switch (s_info.format) {
    case DEC_FMT_MP3:  drmp3_uninit(&u.mp3.d);                     break;
    case DEC_FMT_FLAC: if (u.flac) drflac_close(u.flac);         break;
    case DEC_FMT_M4A:  mp4idx_close(&u.aac.idx);                 /* falls through */
    case DEC_FMT_AAC:  if (u.aac.hdec) AACFreeDecoder(u.aac.hdec); break;
    case DEC_FMT_OPUS: ogg_min_close(&u.opus.ogg);               break;
    default: break;
    }
    if (s_fil_open) { f_close(&s_fil); s_fil_open = false; }
    s_info.format = DEC_FMT_UNKNOWN;
}
