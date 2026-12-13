/**
 * @file    textx.c
 * @brief   Non-ASCII text: glyph file generation and lookup (see textx.h).
 */
#include "textx.h"
#include "settings.h"
#include "usb_app.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define GLYPHS_TMP   "0:/.eplayer/glyphs.tmp"
#define PACK_TMP     "0:/.eplayer/fontpack.tmp"
#define FW_DIR       "0:/Firmware"
#define HDR_SIZE     32u
#define REC_MAX      1024u                 /* bytes of one glyph record    */
#define BUNDLE_MAGIC "EPLYFONTPACK"        /* tools/bundle_update.py       */

typedef struct {
    char     magic[4];
    uint16_t version;
    uint8_t  n_sizes, rsv;
    uint32_t count, index_off, data_off;
    uint8_t  height[8];
    uint32_t id;
} hdr_t;
_Static_assert(sizeof(hdr_t) == HDR_SIZE, "glyph file header");

typedef struct {                           /* last 32 bytes of a bundle    */
    char     magic[12];
    uint32_t image_len, pack_off, pack_len, pack_id, rsv;
} trailer_t;
_Static_assert(sizeof(trailer_t) == 32, "bundle trailer");

static const font_t *const k_fonts[8] = {
    &font_ui11, &font_ui14, &font_ui16b, &font_ui17,
    &font_ui18b, &font_ui19b, &font_ui21, &font_ui23b,
};

static int font_index(const font_t *f)
{
    for (int i = 0; i < 8; i++) if (k_fonts[i] == f) return i;
    return -1;
}

/* ==== lookup ============================================================= */

#define SLOTS     48u
#define SLOT_BITS 112u                     /* 4 bytes x 28 rows            */
typedef struct {
    uint32_t cp, age;
    uint8_t  fi, w, adv, ok;
    uint8_t  bits[SLOT_BITS];
} slot_t;

static slot_t   s_slot[SLOTS];
static uint32_t s_age;
static FIL      s_gf;
static bool     s_gf_open;
static uint32_t s_fail_seq = 0xFFFFFFFFu;  /* mount the open failed on     */
static hdr_t    s_h;

void textx_close(void)
{
    if (s_gf_open) f_close(&s_gf);
    s_gf_open = false;
    s_fail_seq = 0xFFFFFFFFu;
    memset(s_slot, 0, sizeof s_slot);
}

static bool rd_at(FIL *f, uint32_t off, void *buf, uint32_t n)
{
    UINT br;
    return f_lseek(f, off) == FR_OK && f_read(f, buf, n, &br) == FR_OK && br == n;
}

static bool gf_open(void)
{
    if (s_gf_open) return true;
    if (!settings_mounted() || usb_app_storage_owned()) return false;
    if (s_fail_seq == settings_mount_seq()) return false;      /* tried   */
    if (f_open(&s_gf, TEXTX_GLYPHS, FA_READ) != FR_OK) {
        s_fail_seq = settings_mount_seq();
        return false;
    }
    if (!rd_at(&s_gf, 0, &s_h, sizeof s_h) || memcmp(s_h.magic, "EGP1", 4) || s_h.n_sizes != 8) {
        f_close(&s_gf);
        s_fail_seq = settings_mount_seq();
        return false;
    }
    s_gf_open = true;
    return true;
}

static bool load(slot_t *sl, int fi, uint32_t cp)
{
    if (!gf_open() || s_h.height[fi] != k_fonts[fi]->height) return false;
    uint32_t lo = 0, hi = s_h.count;
    uint32_t e[2];
    while (lo < hi) {                        /* binary search the index    */
        uint32_t mid = (lo + hi) / 2;
        if (!rd_at(&s_gf, s_h.index_off + mid * 8u, e, 8)) return false;
        if (e[0] < cp) lo = mid + 1;
        else if (e[0] > cp) hi = mid;
        else {
            uint16_t sub[8];
            uint32_t rec = s_h.data_off + e[1];
            uint8_t wa[2];
            if (!rd_at(&s_gf, rec, sub, sizeof sub) ||
                !rd_at(&s_gf, rec + sub[fi], wa, 2)) return false;
            uint32_t n = ((wa[0] + 7u) / 8u) * s_h.height[fi];
            if (!wa[0] || n > SLOT_BITS) return false;
            if (!rd_at(&s_gf, rec + sub[fi] + 2u, sl->bits, n)) return false;
            sl->w = wa[0];
            sl->adv = wa[1];
            return true;
        }
    }
    return false;
}

