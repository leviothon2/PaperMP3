/**
 * @file    artcache.c
 * @brief   Album art cache (see artcache.h).
 */
#include "artcache.h"
#include "diag.h"
#include "ff.h"
#include "imgdec.h"
#include "stm32u5xx_hal.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LIB_NAME_CUT 55u                  /* library.c: LIB_NAME_MAX - 1   */
#define ART_PIX      (ART_SIZE * ART_SIZE)
#define F_ART_TMP    ARTCACHE_DIR "/build.tmp"

typedef struct {
    char     magic[4];                    /* "EPAR"                        */
    uint8_t  version, w, h, bpp;          /* 1, 130, 130, 8                */
    uint32_t key;
    uint32_t rsv;
} art_hdr_t;                              /* 16 bytes                      */
_Static_assert(sizeof(art_hdr_t) == 16, "art header");

static artcache_stats_t s_st;
const artcache_stats_t *artcache_stats(void) { return &s_st; }
void artcache_stats_reset(void) { memset(&s_st, 0, sizeof s_st); }

/* ---- keys -------------------------------------------------------------- */

static uint32_t fnv_step(uint32_t h, uint8_t c)
{
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c == '\\') c = '/';
    return (h ^ c) * 16777619u;
}

static uint32_t fnv_name(const char *s)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; s[i] && i < LIB_NAME_CUT; i++) h = fnv_step(h, (uint8_t)s[i]);
    return h;
}

/* The track's folder ("0:/Music/x/" and "/Music/x/" hash the same).      */
static uint32_t fnv_dir(const char *path)
{
    if (path[0] == '0' && path[1] == ':') path += 2;
    const char *end = NULL;
    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\') end = p;
    uint32_t h = 2166136261u ^ 0x44495221u;          /* "DIR!" salt       */
    for (const char *p = path; end && p < end; p++) h = fnv_step(h, (uint8_t)*p);
    return h;
}

uint32_t artcache_key(const char *artist, const char *album, const char *path)
{
    if (!album || !album[0] || !strcasecmp(album, "Unknown album"))
        return fnv_dir(path ? path : "");
    const char *a = (artist && artist[0]) ? artist : "Unknown artist";
    return (fnv_name(a) * 0x9E3779B1u) ^ fnv_name(album);
}

uint32_t artcache_key_for(const track_tags_t *t, const char *path)
{
    return artcache_key(t->albumartist[0] ? t->albumartist : t->artist, t->album, path);
}

static void art_path(char *out, uint32_t key)
{
    static const char hx[] = "0123456789ABCDEF";
    memcpy(out, ARTCACHE_DIR "/", sizeof ARTCACHE_DIR);
    char *p = out + sizeof ARTCACHE_DIR;
    for (int i = 7; i >= 0; i--) *p++ = hx[(key >> (i * 4)) & 15u];
    memcpy(p, ".gra", 5);
}

/* ---- playback ------------------------------------------------------------ */

bool artcache_exists(uint32_t key)
{
    char p[40];
    art_path(p, key);
    FILINFO fi;
    return f_stat(p, &fi) == FR_OK && fi.fsize == sizeof(art_hdr_t) + ART_PIX;
}

bool artcache_load(uint32_t key, uint8_t *out)
{
    uint32_t t0 = HAL_GetTick();
    uint32_t step = g_diag_step;
    diag_step(STEP_ART_LOAD);
    char p[40];
    art_path(p, key);
    FIL f;
    bool ok = false;
    if (f_open(&f, p, FA_READ) == FR_OK) {
        art_hdr_t h;
        UINT br;
        ok = f_read(&f, &h, sizeof h, &br) == FR_OK && br == sizeof h &&
             !memcmp(h.magic, "EPAR", 4) && h.version == 1 && h.w == ART_SIZE &&
             h.h == ART_SIZE && h.bpp == 8 && h.key == key &&
             f_read(&f, out, ART_PIX, &br) == FR_OK && br == ART_PIX;
        f_close(&f);
    }
    s_st.last_load_ms = HAL_GetTick() - t0;
    g_diag_step = step;
    return ok;
}

/* ---- build job ------------------------------------------------------------- */

/* Workspace (the library's build arena): per-target-pixel sums, then the
 * gray result. The decoders' own memory comes from the heap.             */
typedef struct {
    uint32_t acc[ART_PIX];
    uint8_t  out[ART_PIX];
} art_ws_t;

size_t artcache_workspace_bytes(void) { return sizeof(art_ws_t); }

