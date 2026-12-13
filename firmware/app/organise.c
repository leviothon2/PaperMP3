/**
 * @file    organise.c
 * @brief   Sort loose files in /Music into Artist/Album folders (organise.h).
 */
#include "organise.h"
#include "playlist.h"
#include "../audio/tags.h"
#include "../audio/decoder.h"
#include "../drivers/gfx.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MUSIC      "0:/Music"
#define LIST_TMP   "0:/.eplayer/organise.tmp"
#define MOVED      "0:/.eplayer/moved.txt"      /* old<TAB>new, this run   */
#define PL_DIR     "0:/Playlists"
#define PL_TMP     "0:/Playlists/~sort.tmp"
#define PATH_LIMIT 250u                           /* room for " (9)"        */

typedef enum { O_IDLE, O_LIST, O_MOVE, O_PL_INDEX, O_PL_FIX, O_DONE } ostate_t;

static ostate_t s_o;
static FIL      s_list, s_moved, s_bad;
static bool     s_list_open, s_moved_open, s_bad_open;
static uint32_t s_ok, s_fail;
static uint32_t (*s_ix)[2];                      /* (hash, offset) of moves  */
static uint32_t s_nix;
static DIR      s_pd;
static bool     s_pd_open;

/* ---- helpers ------------------------------------------------------------ */

static bool is_audio_name(const FILINFO *fi)
{
    return !(fi->fattrib & (AM_DIR | AM_HID | AM_SYS)) && fi->fname[0] != '.' &&
           dec_format_from_path(fi->fname) != DEC_FMT_UNKNOWN;
}

bool organise_needed(void)
{
    DIR d;
    FILINFO fi;
    bool found = false;
    if (f_opendir(&d, MUSIC) != FR_OK) return false;
    while (!found && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) found = is_audio_name(&fi);
    f_closedir(&d);
    return found;
}

/* A folder name from a tag: forbidden characters -> '_', whole UTF-8
 * characters only, at most max bytes, no leading spaces, no trailing dots
 * or spaces (Windows can't open those).                                 */
static void safe_name(char *dst, const char *src, uint32_t max)
{
    uint32_t o = 0;
    while (*src == ' ') src++;
    while (*src) {
        const char *p = src;
        uint32_t cp = gfx_utf8_next(&p);
        uint32_t len = (uint32_t)(p - src);
        if (o + len > max) break;
        if (cp < 0x20 || strchr("\\/:*?\"<>|", (int)cp) || cp == '?') {
            if (cp >= 0x20 || cp == '\t') dst[o++] = '_';
        } else {
            memcpy(dst + o, src, len);
            o += len;
        }
        src = p;
    }
    while (o && (dst[o - 1] == ' ' || dst[o - 1] == '.')) o--;
    dst[o] = '\0';
    if (!o) strcpy(dst, "Unknown");
}

/* Paths compare as the library does: no "0:", '\' = '/', no leading '/',
 * ASCII case-insensitive.                                                */
static const char *norm(const char *s)
{
    if (s[0] == '0' && s[1] == ':') s += 2;
    while (*s == '/' || *s == '\\') s++;
    return s;
}

static uint32_t hash_path(const char *s)
{
    uint32_t h = 2166136261u;
    for (s = norm(s); *s && *s != '\t' && *s != '\r' && *s != '\n'; s++) {
        uint8_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == '\\') c = '/';
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static bool same_path(const char *a, const char *b)
{
    a = norm(a); b = norm(b);
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x == '\t' || x == '\r' || x == '\n') x = 0;
        if (y == '\t' || y == '\r' || y == '\n') y = 0;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x == '\\') x = '/';
        if (y == '\\') y = '/';
        if (x != y) return false;
        if (!x) return true;
    }
}

static void note_bad(const char *why, const char *path)
{
    s_fail++;
    if (!s_bad_open) return;
    f_puts(why, &s_bad);
    f_putc('\t', &s_bad);
    f_puts(path, &s_bad);
    f_putc('\n', &s_bad);
}

static void close_all(void)
{
    if (s_list_open)  f_close(&s_list);
    if (s_moved_open) f_close(&s_moved);
    if (s_bad_open)   f_close(&s_bad);
    if (s_pd_open)    f_closedir(&s_pd);
    s_list_open = s_moved_open = s_bad_open = s_pd_open = false;
}

