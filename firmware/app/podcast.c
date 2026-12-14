/**
 * @file    podcast.c
 * @brief   /Podcasts list + listening positions (see podcast.h).
 */
#include "podcast.h"
#include "settings.h"
#include "diag.h"
#include "../audio/decoder.h"
#include "ff.h"
#include "stm32u5xx_hal.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>

#define POD_DIR     "0:/Podcasts"
#define POD_IDX     "0:/.eplayer/podcasts.idx"
#define POD_TMP     "0:/.eplayer/podcasts.tmp"
#define POD_DAT     "0:/.eplayer/podcasts.dat"    /* 2.7-3.0: one table (migrated) */
#define POD_META    "0:/.eplayer/pod"             /* 3.1.0: a file per episode     */
#define POD_PATH    256u
#define KEY_LEN     28u
#define SAVE_MS     20000u
/* An episode within this of its end counts as finished; one stopped in
 * its first seconds counts as not started.                                */
#define DONE_TAIL_MS  15000u
#define START_MS       5000u

typedef struct { uint32_t hash, pos_ms, len_ms, flags; } rec_t;   /* 2.x .dat  */
#define REC_DONE  1u

/* 3.1.0: an episode's record, /.eplayer/pod/XXXXXXXX.pod (path hash): no
 * limit on the number of episodes (2.x kept 200 in RAM and reused slots
 * when full). The path and size are kept so a renamed or moved file finds
 * its record again (rebuild). The MP3 seek map follows the header.        */
#define META_MAGIC 0x31445050u                  /* "PPD1"                  */
typedef struct {
    uint32_t magic, hash, size, pos_ms, len_ms, flags, map_len;
    char     path[POD_PATH];
} meta_t;

static meta_t   s_cur;                 /* the record being noted          */
static bool     s_cur_ok, s_dirty;
static uint32_t s_dirty_t;
static uint32_t s_att_hash;            /* episode open in the decoder     */
static uint32_t s_att_saved;           /* its map changes already written */
/* Small cache for the list badges (a few rows on screen).               */
typedef struct { uint32_t hash; pod_progress_t pg; } badge_t;
static badge_t  s_badge[8];
static uint8_t  s_badge_next;
static uint32_t s_count;
static uint32_t s_seen_mount = 0xFFFFFFFFu;

/* ---- helpers ---------------------------------------------------------------- */

static uint32_t path_hash(const char *p)
{
    uint32_t h = 2166136261u;                   /* FNV-1a, case-folded       */
    for (; *p; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c == '\\') c = '/';
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h ? h : 1u;
}

bool podcast_path_is(const char *path)
{
    return path && !strncasecmp(path, POD_DIR "/", sizeof POD_DIR);
}

void podcast_name(const char *path, char *buf, uint32_t len)
{
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    snprintf(buf, len, "%s", b);
    char *dot = strrchr(buf, '.');
    if (dot && dot != buf) *dot = '\0';
}

const char *podcast_index_path(void) { return POD_IDX; }
uint32_t    podcast_count(void)      { return s_count; }

/* ---- positions (3.1.0: a record file per episode) ------------------------- */

static void meta_name(char *buf, uint32_t hash)
{
    snprintf(buf, 32, POD_META "/%08lX.pod", (unsigned long)hash);
}

static bool meta_read(uint32_t hash, meta_t *m)
{
    char name[32];
    meta_name(name, hash);
    FIL f;
    if (f_open(&f, name, FA_READ) != FR_OK) return false;
    UINT br = 0;
    bool ok = f_read(&f, m, sizeof *m, &br) == FR_OK && br == sizeof *m &&
              m->magic == META_MAGIC && m->hash == hash;
    f_close(&f);
    m->path[POD_PATH - 1u] = '\0';
    return ok;
}

/* Header, then (map) the decoder's seek map; without one an existing map
 * on the card is kept as it is.                                          */