bool textx_glyph(const font_t *f, uint32_t cp, gfx_xglyph_t *out)
{
    int fi = font_index(f);
    if (fi < 0) return false;
    slot_t *victim = &s_slot[0];
    for (uint32_t i = 0; i < SLOTS; i++) {
        slot_t *sl = &s_slot[i];
        if (sl->cp == cp && sl->fi == fi && sl->age) {
            sl->age = ++s_age;
            if (!sl->ok) return false;           /* known missing          */
            out->width = sl->w; out->advance = sl->adv; out->bits = sl->bits;
            return true;
        }
        if (sl->age < victim->age) victim = sl;
    }
    if (!settings_mounted() || usb_app_storage_owned()) return false;
    victim->cp = cp;
    victim->fi = (uint8_t)fi;
    victim->age = ++s_age;
    victim->ok = load(victim, fi, cp);
    if (!victim->ok) {
        /* Not cached as missing when the file couldn't be read at all:
         * the card may come back.                                        */
        if (!s_gf_open) victim->age = 0;
        return false;
    }
    out->width = victim->w; out->advance = victim->adv; out->bits = victim->bits;
    return true;
}

/* ==== generation ========================================================== */

typedef enum { G_IDLE, G_FIND, G_EXTRACT, G_COUNT, G_COPY, G_DONE } gstate_t;

static gstate_t  s_g;
static uint32_t *s_set;                    /* BMP bitset, 8 KB              */
static FIL       s_in, s_out;
static bool      s_in_open, s_out_open;
static hdr_t     s_ph;                      /* pack header                   */
static uint32_t  s_i, s_n, s_matched, s_missing, s_written;
static uint32_t  s_out_off, s_pack_end;
static uint32_t *s_index;                   /* out index (cp, off) pairs     */
static uint8_t  *s_buf;                     /* REC_MAX / copy buffer         */
static trailer_t s_tr;
static uint32_t  s_copied;
static uint32_t  s_blk_base = 0xFFFFFFFFu;  /* pack index block cache        */
static uint32_t  s_blk[128];                /* 64 entries                    */

bool textx_gen_begin(void)
{
    textx_gen_end();
    s_set = calloc(2048, sizeof(uint32_t));
    s_buf = malloc(4096);
    s_g = s_set && s_buf ? G_FIND : G_IDLE;
    s_written = s_missing = 0;
    return s_g != G_IDLE;
}

void textx_gen_add(const char *s)
{
    if (!s_set || !s) return;
    while (*s) {
        uint32_t cp = gfx_utf8_next(&s);
        if (cp >= 0x80 && cp < 0x10000) s_set[cp >> 5] |= 1u << (cp & 31);
    }
}

static void gen_close_files(void)
{
    if (s_in_open) f_close(&s_in);
    if (s_out_open) f_close(&s_out);
    s_in_open = s_out_open = false;
}

void textx_gen_end(void)
{
    gen_close_files();
    free(s_set);   s_set = NULL;
    free(s_buf);   s_buf = NULL;
    free(s_index); s_index = NULL;
    s_g = G_IDLE;
    s_blk_base = 0xFFFFFFFFu;
}

uint32_t textx_gen_count(void)   { return s_written; }
uint32_t textx_gen_missing(void) { return s_missing; }

static bool in_set(uint32_t cp)
{
    return cp < 0x10000 && (s_set[cp >> 5] & (1u << (cp & 31)));
}

/* Pack index entry i (block-cached).                                      */
static bool pack_entry(uint32_t i, uint32_t *cp, uint32_t *off)
{
    uint32_t b = i & ~63u;
    if (b != s_blk_base) {
        uint32_t n = s_ph.count - b;
        if (n > 64) n = 64;
        if (!rd_at(&s_in, s_ph.index_off + b * 8u, s_blk, n * 8u)) return false;
        s_blk_base = b;
    }
    *cp  = s_blk[(i - b) * 2];
    *off = s_blk[(i - b) * 2 + 1];
    return true;
}

static bool open_pack(void)
{
    if (f_open(&s_in, TEXTX_PACK, FA_READ) != FR_OK) return false;
    s_in_open = true;
    s_blk_base = 0xFFFFFFFFu;
    if (!rd_at(&s_in, 0, &s_ph, sizeof s_ph) || memcmp(s_ph.magic, "EGP1", 4) ||
        s_ph.n_sizes != 8) { gen_close_files(); return false; }
    s_pack_end = (uint32_t)f_size(&s_in);
    return true;
}

/* A firmware update file in /Firmware with a font pack appended.          */
static bool find_bundle(char *path, uint32_t len)
{
    DIR d;
    FILINFO fi;
    bool found = false;
    if (f_opendir(&d, FW_DIR) != FR_OK) return false;
    while (!found && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fattrib & AM_DIR || fi.fsize < 1024 + sizeof s_tr) continue;
        const char *dot = strrchr(fi.fname, '.');
        if (!dot || strcasecmp(dot, ".bin")) continue;
        if (strlen(fi.fname) + sizeof FW_DIR + 2 > len) continue;
        strcpy(path, FW_DIR "/");
        strcat(path, fi.fname);
        FIL f;
        if (f_open(&f, path, FA_READ) != FR_OK) continue;
        found = rd_at(&f, (uint32_t)fi.fsize - sizeof s_tr, &s_tr, sizeof s_tr) &&
                !memcmp(s_tr.magic, BUNDLE_MAGIC, 12) &&
                (uint64_t)s_tr.pack_off + s_tr.pack_len <= fi.fsize;
        f_close(&f);
    }
    f_closedir(&d);
    return found;
}