void organise_abort(void)
{
    close_all();
    free(s_ix);
    s_ix = NULL;
    s_o = O_IDLE;
}

void organise_counts(uint32_t *moved, uint32_t *failed)
{
    *moved = s_ok;
    *failed = s_fail;
}

bool organise_begin(void)
{
    organise_abort();
    s_ok = s_fail = 0;
    f_mkdir("0:/.eplayer");
    s_bad_open = f_open(&s_bad, ORGANISE_NOTSORTED, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    s_o = O_LIST;
    return true;
}

/* ---- one file ------------------------------------------------------------ */

static void move_one(const char *path)
{
    static track_tags_t tg;
    char a[68], b[68], dir1[96], dir2[176], dst[176 + PL_PATH_MAX + 16];
    const char *fname = strrchr(path, '/');
    fname = fname ? fname + 1 : path;

    memset(&tg, 0, sizeof tg);
    tags_read(path, &tg, NULL);
    const char *artist = tg.albumartist[0] ? tg.albumartist : tg.artist[0] ? tg.artist : "Unknown artist";
    const char *album  = tg.album[0] ? tg.album : "Unknown album";

    static const uint8_t k_lim[] = { 64, 40, 24, 12 };
    bool fits = false;
    for (unsigned i = 0; i < sizeof k_lim && !fits; i++) {
        safe_name(a, artist, k_lim[i]);
        safe_name(b, album, k_lim[i]);
        snprintf(dir1, sizeof dir1, MUSIC "/%s", a);
        snprintf(dir2, sizeof dir2, "%s/%s", dir1, b);
        fits = strlen(dir2) + 1 + strlen(fname) <= PATH_LIMIT;
    }
    if (!fits) { note_bad("Can't sort: name too long", path); return; }
    snprintf(dst, sizeof dst, "%s/%s", dir2, fname);

    FILINFO fi;
    if (f_stat(dst, &fi) == FR_OK) {               /* name taken: " (2)".. */
        const char *dot = strrchr(fname, '.');
        size_t stem = dot ? (size_t)(dot - fname) : strlen(fname);
        bool free_slot = false;
        for (int k = 2; k <= 9 && !free_slot; k++) {
            snprintf(dst, sizeof dst, "%s/%.*s (%d)%s", dir2, (int)stem, fname, k, dot ? dot : "");
            free_slot = f_stat(dst, &fi) != FR_OK;
        }
        if (!free_slot) { note_bad("Can't sort: name taken", path); return; }
    }
    FRESULT r1 = f_mkdir(dir1), r2 = f_mkdir(dir2);
    if ((r1 != FR_OK && r1 != FR_EXIST) || (r2 != FR_OK && r2 != FR_EXIST) ||
        f_rename(path, dst) != FR_OK) {
        note_bad("Can't sort: move failed", path);
        return;
    }
    s_ok++;
    if (s_moved_open) {
        f_puts(path, &s_moved);
        f_putc('\t', &s_moved);
        f_puts(dst, &s_moved);
        f_putc('\n', &s_moved);
    }
}

/* ---- playlists ----------------------------------------------------------- */

static int cmp_ix(const void *x, const void *y)
{
    const uint32_t *a = x, *b = y;
    return (a[0] > b[0]) - (a[0] < b[0]);
}

/* New path for a playlist line, or NULL.                                 */
static const char *moved_to(const char *line, char *buf, uint32_t len)
{
    uint32_t h = hash_path(line), lo = 0, hi = s_nix;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (s_ix[mid][0] < h) lo = mid + 1; else hi = mid;
    }
    for (; lo < s_nix && s_ix[lo][0] == h; lo++) {
        if (f_lseek(&s_moved, s_ix[lo][1]) != FR_OK || !f_gets(buf, (int)len, &s_moved)) continue;
        char *tab = strchr(buf, '\t');
        if (!tab || !same_path(buf, line)) continue;
        char *nl = strpbrk(tab + 1, "\r\n");
        if (nl) *nl = '\0';
        return tab + 1 + 2;                     /* without "0:" -> "/Music/..." */
    }
    return NULL;
}