static bool meta_write(meta_t *m, bool map)
{
    char name[32];
    meta_name(name, m->hash);
    f_mkdir("0:/.eplayer");
    f_mkdir(POD_META);
    FIL f;
    if (f_open(&f, name, FA_WRITE | FA_OPEN_ALWAYS) != FR_OK) return false;
    uint8_t mapbuf[DEC_SEEKMAP_MAX];
    uint32_t mlen = map ? dec_seekmap_export(mapbuf, sizeof mapbuf) : 0;
    if (map && mlen) m->map_len = mlen;
    m->magic = META_MAGIC;
    UINT bw = 0;
    FRESULT r = f_write(&f, m, sizeof *m, &bw);
    if (r == FR_OK && map && mlen) {
        r = f_write(&f, mapbuf, mlen, &bw);
        if (r == FR_OK) r = f_truncate(&f);
    }
    return f_close(&f) == FR_OK && r == FR_OK;
}

static void badge_forget(uint32_t hash)
{
    for (unsigned i = 0; i < 8u; i++) if (s_badge[i].hash == hash) s_badge[i].hash = 0;
}

static void to_progress(const meta_t *m, pod_progress_t *out)
{
    *out = (pod_progress_t){ POD_NEW, 0, m->len_ms };
    if (m->flags & REC_DONE) out->state = POD_DONE;
    else if (m->pos_ms >= START_MS) { out->state = POD_STARTED; out->pos_ms = m->pos_ms; }
}

/* 2.7-3.0 kept every position in podcasts.dat: one record file each, once. */
static void migrate_dat(void)
{
    FIL f;
    if (f_open(&f, POD_DAT, FA_READ) != FR_OK) return;
    rec_t r;
    UINT br = 0;
    while (f_read(&f, &r, sizeof r, &br) == FR_OK && br == sizeof r) {
        meta_t m;
        if (!r.hash || meta_read(r.hash, &m)) continue;
        memset(&m, 0, sizeof m);
        m.hash = r.hash; m.pos_ms = r.pos_ms; m.len_ms = r.len_ms; m.flags = r.flags;
        meta_write(&m, false);          /* path filled in when next played */
    }
    f_close(&f);
    f_unlink(POD_DAT ".old");
    f_rename(POD_DAT, POD_DAT ".old");
}

void podcast_progress(const char *path, pod_progress_t *out)
{
    *out = (pod_progress_t){ POD_NEW, 0, 0 };
    if (!settings_mounted()) return;
    uint32_t h = path_hash(path);
    if (s_cur_ok && s_cur.hash == h) { to_progress(&s_cur, out); return; }
    for (unsigned i = 0; i < 8u; i++)
        if (s_badge[i].hash == h) { *out = s_badge[i].pg; return; }
    meta_t m;
    if (meta_read(h, &m)) to_progress(&m, out);
    badge_t *b = &s_badge[s_badge_next++ & 7u];
    b->hash = h;
    b->pg = *out;
}

void podcast_flush(void)
{
    if (!s_cur_ok || !settings_mounted()) return;
    bool map = s_att_hash && s_cur.hash == s_att_hash && dec_seekmap_changes() != s_att_saved;
    if (!s_dirty && !map) return;
    if (meta_write(&s_cur, map)) {
        s_dirty = false;
        if (map) s_att_saved = dec_seekmap_changes();
    }
}

void podcast_note(const char *path, uint32_t pos_ms, uint32_t len_ms, bool finished)
{
    if (!settings_mounted()) return;
    uint32_t h = path_hash(path);
    if (!s_cur_ok || s_cur.hash != h) {
        podcast_flush();                        /* the previous episode    */
        if (!meta_read(h, &s_cur)) {
            memset(&s_cur, 0, sizeof s_cur);
            s_cur.hash = h;
        }
        s_cur_ok = true;
    }
    if (!s_cur.path[0] || strcmp(s_cur.path, path)) {   /* new, or migrated */
        FILINFO fi;
        snprintf(s_cur.path, sizeof s_cur.path, "%s", path);
        if (f_stat(path, &fi) == FR_OK) s_cur.size = (uint32_t)fi.fsize;
        s_dirty = true;
    }
    if (len_ms && pos_ms + DONE_TAIL_MS >= len_ms) finished = true;
    uint32_t flags = finished ? REC_DONE : 0;
    if (finished) pos_ms = 0;
    badge_forget(h);
    if (s_cur.pos_ms == pos_ms && s_cur.flags == flags && (!len_ms || s_cur.len_ms == len_ms)) {
        if (s_dirty && !s_dirty_t) s_dirty_t = HAL_GetTick();
        return;
    }
    s_cur.pos_ms = pos_ms;
    s_cur.flags  = flags;
    if (len_ms) s_cur.len_ms = len_ms;
    if (!s_dirty) s_dirty_t = HAL_GetTick();
    s_dirty = true;
}