#define MAX_SRC 9                           /* embedded + 8 folder files    */
static struct {
    bool     active;
    FIL      f;
    bool     f_open;
    uint32_t left;                          /* source bytes not yet read    */
    uint32_t key, t0;
    art_ws_t *ws;
    int      img_w, img_h;
    uint16_t cnt_x[ART_SIZE], cnt_y[ART_SIZE];
    uint8_t  nsrc;
    struct { uint32_t off, len; } src[MAX_SRC];
    char     path[MAX_SRC][300];            /* "" = the track itself        */
    char     track[300];
} J;

/* 2.9.1: an art job that never finished (crash, hang rescued by the reboot
 * keys) is remembered across the reset, so the next pass skips that album
 * instead of crashing on it again.                                        */
#define INFLIGHT_MAGIC 0x41525431u          /* "ART1"                       */
static struct { uint32_t magic, key; } s_inflight __attribute__((section(".noinit")));

uint32_t artcache_take_crashed(void)
{
    if (s_inflight.magic != INFLIGHT_MAGIC) return 0;
    s_inflight.magic = 0;
    return s_inflight.key ? s_inflight.key : 1u;
}

static void (*s_yield)(void);
static uint32_t s_yield_t;
void artcache_set_yield(void (*fn)(void)) { s_yield = fn; }
static void yield(void)
{
    if (s_yield && HAL_GetTick() - s_yield_t >= 25u) {
        uint32_t step = g_diag_step;
        s_yield();
        s_yield_t = HAL_GetTick();
        g_diag_step = step;
    }
}

void artcache_job_abort(void)
{
    if (J.f_open) f_close(&J.f);
    J.f_open = false;
    J.active = false;
    s_inflight.magic = 0;
}

static bool open_range(const char *path, uint32_t off, uint32_t len)
{
    if (J.f_open) { f_close(&J.f); J.f_open = false; }
    if (f_open(&J.f, path, FA_READ) != FR_OK) return false;
    J.f_open = true;
    if (!len) len = (uint32_t)f_size(&J.f);
    if (f_lseek(&J.f, off) != FR_OK) return false;
    J.left = len;
    return true;
}

static bool io_read(void *ctx, uint8_t *buf, uint32_t n, uint32_t *got)
{
    (void)ctx;
    if (n > J.left) n = J.left;
    UINT br = 0;
    if (n && f_read(&J.f, buf, n, &br) != FR_OK) return false;
    J.left -= br;
    *got = br;
    return true;
}

/* Box filter. Source column x covers target columns [x*A/w, (x+1)*A/w),
 * at least one: a cover smaller than the art (old 100 px thumbnails) is
 * enlarged instead of leaving white gaps. Same for rows.                 */
static void span(int i, int n, int *a, int *b)
{
    *a = (int)((uint32_t)i * ART_SIZE / (uint32_t)n);
    *b = (int)((uint32_t)(i + 1) * ART_SIZE / (uint32_t)n);
    if (*b <= *a) *b = *a + 1;
}

static bool io_begin(void *u, int w, int h)
{
    (void)u;
    if (w < 1 || h < 1) return false;
    J.img_w = w; J.img_h = h;
    memset(J.ws->acc, 0, sizeof J.ws->acc);
    memset(J.cnt_x, 0, sizeof J.cnt_x);
    memset(J.cnt_y, 0, sizeof J.cnt_y);
    int a, b;
    for (int x = 0; x < w; x++) { span(x, w, &a, &b); while (a < b) J.cnt_x[a++]++; }
    for (int y = 0; y < h; y++) { span(y, h, &a, &b); while (a < b) J.cnt_y[a++]++; }
    return true;
}

static void io_row(void *u, int y, int x0, int dx, const uint8_t *g, int n)
{
    (void)u;
    if (y < 0 || y >= J.img_h) return;
    int ya, yb;
    span(y, J.img_h, &ya, &yb);
    for (int ty = ya; ty < yb; ty++) {
        uint32_t *row = J.ws->acc + (uint32_t)ty * ART_SIZE;
        for (int i = 0, x = x0; i < n && x < J.img_w; i++, x += dx) {
            int xa, xb;
            span(x, J.img_w, &xa, &xb);
            while (xa < xb) row[xa++] += g[i];
        }
    }
}

static void *io_alloc(size_t n) { return malloc(n); }
static void io_release(void *p) { free(p); }

static const imgdec_io_t k_io = {
    io_read, NULL, io_begin, io_row, NULL, io_alloc, io_release, yield,
    ART_SIZE, ARTCACHE_COEF_BUDGET,
};

/* Decode source i into the workspace. The format is sniffed, not taken
 * from the tag or the file name.                                          */