static void fix_playlist(const char *name)
{
    char src[PL_PATH_MAX + 16], line[PL_PATH_MAX], buf[2 * PL_PATH_MAX + 8];
    snprintf(src, sizeof src, PL_DIR "/%s", name);
    FIL in, out;
    if (f_open(&in, src, FA_READ) != FR_OK) return;
    if (f_open(&out, PL_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { f_close(&in); return; }
    bool changed = false, ok = true;
    while (ok && f_gets(line, sizeof line, &in)) {
        const char *rep = NULL;
        if (line[0] && line[0] != '#' && line[0] != '\r' && line[0] != '\n')
            rep = moved_to(line, buf, sizeof buf);
        if (rep) {
            changed = true;
            ok = f_puts(rep, &out) >= 0 && f_putc('\n', &out) >= 0;
        } else {
            ok = f_puts(line, &out) >= 0;
        }
    }
    f_close(&in);
    ok = (f_close(&out) == FR_OK) && ok;
    if (changed && ok && f_unlink(src) == FR_OK) f_rename(PL_TMP, src);
    else f_unlink(PL_TMP);
}

/* ---- steps --------------------------------------------------------------- */

int organise_step(uint32_t budget_ms)
{
    uint32_t t0 = HAL_GetTick();
    switch (s_o) {
    case O_IDLE:
    case O_DONE:
        return 1;

    case O_LIST: {
        DIR d;
        FILINFO fi;
        if (f_open(&s_list, LIST_TMP, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) goto fail;
        s_list_open = true;
        if (f_opendir(&d, MUSIC) == FR_OK) {
            while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
                if (!is_audio_name(&fi)) continue;
                f_puts(MUSIC "/", &s_list);
                f_puts(fi.fname, &s_list);
                f_putc('\n', &s_list);
            }
            f_closedir(&d);
        }
        f_close(&s_list);
        s_list_open = false;
        if (f_open(&s_list, LIST_TMP, FA_READ) != FR_OK) goto fail;
        s_list_open = true;
        s_moved_open = f_open(&s_moved, MOVED, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
        s_o = O_MOVE;
        return 0;
    }

    case O_MOVE: {
        char path[PL_PATH_MAX];
        while (HAL_GetTick() - t0 < budget_ms) {
            if (!f_gets(path, sizeof path, &s_list)) {
                f_close(&s_list); s_list_open = false;
                f_unlink(LIST_TMP);
                if (s_moved_open) { f_close(&s_moved); s_moved_open = false; }
                s_o = s_ok ? O_PL_INDEX : O_DONE;
                return s_o == O_DONE ? (close_all(), 1) : 0;
            }
            char *nl = strpbrk(path, "\r\n");
            if (nl) *nl = '\0';
            if (path[0]) move_one(path);
        }
        return 0;
    }

    case O_PL_INDEX: {
        char line[2 * PL_PATH_MAX + 8];
        s_ix = malloc((size_t)s_ok * sizeof *s_ix);
        if (!s_ix || f_open(&s_moved, MOVED, FA_READ) != FR_OK) { close_all(); s_o = O_DONE; return 1; }
        s_moved_open = true;
        s_nix = 0;
        uint32_t off = 0;
        while (s_nix < s_ok && f_gets(line, sizeof line, &s_moved)) {
            s_ix[s_nix][0] = hash_path(line);
            s_ix[s_nix][1] = off;
            s_nix++;
            off = (uint32_t)f_tell(&s_moved);
        }
        qsort(s_ix, s_nix, sizeof *s_ix, cmp_ix);
        s_pd_open = f_opendir(&s_pd, PL_DIR) == FR_OK;
        s_o = O_PL_FIX;
        return 0;
    }

    case O_PL_FIX: {
        FILINFO fi;
        while (s_pd_open && HAL_GetTick() - t0 < budget_ms) {
            if (f_readdir(&s_pd, &fi) != FR_OK || !fi.fname[0]) break;
            if (fi.fattrib & (AM_DIR | AM_HID | AM_SYS) || fi.fname[0] == '.' || fi.fname[0] == '~') continue;
            const char *dot = strrchr(fi.fname, '.');
            if (!dot || (strcasecmp(dot, ".m3u") && strcasecmp(dot, ".m3u8") && strcasecmp(dot, ".txt")))
                continue;
            fix_playlist(fi.fname);
            return 0;                            /* one playlist per slice */
        }
        if (s_pd_open && HAL_GetTick() - t0 >= budget_ms) return 0;
        close_all();
        free(s_ix);
        s_ix = NULL;
        s_o = O_DONE;
        return 1;
    }
    }
    return 1;

fail:
    close_all();
    s_o = O_DONE;
    return -1;
}