void podcast_poll(void)
{
    if (s_dirty && HAL_GetTick() - s_dirty_t >= SAVE_MS) podcast_flush();
}

void podcast_attach(const char *path)
{
    s_att_hash = 0;
    if (!settings_mounted()) return;
    uint32_t h = path_hash(path);
    meta_t m;
    if (meta_read(h, &m) && m.map_len && m.map_len <= DEC_SEEKMAP_MAX) {
        char name[32];
        meta_name(name, h);
        FIL f;
        uint8_t buf[DEC_SEEKMAP_MAX];
        UINT br = 0;
        if (f_open(&f, name, FA_READ) == FR_OK) {
            if (f_lseek(&f, sizeof m) == FR_OK && f_read(&f, buf, m.map_len, &br) == FR_OK &&
                br == m.map_len)
                (void)dec_seekmap_import(buf, m.map_len);
            f_close(&f);
        }
    }
    s_att_hash  = h;
    s_att_saved = dec_seekmap_changes();
}

void podcast_detach(bool save)
{
    if (!s_att_hash) return;
    if (save && s_cur_ok && s_cur.hash == s_att_hash) podcast_flush();
    s_att_hash = 0;
}

void podcast_card_changed(void)
{
    s_cur_ok = s_dirty = false;
    s_att_hash = 0;
    memset(s_badge, 0, sizeof s_badge);
    s_count = 0;
    s_seen_mount = 0xFFFFFFFFu;
}

/* A renamed or moved episode: its old record names a path that is gone;
 * give it to an episode of the same size that has no record yet.        */
#define ORPHANS 16u
static void match_renames(void)
{
    struct { uint32_t hash, size; } orph[ORPHANS];
    unsigned no = 0;
    DIR d;
    FILINFO fi;
    meta_t m;
    if (f_opendir(&d, POD_META) != FR_OK) return;
    while (no < ORPHANS && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        uint32_t h = (uint32_t)strtoul(fi.fname, NULL, 16);
        if (!h || !meta_read(h, &m) || !m.path[0] || !m.size) continue;
        FILINFO e;
        if (f_stat(m.path, &e) != FR_OK) { orph[no].hash = h; orph[no].size = m.size; no++; }
    }
    f_closedir(&d);
    if (!no) return;
    FIL idx;
    char path[POD_PATH];
    if (f_open(&idx, POD_IDX, FA_READ) != FR_OK) return;
    while (f_gets(path, sizeof path, &idx)) {
        char *nl = strpbrk(path, "\r\n");
        if (nl) *nl = '\0';
        uint32_t h = path_hash(path);
        if (meta_read(h, &m)) continue;
        FILINFO e;
        if (f_stat(path, &e) != FR_OK) continue;
        for (unsigned i = 0; i < no; i++) {
            if (!orph[i].hash || orph[i].size != (uint32_t)e.fsize || !meta_read(orph[i].hash, &m))
                continue;
            char old[32];
            meta_name(old, orph[i].hash);
            m.hash = h;
            snprintf(m.path, sizeof m.path, "%s", path);
            char neu[32];
            meta_name(neu, h);
            if (f_rename(old, neu) == FR_OK) {
                FIL f;                          /* header only; map stays  */
                UINT bw;
                if (f_open(&f, neu, FA_WRITE) == FR_OK) { f_write(&f, &m, sizeof m, &bw); f_close(&f); }
            }
            orph[i].hash = 0;
            break;
        }
    }
    f_close(&idx);
}