static bool decode_src(int i)
{
    const char *p = J.path[i][0] ? J.path[i] : J.track;
    uint8_t sig[2];
    uint32_t got = 0;
    if (!open_range(p, J.src[i].off, J.src[i].len) || !io_read(NULL, sig, 2, &got) || got != 2)
        return false;
    if (!open_range(p, J.src[i].off, J.src[i].len)) return false;
    if (sig[0] == 0x89 && sig[1] == 'P') return imgdec_png(&k_io);
    if (sig[0] == 0xFF && sig[1] == 0xD8) return imgdec_jpeg(&k_io);
    return false;
}

bool artcache_job_start(const char *path, uint32_t key, bool try_folder,
                        void *ws, size_t ws_len)
{
    artcache_job_abort();
    if (!ws || ws_len < sizeof(art_ws_t)) return false;
    uint32_t step = g_diag_step;
    diag_step(STEP_ART_FIND);
    J.ws = ws;
    J.key = key;
    J.t0 = HAL_GetTick();
    J.nsrc = 0;
    strncpy(J.track, path, sizeof J.track - 1);
    J.track[sizeof J.track - 1] = '\0';
    static track_tags_t tg;
    tags_art_t loc;
    if (tags_read(path, &tg, &loc) && tg.has_art) {
        J.src[0].off = loc.off; J.src[0].len = loc.len; J.path[0][0] = '\0';
        J.nsrc = 1;
    }
    if (try_folder) {
        static const char *const names[] = { "cover", "folder", "front", "albumart" };
        static const char *const exts[] = { ".jpg", ".png" };
        const char *slash = strrchr(path, '/');
        size_t dl = slash ? (size_t)(slash - path + 1) : 0;
        for (unsigned n = 0; n < 4 && dl + 14 < sizeof J.path[0]; n++)
            for (unsigned e = 0; e < 2 && J.nsrc < MAX_SRC; e++) {
                char *q = J.path[J.nsrc];
                memcpy(q, path, dl);
                strcpy(q + dl, names[n]);
                strcat(q + dl, exts[e]);
                FILINFO fi;
                if (f_stat(q, &fi) != FR_OK || !fi.fsize) continue;
                J.src[J.nsrc].off = 0; J.src[J.nsrc].len = 0;
                J.nsrc++;
            }
    }
    g_diag_step = step;
    if (!J.nsrc) return false;
    J.active = true;
    s_inflight.key = key;
    s_inflight.magic = INFLIGHT_MAGIC;
    return true;
}

static bool finish(void)
{
    for (int ty = 0; ty < ART_SIZE; ty++)
        for (int tx = 0; tx < ART_SIZE; tx++) {
            uint32_t n = (uint32_t)J.cnt_x[tx] * J.cnt_y[ty];
            int i = ty * ART_SIZE + tx;
            J.ws->out[i] = n ? (uint8_t)(J.ws->acc[i] / n) : 0xFF;
        }
    diag_step(STEP_ART_WRITE);
    f_mkdir(ARTCACHE_DIR);
    art_hdr_t h = { { 'E', 'P', 'A', 'R' }, 1, ART_SIZE, ART_SIZE, 8, J.key, 0 };
    FIL f;
    if (f_open(&f, F_ART_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    UINT bw, bw2;
    bool ok = f_write(&f, &h, sizeof h, &bw) == FR_OK && bw == sizeof h &&
              f_write(&f, J.ws->out, ART_PIX, &bw2) == FR_OK && bw2 == ART_PIX;
    ok = f_close(&f) == FR_OK && ok;
    if (!ok) { f_unlink(F_ART_TMP); return false; }
    char dst[40];
    art_path(dst, J.key);
    f_unlink(dst);
    return f_rename(F_ART_TMP, dst) == FR_OK;
}

/* 2.9.1: one call decodes the whole cover (the library update has the
 * device to itself; the yield hook keeps the panel served meanwhile).    */
int artcache_job_step(uint32_t slice_ms)
{
    (void)slice_ms;
    if (!J.active) return -1;
    uint32_t step = g_diag_step;
    diag_step(STEP_ART_DECODE);
    s_yield_t = HAL_GetTick();
    bool ok = false;
    for (int i = 0; i < J.nsrc && !ok; i++) ok = decode_src(i);
    if (J.f_open) { f_close(&J.f); J.f_open = false; }
    ok = ok && finish();
    g_diag_step = step;
    s_st.last_decode_ms = HAL_GetTick() - J.t0;
    if (ok) s_st.written++; else s_st.failed++;
    artcache_job_abort();
    return ok ? 1 : -1;
}