int textx_gen_step(uint32_t budget_ms)
{
    uint32_t t0 = HAL_GetTick();
    switch (s_g) {
    case G_IDLE:
        return 1;

    case G_FIND: {
        /* Keep the pack on the card in step with the newest bundle.      */
        char path[96];
        bool have = open_pack();
        uint32_t have_id = have ? s_ph.id : 0;
        gen_close_files();
        if (find_bundle(path, sizeof path) && (!have || have_id != s_tr.pack_id)) {
            if (f_open(&s_in, path, FA_READ) != FR_OK) { s_g = G_COUNT; return 0; }
            s_in_open = true;
            if (f_lseek(&s_in, s_tr.pack_off) != FR_OK) { gen_close_files(); s_g = G_COUNT; return 0; }
            if (f_open(&s_out, PACK_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
                gen_close_files(); s_g = G_COUNT; return 0;
            }
            s_out_open = true;
            s_copied = 0;
            s_g = G_EXTRACT;
            return 0;
        }
        s_g = G_COUNT;
        return 0;
    }

    case G_EXTRACT:
        while (s_copied < s_tr.pack_len && HAL_GetTick() - t0 < budget_ms) {
            UINT n = s_tr.pack_len - s_copied > 4096u ? 4096u : s_tr.pack_len - s_copied, br, bw;
            if (f_read(&s_in, s_buf, n, &br) != FR_OK || br != n ||
                f_write(&s_out, s_buf, n, &bw) != FR_OK || bw != n) {
                gen_close_files();
                f_unlink(PACK_TMP);
                s_g = G_COUNT;                     /* try the old pack     */
                return 0;
            }
            s_copied += n;
        }
        if (s_copied < s_tr.pack_len) return 0;
        gen_close_files();
        f_unlink(TEXTX_PACK);
        f_rename(PACK_TMP, TEXTX_PACK);
        s_g = G_COUNT;
        return 0;

    case G_COUNT: {
        if (!open_pack()) { textx_gen_end(); return 1; }   /* no pack: '?' */
        s_matched = 0;
        uint32_t cp, off, want = 0;
        for (uint32_t i = 0; i < s_ph.count; i++) {
            if (!pack_entry(i, &cp, &off)) { textx_gen_end(); return -1; }
            if (in_set(cp)) s_matched++;
        }
        for (uint32_t w = 0; w < 2048; w++) want += (uint32_t)__builtin_popcount(s_set[w]);
        s_missing = want - s_matched;
        s_index = malloc((s_matched ? s_matched : 1) * 8u);
        if (!s_index || f_open(&s_out, GLYPHS_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
            textx_gen_end();
            return -1;
        }
        s_out_open = true;
        hdr_t h = s_ph;
        h.count = s_matched;
        h.index_off = HDR_SIZE;
        h.data_off = HDR_SIZE + s_matched * 8u;
        UINT bw;
        memset(s_buf, 0, 512);
        bool ok = f_write(&s_out, &h, sizeof h, &bw) == FR_OK && bw == sizeof h;
        for (uint32_t left = s_matched * 8u; ok && left; ) {   /* index slot */
            UINT n = left > 512 ? 512 : left;
            ok = f_write(&s_out, s_buf, n, &bw) == FR_OK && bw == n;
            left -= n;
        }
        if (!ok) { textx_gen_end(); f_unlink(GLYPHS_TMP); return -1; }
        s_i = s_n = s_out_off = 0;
        s_g = G_COPY;
        return 0;
    }

    case G_COPY:
        while (s_i < s_ph.count && HAL_GetTick() - t0 < budget_ms) {
            uint32_t cp, off, ncp, noff;
            if (!pack_entry(s_i, &cp, &off)) goto fail;
            if (!in_set(cp)) { s_i++; continue; }
            if (s_i + 1u < s_ph.count) { if (!pack_entry(s_i + 1u, &ncp, &noff)) goto fail; }
            else noff = s_pack_end - s_ph.data_off;
            uint32_t len = noff - off;
            UINT bw;
            if (len > REC_MAX || !rd_at(&s_in, s_ph.data_off + off, s_buf, len) ||
                f_write(&s_out, s_buf, len, &bw) != FR_OK || bw != len) goto fail;
            s_index[s_n * 2]     = cp;
            s_index[s_n * 2 + 1] = s_out_off;
            s_out_off += len;
            s_n++;
            s_i++;
        }
        if (s_i < s_ph.count) return 0;
        {
            UINT bw;
            if (f_lseek(&s_out, HDR_SIZE) != FR_OK ||
                f_write(&s_out, s_index, s_n * 8u, &bw) != FR_OK || bw != s_n * 8u) goto fail;
        }
        gen_close_files();
        textx_close();                             /* drop the old file   */
        f_unlink(TEXTX_GLYPHS);
        f_rename(GLYPHS_TMP, TEXTX_GLYPHS);
        s_written = s_n;
        s_g = G_DONE;
        return 1;

    case G_DONE:
        return 1;
    }
    return 1;

fail:
    textx_gen_end();
    f_unlink(GLYPHS_TMP);
    return -1;
}