/* ---- the list --------------------------------------------------------------------- */

typedef struct { char key[KEY_LEN]; uint32_t off; } ent_t;        /* 32 B     */

static void make_key(char *key, const char *path)
{
    const char *p = path + sizeof POD_DIR;      /* past "0:/Podcasts/"       */
    unsigned i = 0;
    for (; *p && i < KEY_LEN - 1u; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        key[i++] = c;
    }
    key[i] = '\0';
}

static void walk(FIL *out, const char *dir_path, int depth, ent_t *ents, uint32_t *n)
{
    DIR dir;
    FILINFO fi;
    char path[POD_PATH];
    if (depth > 3 || f_opendir(&dir, dir_path) != FR_OK) return;
    while (*n < POD_MAX && f_readdir(&dir, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fname[0] == '.' || (fi.fattrib & (AM_HID | AM_SYS))) continue;
        if (strlen(dir_path) + strlen(fi.fname) + 2u > sizeof path) continue;
        strcpy(path, dir_path);
        strcat(path, "/");
        strcat(path, fi.fname);
        if (fi.fattrib & AM_DIR) {
            walk(out, path, depth + 1, ents, n);
        } else if (dec_format_from_path(fi.fname) != DEC_FMT_UNKNOWN) {
            ents[*n].off = (uint32_t)f_tell(out);
            make_key(ents[*n].key, path);
            (*n)++;
            f_puts(path, out);
            f_putc('\n', out);
        }
    }
    f_closedir(&dir);
}

/* Unsorted walk into a temp file, then the lines are copied out in name
 * order (keys in RAM: the first 27 characters after "/Podcasts/").        */
static uint32_t rebuild(void)
{
    /* On the stack (about 8 KB with the two files): this runs from the UI,
     * a few calls deep, and static RAM is short.                           */
    ent_t ents[POD_MAX];
    FIL tmp, idx;
    uint32_t n = 0;
    diag_step(STEP_PLAYLIST_SCAN);
    f_mkdir("0:/.eplayer");
    if (f_open(&tmp, POD_TMP, FA_READ | FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return 0;
    walk(&tmp, POD_DIR, 0, ents, &n);

    for (uint32_t i = 1; i < n; i++) {          /* insertion sort, stable     */
        ent_t e = ents[i];
        uint32_t j = i;
        while (j && strcmp(ents[j - 1].key, e.key) > 0) { ents[j] = ents[j - 1]; j--; }
        ents[j] = e;
    }
    uint32_t written = 0;
    if (f_open(&idx, POD_IDX, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
        char line[POD_PATH];
        for (uint32_t i = 0; i < n; i++) {
            if (f_lseek(&tmp, ents[i].off) != FR_OK || !f_gets(line, sizeof line, &tmp)) continue;
            f_puts(line, &idx);
            written++;
        }
        f_close(&idx);
    }
    f_close(&tmp);
    f_unlink(POD_TMP);
    return written;
}

uint32_t podcast_refresh(void)
{
    if (!settings_mounted()) { s_count = 0; return 0; }
    if (s_seen_mount != settings_mount_seq()) {
        s_seen_mount = settings_mount_seq();
        s_count = rebuild();
        migrate_dat();                          /* 3.1.0, once             */
        if (s_count) match_renames();
    }
    return s_count;
}

bool podcast_entry(uint32_t n, char *path, uint32_t len)
{
    if (n >= s_count) return false;
    FIL f;
    if (f_open(&f, POD_IDX, FA_READ) != FR_OK) return false;
    bool ok = false;
    for (uint32_t at = 0; at <= n; at++) {      /* <= 200 short lines        */
        if (!f_gets(path, (int)len, &f)) break;
        ok = (at == n);
    }
    f_close(&f);
    if (!ok) return false;
    char *nl = strpbrk(path, "\r\n");
    if (nl) *nl = '\0';
    return true;
}
